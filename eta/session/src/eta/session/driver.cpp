#include "eta/session/driver.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <span>
#include <sstream>
#include <type_traits>
#include <thread>
#include <unordered_set>
#include <utility>

#include "eta/interpreter/all_primitives.h"
#include "eta/nng/nng_primitives.h"
#include "eta/nng/session_actor_runtime.h"
#include "eta/nng/spawn_capture_format.h"
#include "eta/runtime/builtin_catalog.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/primitive_runtime.h"
#include "eta/runtime/types/closure.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/runtime/vm/verifier.h"
#include "eta/semantics/passes/primitive_specialisation.h"
#include "eta/session/repl_input.h"
#include "eta/session/runtime_config.h"
#include "eta/util/path.h"

namespace eta::session {

using eta::interpreter::register_all_primitives;

struct Driver::SharedActorBuiltins {
    /**
     * What registration runs against. Dynamic primitives do not keep them,
     * but they outlive `builtins` (declared first) in case registration code
     * does.
     */
    std::unique_ptr<runtime::memory::heap::Heap> template_heap;
    std::unique_ptr<runtime::memory::intern::InternTable> template_intern;
    std::unique_ptr<runtime::vm::VM> template_vm;
    runtime::BuiltinEnvironment builtins;
    std::unordered_map<std::string, std::size_t> index;
};

struct Driver::SharedActorSidecars {
    /// loaded_sidecar_count() when this was built.
    std::size_t loaded_count{0};
    /// The sidecars whose primitives are shared.
    std::unordered_set<std::string> extension_ids;
    /// Their primitives, by name, and by builtin slot for those that are builtins.
    std::unordered_map<std::string, runtime::types::SharedPrimitiveFunc> by_name;
    std::unordered_map<std::size_t, runtime::types::SharedPrimitiveFunc> builtin_overrides;
};

struct Driver::SpawnedActorState {
    explicit SpawnedActorState(
        std::vector<std::uint8_t> funcs_in,
        std::vector<std::uint8_t> captures_in)
        : funcs_bytes(std::move(funcs_in)),
          captures_bytes(std::move(captures_in)) {}

    std::vector<std::uint8_t> funcs_bytes;
    std::vector<std::uint8_t> captures_bytes;

    /// The child runtime as native sidecars see it; outlives the child VM.
    std::unique_ptr<native::SidecarRuntimeBindingV1> child_sidecar_binding;

    std::unique_ptr<runtime::memory::heap::Heap> child_heap;
    std::unique_ptr<runtime::memory::intern::InternTable> child_intern;
    std::unique_ptr<runtime::vm::VM> child_vm;
    /// The driver's shared actor builtins (not owned).
    const runtime::BuiltinEnvironment* child_builtins{nullptr};
    /// Builtin slots whose function a sidecar bound to this actor replaces.
    std::unordered_map<std::size_t, runtime::types::SharedPrimitiveFunc> builtin_overrides;
    /// The sidecar primitives this actor shares with the others (may be null).
    std::shared_ptr<const Driver::SharedActorSidecars> shared_sidecars;
    std::unique_ptr<runtime::ExtensionEnvironment> child_extensions;
    std::unique_ptr<RuntimePrimitiveInstaller> child_primitive_installer;
    std::unique_ptr<semantics::BytecodeFunctionRegistry> child_registry;

    runtime::vm::BytecodeFunction actor_entry;
    runtime::vm::VM::ExecuteSliceOptions execute_options{};
    bool enable_yield{false};
    bool scheduler_pool_mode{false};
    bool initialized{false};
};

std::size_t Driver::parse_heap_env_var(const char* env_var,
                                       std::size_t default_val) noexcept {
    return ::eta::session::parse_heap_env_var(env_var, default_val);
}

Driver::ActorSchedulerMode Driver::parse_actor_scheduler_mode_env() noexcept {
    const char* value = std::getenv("ETA_ACTOR_SCHEDULER");
    if (!value || value[0] == '\0') {
        return ActorSchedulerMode::Pool;
    }

    std::string normalized(value);
    std::transform(
        normalized.begin(),
        normalized.end(),
        normalized.begin(),
        [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });

    if (normalized == "thread-per-actor"
        || normalized == "thread_per_actor"
        || normalized == "threadperactor") {
        return ActorSchedulerMode::ThreadPerActor;
    }
    if (normalized == "pool") return ActorSchedulerMode::Pool;
    if (normalized == "pool-shadow") return ActorSchedulerMode::PoolShadow;
    return ActorSchedulerMode::Pool;
}

runtime::actor::ActorSystem::SchedulerMode Driver::to_actor_scheduler_mode(
    ActorSchedulerMode mode) noexcept {
    switch (mode) {
        case ActorSchedulerMode::ThreadPerActor:
            return runtime::actor::ActorSystem::SchedulerMode::ThreadPerActor;
        case ActorSchedulerMode::Pool:
            return runtime::actor::ActorSystem::SchedulerMode::Pool;
        case ActorSchedulerMode::PoolShadow:
            return runtime::actor::ActorSystem::SchedulerMode::PoolShadow;
    }
    return runtime::actor::ActorSystem::SchedulerMode::Pool;
}

std::uint64_t Driver::parse_actor_reduction_budget_env() noexcept {
    constexpr std::uint64_t kDefaultBudget = 2000;
    const char* value = std::getenv("ETA_ACTOR_REDUCTION_BUDGET");
    if (!value || value[0] == '\0') return kDefaultBudget;

    char* end = nullptr;
    errno = 0;
    const auto parsed = std::strtoull(value, &end, 10);
    if (end == value || errno == ERANGE) return kDefaultBudget;
    if (end && *end != '\0') return kDefaultBudget;
    if (parsed == 0ULL) return kDefaultBudget;
    return static_cast<std::uint64_t>(parsed);
}

bool Driver::actor_scheduler_supports_vm_yield(ActorSchedulerMode mode) noexcept {
    return mode != ActorSchedulerMode::ThreadPerActor;
}

Driver::Driver(ModulePathResolver resolver,
               std::size_t heap_bytes,
               std::string etai_path,
               std::vector<std::string> command_line_arguments)
    : resolver_(std::move(resolver)),
      heap_(heap_bytes),
      intern_table_(),
      registry_(),
      builtins_(),
      extensions_(),
      primitive_installer_(heap_, builtins_, extensions_),
      sidecar_manager_(*this),
      vm_(heap_, intern_table_),
      actor_system_(std::make_shared<runtime::actor::ActorSystem>()),
      actor_scheduler_mode_(parse_actor_scheduler_mode_env()),
      actor_reduction_budget_(parse_actor_reduction_budget_env()),
      diag_engine_(),
      actor_runtime_(eta::nng::make_session_actor_runtime()),
      command_line_arguments_(std::move(command_line_arguments)),
      compilation_(),
      etac_loader_(*this, compilation_, *this),
      eval_engine_(*this, compilation_, *this, vm_),
      display_classifier_(heap_, intern_table_),
      repl_controller_(*this, display_classifier_) {
    /**
     * The VM installs a default heap GC callback in its constructor, but at
     * the Driver level we also need compiled bytecode constants in the
     * function registry to act as GC roots. Large modules can emit quoted
     * heap-backed constants long before they are executed or serialized.
     */
    heap_.set_gc_callback([this]() { collect_garbage_with_registry_roots(); });

    /**
     * Always lower builtin arithmetic, comparison and pair calls to their
     * dedicated opcodes (etai, REPL, Jupyter and plain etac alike).  The
     * opcodes share the primitives' numeric kernel and error messages, so
     * this is a pure performance change.  `etac -O` appends further passes.
     */
    optimization_pipeline_.add_pass(std::make_unique<semantics::passes::PrimitiveSpecialisation>());

    if (actor_system_) {
        vm_.set_actor_system(actor_system_);
        vm_.set_actor_spawn_hook(
            [this](runtime::vm::VM& source_vm, runtime::nanbox::LispVal thunk)
                -> std::expected<runtime::types::Pid, runtime::error::RuntimeError> {
                return spawn_actor_for_vm(
                    source_vm,
                    thunk,
                    registry_,
                    primitive_installer_.total_primitive_count());
            });
        (void)actor_system_->register_current_thread_actor();
        actor_system_->set_scheduler_mode(to_actor_scheduler_mode(actor_scheduler_mode_));
    }

    /**
     * Register all core primitives and native-sidecar placeholders.
     * Step 1: Populate all slots with metadata (name/arity/has_rest) + null funcs.
     */
    runtime::register_builtin_specs(builtins_);
    builtins_.begin_patching();
    register_all_primitives(
        builtins_,
        heap_,
        intern_table_,
        vm_,
        command_line_arguments_);

    /**
     * `(module-source-path 'm)`: the .eta file of module `m` on this
     * session's module path. Prefer the file the loader would use; when that
     * is bytecode, the .eta beside it; failing that, the first .eta on the
     * path. Bytecode-only installs give #f.
     */
    runtime::set_module_source_resolver(this, [this](const std::string& module_name)
                                                  -> std::optional<std::string> {
        const auto matches = resolver_.resolve_all(module_name);
        if (matches.empty()) return std::nullopt;
        const auto source_of = [](const std::filesystem::path& file) -> std::optional<std::filesystem::path> {
            if (file.extension() == ".eta") return file;
            auto beside = file;
            beside.replace_extension(".eta");
            std::error_code ec;
            if (std::filesystem::is_regular_file(beside, ec) && !ec) return beside;
            return std::nullopt;
        };
        if (auto first = source_of(matches.front())) return first->string();
        for (const auto& match : matches) {
            if (match.extension() == ".eta") return match.string();
        }
        return std::nullopt;
    });

    /// Detect etai binary path if not explicitly supplied
    if (etai_path.empty()) {
        etai_path = detect_etai_path();
    }
    etai_path_ = std::move(etai_path);

    /**
     * Build module search path to forward to child processes.
     * Child receives this via ETA_MODULE_PATH only if ETA_MODULE_PATH is not
     * already set in the environment.
     */
    std::string module_search_path;
    {
#ifdef _WIN32
        constexpr char path_sep = ';';
#else
        constexpr char path_sep = ':';
#endif
        for (const auto& d : resolver_.dirs()) {
            if (!module_search_path.empty()) {
                module_search_path += path_sep;
            }
            module_search_path += d.string();
        }
    }
    module_search_path_ = std::move(module_search_path);

    sidecar_runtime_binding_.heap = &heap_;
    sidecar_runtime_binding_.intern_table = &intern_table_;
    sidecar_runtime_binding_.vm = &vm_;
    sidecar_runtime_binding_.function_registry = &registry_;
    sidecar_runtime_binding_.vm_globals = &vm_.globals();
    sidecar_runtime_binding_.mailbox_value =
        actor_runtime_ ? actor_runtime_->mailbox_slot() : nullptr;
    sidecar_runtime_binding_.etai_path = &etai_path_;
    sidecar_runtime_binding_.module_search_path = &module_search_path_;
    sidecar_runtime_binding_.actor_process_manager =
        actor_runtime_ ? actor_runtime_->process_manager() : nullptr;
    sidecar_runtime_binding_.process_manager =
        (sidecar_runtime_binding_.actor_process_manager != nullptr)
        ? sidecar_runtime_binding_.actor_process_manager->native_handle()
        : nullptr;
    sidecar_manager_.set_runtime_context(&sidecar_runtime_binding_);

    /// Verify every pre-registered slot now has a real implementation.
    builtins_.verify_all_patched();

    eval_engine_.install_builtin(builtins_);

    if (actor_runtime_) {
        actor_runtime_->install_worker_factories(module_search_path_);
    }

    /// Wire up function resolver.
    vm_.set_function_resolver([this](uint32_t idx) {
        return registry_.get(idx);
    });
}

Driver::~Driver() {
    runtime::clear_module_source_resolver(this);
    if (actor_system_) {
        actor_system_->shutdown();
    }

    const auto log_shutdown_idx = builtins_.lookup("%log-shutdown!");
    if (!log_shutdown_idx.has_value()) {
        return;
    }

    const auto& log_shutdown = builtins_.specs()[*log_shutdown_idx].func;
    if (!log_shutdown) {
        return;
    }
    (void)log_shutdown({});
}

Driver::PreludeResult Driver::load_prelude() {
    PreludeResult result;
    if (!ensure_package_sidecars_loaded(std::nullopt)) {
        return result;
    }
    return result;
}

bool Driver::has_module(const std::string& name) const {
    return compilation_.has_module(name);
}

void Driver::set_load_progress(bool on) {
    compilation_.set_load_progress(on);
}

bool Driver::clear_module_cache(const std::string& module_name) {
    const bool changed = compilation_.clear_module_cache(module_name);
    if (changed) {
        repl_controller_.forget_module(module_name);
    }
    return changed;
}

bool Driver::run_file(const fs::path& path) {
    if (!ensure_current_thread_actor_identity("run_file")) {
        return false;
    }
    const ProgramRootScope program_root(resolver_, path);
    if (!ensure_package_sidecars_loaded(path.parent_path())) {
        return false;
    }
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in) {
        diag_engine_.emit_error(
            diagnostic::DiagnosticCode::ModuleNotFound, {},
            "cannot open file: " + path.string());
        return false;
    }
    std::ostringstream buf;
    buf << in.rdbuf();

    const auto file_id = allocate_file_id(path.string());
    return compilation_.run_source_impl(*this, buf.str(), file_id,
                                        nullptr, {}, true, nullptr, path);
}

std::optional<Driver::CompileResult> Driver::compile_file(const fs::path& path) {
    if (!ensure_current_thread_actor_identity("compile_file")) {
        return std::nullopt;
    }
    const ProgramRootScope program_root(resolver_, path);
    if (!ensure_package_sidecars_loaded(path.parent_path())) {
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in) {
        diag_engine_.emit_error(
            diagnostic::DiagnosticCode::ModuleNotFound, {},
            "cannot open file: " + path.string());
        return std::nullopt;
    }
    std::ostringstream buf;
    buf << in.rdbuf();

    const auto file_id = allocate_file_id(path.string());
    CompileResult cr;
    if (!compilation_.run_source_impl(
            *this,
            buf.str(),
            file_id,
            /*result=*/nullptr,
            /*result_binding=*/{},
            /*execute=*/false,
            &cr,
            path)) {
        return std::nullopt;
    }
    return cr;
}

bool Driver::run_source(std::string_view source,
                        runtime::nanbox::LispVal* result,
                        const std::string& result_binding) {
    if (!ensure_current_thread_actor_identity("run_source")) {
        return false;
    }
    if (!ensure_package_sidecars_loaded(std::nullopt)) {
        return false;
    }
    return compilation_.run_source_impl(
        *this,
        std::string(source),
        /*file_id=*/0,
        result,
        result_binding);
}

bool Driver::eval_string(std::string source, std::string& out) {
    return repl_controller_.eval_string(std::move(source), out);
}

Driver::CompletionResult Driver::completions_at(
    const std::string& source,
    std::size_t cursor_pos) const {
    return repl_controller_.completions_at(source, cursor_pos);
}

std::string Driver::hover_at(const std::string& symbol) const {
    return repl_controller_.hover_at(symbol);
}

bool Driver::is_complete_expression(const std::string& src,
                                    std::string* indent_hint) const {
    return is_complete_repl_input(src, indent_hint);
}

void Driver::request_interrupt() {
    vm_.request_interrupt();
}

DisplayValue Driver::eval_to_display(const std::string& source) {
    return repl_controller_.eval_to_display(source);
}

void Driver::set_stream_sinks(StreamSink stdout_sink, StreamSink stderr_sink) {
    auto stdout_for_children = stdout_sink;
    auto stderr_for_children = stderr_sink;

    if (stdout_sink) {
        set_output_port(std::make_shared<runtime::CallbackPort>(
            [sink = std::move(stdout_sink)](const std::string& text) {
                sink(text);
            }));
    }
    if (stderr_sink) {
        set_error_port(std::make_shared<runtime::CallbackPort>(
            [sink = std::move(stderr_sink)](const std::string& text) {
                sink(text);
            }));
    }

    /**
     * Capture the active sink routing in spawn-thread factories so child
     * actor output keeps publishing to the same notebook stream.
     */
    if (actor_runtime_) {
        actor_runtime_->install_worker_factories(
            module_search_path_,
            std::move(stdout_for_children),
            std::move(stderr_for_children));
    }
}

void Driver::on_actor_lifecycle(
    std::function<void(const ActorEvent&)> on_event) {
    if (actor_runtime_) {
        actor_runtime_->on_actor_lifecycle(std::move(on_event));
    }
}

diagnostic::DiagnosticEngine& Driver::diagnostics() noexcept {
    return diag_engine_;
}

const diagnostic::DiagnosticEngine& Driver::diagnostics() const noexcept {
    return diag_engine_;
}

diagnostic::FileResolver Driver::file_resolver() const {
    return source_files_.file_resolver();
}

ModulePathResolver& Driver::resolver() noexcept {
    return resolver_;
}

runtime::vm::VM& Driver::vm() noexcept {
    return vm_;
}

const runtime::vm::VM& Driver::vm() const noexcept {
    return vm_;
}

semantics::BytecodeFunctionRegistry& Driver::registry() noexcept {
    return registry_;
}

const semantics::BytecodeFunctionRegistry& Driver::registry() const noexcept {
    return registry_;
}

const fs::path* Driver::path_for_file_id(uint32_t id) const noexcept {
    return source_files_.path_for_file_id(id);
}

void Driver::set_output_port(std::shared_ptr<runtime::Port> port) {
    auto val = runtime::memory::factory::make_port(heap_, std::move(port));
    if (val) {
        vm_.set_current_output_port(*val);
    }
}

void Driver::set_error_port(std::shared_ptr<runtime::Port> port) {
    auto val = runtime::memory::factory::make_port(heap_, std::move(port));
    if (val) {
        vm_.set_current_error_port(*val);
    }
}

uint32_t Driver::ensure_file_id(const fs::path& path) {
    return source_files_.ensure_file_id(path);
}

uint32_t Driver::file_id_for_path(const std::string& path) const {
    return source_files_.file_id_for_path(path);
}

std::set<uint32_t> Driver::valid_lines_for(uint32_t file_id) const {
    return source_files_.valid_lines_for(file_id, registry_);
}

std::string Driver::format_value(runtime::nanbox::LispVal v,
                                 runtime::FormatMode mode) {
    return runtime::format_value(v, mode, heap_, intern_table_);
}

bool Driver::install_mailbox(const std::string& endpoint) {
    if (!actor_runtime_) {
        return false;
    }
    return actor_runtime_->install_mailbox(heap_, endpoint);
}

native::ActorProcessManager* Driver::process_manager() noexcept {
    if (!actor_runtime_) {
        return nullptr;
    }
    return actor_runtime_->process_manager();
}

const native::ActorProcessManager* Driver::process_manager() const noexcept {
    if (!actor_runtime_) {
        return nullptr;
    }
    return actor_runtime_->process_manager();
}

runtime::nanbox::LispVal Driver::mailbox() const noexcept {
    if (!actor_runtime_) {
        return runtime::nanbox::Nil;
    }
    return actor_runtime_->mailbox();
}

const std::unordered_map<uint32_t, std::string>& Driver::global_names() const noexcept {
    return compilation_.global_names();
}

runtime::memory::heap::Heap& Driver::heap() noexcept {
    return heap_;
}

const runtime::memory::heap::Heap& Driver::heap() const noexcept {
    return heap_;
}

runtime::memory::intern::InternTable& Driver::intern_table() noexcept {
    return intern_table_;
}

semantics::OptimizationPipeline& Driver::optimization_pipeline() noexcept {
    return optimization_pipeline_;
}

std::size_t Driver::builtin_count() const noexcept {
    return primitive_installer_.builtin_count();
}

std::uint64_t Driver::extension_env_hash() const noexcept {
    return extensions_.fingerprint();
}

const runtime::ExtensionEnvironment& Driver::extension_environment() const noexcept {
    return extensions_;
}

void Driver::register_extension_primitive(std::string name,
                                          uint32_t arity,
                                          bool has_rest,
                                          runtime::types::PrimitiveFunc func) {
    if (!compilation_.can_register_extension_primitives()) {
        std::cerr
            << "register_extension_primitive must be called before module execution\n";
        std::abort();
    }
    extensions_.register_extension(
        std::move(name), arity, has_rest, std::move(func));
    primitive_installer_.invalidate();
}

std::size_t Driver::extension_primitive_count() const noexcept {
    return extensions_.size();
}

bool Driver::load_package_sidecars(const fs::path& start_dir) {
    return ensure_package_sidecars_loaded(start_dir);
}

bool Driver::run_etac_file(const fs::path& path) {
    if (!ensure_current_thread_actor_identity("run_etac_file")) {
        return false;
    }
    const ProgramRootScope program_root(resolver_, path);
    return etac_loader_.run_etac_file(path);
}

bool Driver::can_register_extension_primitives() const noexcept {
    return compilation_.can_register_extension_primitives();
}

void Driver::register_builtin_primitive(std::string name,
                                        uint32_t arity,
                                        bool has_rest,
                                        runtime::types::PrimitiveFunc func) {
    builtins_.register_builtin(
        std::move(name), arity, has_rest, std::move(func));
}

bool Driver::has_builtin_primitive(std::string_view name) const {
    return builtins_.lookup(name).has_value();
}

void Driver::overwrite_builtin_primitive(std::string_view name,
                                         runtime::types::PrimitiveFunc func) {
    builtins_.overwrite_func(name, std::move(func));
    /// Installed Primitive objects hold the old func
    primitive_installer_.invalidate();
}

void Driver::invalidate_primitive_installer() {
    primitive_installer_.invalidate();
}

void Driver::emit_sidecar_error(std::string message) {
    diag_engine_.emit_error(
        diagnostic::DiagnosticCode::ModuleNotFound, {},
        std::move(message));
}

bool Driver::ensure_package_sidecars_loaded(std::optional<fs::path> start_dir) {
    const std::lock_guard<std::mutex> lock(sidecar_mutex_);
    return sidecar_manager_.ensure_package_sidecars_loaded(
        std::move(start_dir), resolver_.dirs(), etai_path_);
}

std::size_t Driver::total_primitive_count() const noexcept {
    return primitive_installer_.total_primitive_count();
}

std::span<const std::string> Driver::command_line_arguments() const noexcept {
    return std::span<const std::string>(command_line_arguments_);
}

runtime::BuiltinEnvironment& Driver::builtins() noexcept {
    return builtins_;
}

runtime::ExtensionEnvironment& Driver::extensions() noexcept {
    return extensions_;
}

RuntimePrimitiveInstaller& Driver::primitive_installer() noexcept {
    return primitive_installer_;
}

bool Driver::run_module_file(const fs::path& path) {
    if (path.extension() == ".etac") {
        return run_etac_file(path);
    }
    return run_file(path);
}

bool Driver::run_source_file(const fs::path& path) {
    return run_file(path);
}

std::optional<fs::path> Driver::resolve_import_path(const std::string& module_name,
                                                    const fs::path& importing_dir,
                                                    bool* shadow_conflict) {
    auto candidates = resolver_.resolve_all(module_name, importing_dir);
    if (candidates.empty()) {
        if (shadow_conflict) {
            *shadow_conflict = false;
        }
        return std::nullopt;
    }

    if (resolver_.strict_shadow_scan() && candidates.size() > 1u) {
        if (shadow_conflict) {
            *shadow_conflict = true;
        }
        std::ostringstream oss;
        oss << "strict shadow mode: module '" << module_name
            << "' resolves to multiple files";
        for (const auto& candidate : candidates) {
            oss << "\n  - " << candidate.string();
        }
        diag_engine_.emit_error(
            diagnostic::DiagnosticCode::ModuleNotFound, {},
            oss.str());
        return std::nullopt;
    }

    if (shadow_conflict) {
        *shadow_conflict = false;
    }
    return candidates.front();
}

std::string Driver::diagnostics_to_string() const {
    std::ostringstream oss;
    diag_engine_.print_all(oss, /*use_color=*/false, file_resolver());
    return oss.str();
}

std::vector<std::string> Driver::discover_module_names() const {
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;

    for (const auto& root : resolver_.dirs()) {
        std::error_code ec;
        if (!fs::is_directory(root, ec) || ec) {
            continue;
        }

        fs::recursive_directory_iterator it(
            root,
            fs::directory_options::skip_permission_denied,
            ec);
        fs::recursive_directory_iterator end;
        if (ec) {
            continue;
        }

        while (it != end) {
            const auto entry = *it;
            it.increment(ec);
            if (ec) {
                ec.clear();
                continue;
            }

            if (!entry.is_regular_file(ec) || ec) {
                ec.clear();
                continue;
            }

            const auto path = entry.path();
            if (path.extension() != ".eta") {
                continue;
            }

            auto rel = fs::relative(path, root, ec);
            if (ec) {
                ec.clear();
                continue;
            }

            auto mod = rel.generic_string();
            if (!mod.ends_with(".eta")) {
                continue;
            }
            mod.resize(mod.size() - 4);
            std::replace(mod.begin(), mod.end(), '/', '.');

            if (!mod.empty() && seen.insert(mod).second) {
                out.push_back(std::move(mod));
            }
        }
    }

    return out;
}

void Driver::collect_garbage_with_registry_roots() {
    auto roots = heap_.make_external_root_frame();
    registry_.push_constant_roots(roots);
    /// The actor runtime holds the current-mailbox socket outside the heap.
    if (actor_runtime_) roots.push(actor_runtime_->mailbox());
    vm_.collect_garbage();
}

std::expected<runtime::types::Pid, runtime::error::RuntimeError> Driver::spawn_actor_for_vm(
    runtime::vm::VM& source_vm,
    runtime::nanbox::LispVal thunk) {
    return spawn_actor_for_vm(
        source_vm,
        thunk,
        registry_,
        primitive_installer_.total_primitive_count());
}

std::expected<runtime::types::Pid, runtime::error::RuntimeError> Driver::spawn_actor_for_vm(
    runtime::vm::VM& source_vm,
    runtime::nanbox::LispVal thunk,
    const semantics::BytecodeFunctionRegistry& source_registry,
    std::size_t primitive_global_ref_slot_limit) {
    using runtime::error::RuntimeError;
    using runtime::error::RuntimeErrorCode;
    using runtime::error::VMError;
    using runtime::memory::heap::ObjectKind;
    using runtime::nanbox::Tag;
    using runtime::nanbox::ops::is_boxed;
    using runtime::nanbox::ops::payload;
    using runtime::nanbox::ops::tag;

    if (!actor_system_) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::InternalError,
            "actor system is not available"}});
    }

    if (!is_boxed(thunk) || tag(thunk) != Tag::HeapObject) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            "%actor-spawn: argument must be a 0-argument closure"}});
    }

    auto& source_heap = source_vm.heap();
    auto* closure = source_heap.try_get_as<ObjectKind::Closure, runtime::types::Closure>(
        payload(thunk));
    if (!closure) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            "%actor-spawn: argument must be a closure"}});
    }

    if (closure->func->arity != 0 || closure->func->has_rest) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::TypeError,
            "%actor-spawn: thunk must accept exactly 0 arguments"}});
    }

    const auto entry_idx = source_registry.index_of(closure->func);
    if (!entry_idx) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::InternalError,
            "%actor-spawn: closure function is not present in the registry"}});
    }

    auto serialized = eta::nng::build_serialized_closure(
        *entry_idx,
        closure->upvals,
        source_vm.globals(),
        source_registry,
        source_heap,
        source_vm.intern_table(),
        primitive_global_ref_slot_limit);
    if (!serialized) {
        return std::unexpected(serialized.error());
    }

    auto spawned_actor_state = std::make_shared<SpawnedActorState>(
        std::move(serialized->funcs_bytes),
        std::move(serialized->captures_bytes));

    auto spawned = actor_system_->spawn(
        [this, spawned_actor_state](const runtime::types::Pid& pid) {
            run_spawned_actor(pid, spawned_actor_state);
        });

    if (!spawned) {
        return std::unexpected(RuntimeError{VMError{
            RuntimeErrorCode::InternalError,
            "%actor-spawn: failed to create actor thread: " + spawned.error()}});
    }

    return *spawned;
}

/**
 * Give a spawned actor's VM its own native sidecar primitives.
 *
 * The primitives registered for the main runtime capture its heap, so they
 * must not run on the actor's VM. Each loaded sidecar's entrypoint runs again
 * against the child's heap, intern table and VM; sidecar symbols that are
 * builtins overwrite the child's placeholders, and the rest fill extension
 * slots in the parent's order, since the actor's bytecode was compiled
 * against the parent's global layout. An extension primitive that did not
 * come from a sidecar cannot be rebound and fails when called.
 */

const Driver::SharedActorBuiltins& Driver::shared_actor_builtins() {
    std::call_once(shared_actor_builtins_once_, [this] {
        auto shared = std::make_unique<SharedActorBuiltins>();
        shared->template_heap = std::make_unique<runtime::memory::heap::Heap>(
            4u * 1024u * 1024u, 256u, 1u);
        shared->template_intern = std::make_unique<runtime::memory::intern::InternTable>();
        shared->template_vm = std::make_unique<runtime::vm::VM>(
            *shared->template_heap, *shared->template_intern);

        runtime::PrimitiveRuntime::DynamicRegistrationScope dynamic_registration;
        runtime::register_builtin_specs(shared->builtins);
        shared->builtins.begin_patching();
        eta::interpreter::register_all_primitives(
            shared->builtins,
            *shared->template_heap,
            *shared->template_intern,
            *shared->template_vm,
            command_line_arguments_);
        shared->builtins.verify_all_patched();

        const auto& specs = shared->builtins.specs();
        shared->index.reserve(specs.size());
        for (std::size_t i = 0; i < specs.size(); ++i) shared->index.try_emplace(specs[i].name, i);
        shared_actor_builtins_ = std::move(shared);
    });
    return *shared_actor_builtins_;
}

std::expected<void, std::string> Driver::bind_sidecars_for_child(SpawnedActorState& state) {
    state.child_sidecar_binding = std::make_unique<native::SidecarRuntimeBindingV1>();
    auto& binding = *state.child_sidecar_binding;
    binding.heap = state.child_heap.get();
    binding.intern_table = state.child_intern.get();
    binding.vm = state.child_vm.get();
    binding.function_registry = state.child_registry.get();
    binding.vm_globals = &state.child_vm->globals();
    binding.mailbox_value = nullptr;
    binding.etai_path = &etai_path_;
    binding.module_search_path = &module_search_path_;
    binding.actor_process_manager = sidecar_runtime_binding_.actor_process_manager;
    binding.process_manager = sidecar_runtime_binding_.process_manager;

    std::unordered_map<std::string, runtime::types::PrimitiveFunc> sidecar_funcs;
    std::vector<runtime::ExtensionSpec> parent_extensions;
    const auto& builtin_index = shared_actor_builtins().index;
    {
        const std::lock_guard<std::mutex> lock(sidecar_mutex_);
        const auto loaded = sidecar_manager_.loaded_sidecar_count();
        std::vector<native::NativeSidecarManager::BoundPrimitive> own;
        if (!shared_actor_sidecars_ || shared_actor_sidecars_->loaded_count != loaded) {
            /**
             * Ask every loaded sidecar for shared primitives, binding to this
             * actor: those that agree are shared from now on, the others'
             * primitives are this actor's own.
             */
            auto bound = sidecar_manager_.bind_loaded_sidecars_shared(&binding);
            if (!bound) {
                return std::unexpected("native sidecar binding failed: " + bound.error());
            }
            auto shared = std::make_shared<SharedActorSidecars>();
            shared->loaded_count = loaded;
            shared->extension_ids = std::move(bound->shared_extension_ids);
            for (auto& primitive : bound->primitives) {
                runtime::types::SharedPrimitiveFunc func(std::move(primitive.func));
                if (auto it = builtin_index.find(primitive.name); it != builtin_index.end()) {
                    shared->builtin_overrides.insert_or_assign(it->second, func);
                }
                shared->by_name.insert_or_assign(std::move(primitive.name), std::move(func));
            }
            auto rest = sidecar_manager_.bind_loaded_sidecars_excluding(&binding, shared->extension_ids);
            if (!rest) {
                return std::unexpected("native sidecar binding failed: " + rest.error());
            }
            own = std::move(*rest);
            shared_actor_sidecars_ = std::move(shared);
        } else {
            auto rest = sidecar_manager_.bind_loaded_sidecars_excluding(
                &binding, shared_actor_sidecars_->extension_ids);
            if (!rest) {
                return std::unexpected("native sidecar binding failed: " + rest.error());
            }
            own = std::move(*rest);
        }
        state.shared_sidecars = shared_actor_sidecars_;
        for (auto& primitive : own) {
            sidecar_funcs.insert_or_assign(std::move(primitive.name), std::move(primitive.func));
        }
        /// Lazily loaded sidecars: the child gets its own stubs, which load
        /// (or bind) the sidecar on the child's first call.
        for (auto& primitive : sidecar_manager_.make_lazy_primitives(&binding)) {
            sidecar_funcs.try_emplace(std::move(primitive.name), std::move(primitive.func));
        }
        parent_extensions = extensions_.specs();
    }

    for (auto& [name, func] : sidecar_funcs) {
        if (auto it = builtin_index.find(name); it != builtin_index.end()) {
            state.builtin_overrides.insert_or_assign(it->second, std::move(func));
            func = nullptr;
        }
    }

    for (const auto& spec : parent_extensions) {
        runtime::types::SharedPrimitiveFunc func;
        if (auto it = sidecar_funcs.find(spec.name); it != sidecar_funcs.end() && it->second) {
            func = std::move(it->second);
        } else if (auto shared_it = state.shared_sidecars->by_name.find(spec.name);
                   shared_it != state.shared_sidecars->by_name.end()) {
            func = shared_it->second;
        } else {
            func = [name = spec.name](runtime::types::PrimitiveArgs)
                -> std::expected<runtime::nanbox::LispVal, runtime::error::RuntimeError> {
                runtime::error::VMError error;
                error.code = runtime::error::RuntimeErrorCode::NotImplemented;
                error.message = "primitive '" + name
                    + "' is registered by the host and cannot be called from a spawned actor";
                return std::unexpected(runtime::error::RuntimeError{std::move(error)});
            };
        }
        state.child_extensions->register_extension(
            spec.name, spec.arity, spec.has_rest, std::move(func));
    }
    return {};
}

void Driver::run_spawned_actor(runtime::types::Pid pid,
                               const std::shared_ptr<SpawnedActorState>& state) {
    (void)pid;
    if (!state) {
        if (actor_system_) {
            actor_system_->set_current_thread_last_yield_reason(
                runtime::actor::ActorSystem::YieldReason::Error);
        }
        return;
    }

    const auto log_child_runtime_error = [](const runtime::error::RuntimeError& error) {
        std::visit(
            [](const auto& err) {
                using Err = std::decay_t<decltype(err)>;
                if constexpr (std::is_same_v<Err, runtime::error::VMError>) {
                    std::cerr << "[actor-spawn] child runtime error: " << err.message << "\n";
                } else if constexpr (std::is_same_v<Err, runtime::nanbox::NaNBoxError>) {
                    std::cerr << "[actor-spawn] child runtime error: "
                              << runtime::nanbox::to_string(err) << "\n";
                } else if constexpr (std::is_same_v<Err, runtime::memory::heap::HeapError>) {
                    std::cerr << "[actor-spawn] child runtime error: "
                              << runtime::memory::heap::to_string(err) << "\n";
                } else if constexpr (
                    std::is_same_v<Err, runtime::memory::intern::InternTableError>) {
                    std::cerr << "[actor-spawn] child runtime error: "
                              << runtime::memory::intern::to_string(err) << "\n";
                }
            },
            error);
    };

    if (!state->initialized) {
        const auto child_heap_bytes = Driver::parse_heap_env_var(
            "ETA_HEAP_SOFT_LIMIT_CHILD_THREADS",
            Driver::parse_heap_env_var(
                "ETA_HEAP_SOFT_LIMIT",
                Driver::DEFAULT_CHILD_HEAP_SOFT_LIMIT_BYTES));

        state->child_heap = std::make_unique<runtime::memory::heap::Heap>(
            child_heap_bytes,
            Driver::DEFAULT_CHILD_INITIAL_CONS_CAPACITY,
            Driver::DEFAULT_CHILD_HEAP_SHARDS);
        state->child_intern = std::make_unique<runtime::memory::intern::InternTable>();
        state->child_vm = std::make_unique<runtime::vm::VM>(
            *state->child_heap,
            *state->child_intern);
        state->child_vm->set_actor_system(actor_system_);

        state->child_builtins = &shared_actor_builtins().builtins;

        state->child_extensions = std::make_unique<runtime::ExtensionEnvironment>();
        state->child_registry = std::make_unique<semantics::BytecodeFunctionRegistry>();

        if (auto bound = bind_sidecars_for_child(*state); !bound) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] " << bound.error() << "\n";
            return;
        }
        state->child_primitive_installer = std::make_unique<RuntimePrimitiveInstaller>(
            *state->child_heap,
            *state->child_builtins,
            *state->child_extensions);

        auto& child_globals = state->child_vm->globals();
        const auto primitive_slots = state->child_primitive_installer->total_primitive_count();
        if (child_globals.size() < primitive_slots) {
            child_globals.resize(primitive_slots, runtime::nanbox::Nil);
        }

        /// Builtins are made on first use (see VM::set_lazy_global_resolver).
        auto primitive_install = state->child_primitive_installer->install_lazy_into(
            child_globals,
            primitive_slots);
        if (!primitive_install) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] primitive_install failed\n";
            return;
        }

        /**
         * A builtin's Primitive, made in this actor's heap when its code first
         * loads it: the shared function, or this actor's own sidecar one.
         * `state` outlives the VM, which it owns.
         */
        state->child_vm->set_lazy_global_resolver(
            [raw_state = state.get()](std::uint32_t slot)
                -> std::expected<runtime::nanbox::LispVal, runtime::error::RuntimeError> {
                const auto& specs = raw_state->child_builtins->specs();
                if (slot >= specs.size()) {
                    return std::unexpected(runtime::error::RuntimeError{runtime::error::VMError{
                        runtime::error::RuntimeErrorCode::UndefinedGlobal,
                        "builtin global " + std::to_string(slot) + " is out of range"}});
                }
                const auto& spec = specs[slot];
                const runtime::types::SharedPrimitiveFunc* func = &spec.func;
                if (const auto it = raw_state->builtin_overrides.find(slot);
                    it != raw_state->builtin_overrides.end()) {
                    func = &it->second;
                } else if (raw_state->shared_sidecars) {
                    const auto& shared = raw_state->shared_sidecars->builtin_overrides;
                    if (const auto it = shared.find(slot); it != shared.end()) func = &it->second;
                }
                auto prim = runtime::memory::factory::make_primitive(
                    *raw_state->child_heap, *func, spec.arity, spec.has_rest);
                if (!prim) return prim;
                if (auto* prim_obj = raw_state->child_heap->try_get_as<
                        runtime::memory::heap::ObjectKind::Primitive,
                        runtime::types::Primitive>(runtime::nanbox::ops::payload(*prim))) {
                    prim_obj->debug_name = spec.name;
                }
                return prim;
            });

        runtime::vm::BytecodeSerializer serializer(*state->child_heap, *state->child_intern);
        std::istringstream bytecode_stream(
            std::string(state->funcs_bytes.begin(), state->funcs_bytes.end()),
            std::ios::binary);
        auto etac_payload = serializer.deserialize(bytecode_stream, /*expected_builtins=*/0);
        if (!etac_payload) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] bytecode deserialize failed\n";
            return;
        }

        /// Keep the payload's constants rooted until child_registry (rooted by the GC callback) holds them.
        auto payload_roots = state->child_heap->make_external_root_frame();
        etac_payload->registry.push_constant_roots(payload_roots);

        const std::uint32_t base_idx = static_cast<std::uint32_t>(state->child_registry->size());
        for (const auto& func : etac_payload->registry.all()) {
            runtime::vm::BytecodeFunction copy = func;
            copy.rebase_func_indices(static_cast<std::int32_t>(base_idx));
            state->child_registry->add(std::move(copy));
        }

        /// The child's globals grow as captures arrive, so no global limit here.
        if (auto verified = runtime::vm::verify_registry_range(
                *state->child_registry, base_idx,
                static_cast<std::uint32_t>(state->child_registry->size()), std::nullopt);
            !verified) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] " << verified.error() << "\n";
            return;
        }

        auto* child_registry = state->child_registry.get();

        /**
         * The VM's default GC callback does not mark function constants, so the
         * actor's quoted literals would be swept on its first collection.  Root
         * them the same way Driver::collect_garbage_with_registry_roots does.
         */
        {
            auto* child_heap = state->child_heap.get();
            auto* gc_vm = state->child_vm.get();
            child_heap->set_gc_callback([child_heap, gc_vm, child_registry]() {
                auto roots = child_heap->make_external_root_frame();
                child_registry->push_constant_roots(roots);
                gc_vm->collect_garbage();
            });
        }

        state->child_vm->set_function_resolver([child_registry](std::uint32_t idx) {
            return child_registry->get(idx);
        });
        state->child_vm->set_actor_spawn_hook(
            [this, child_registry, primitive_slots](runtime::vm::VM& vm,
                                                    runtime::nanbox::LispVal thunk)
                -> std::expected<runtime::types::Pid, runtime::error::RuntimeError> {
                return spawn_actor_for_vm(
                    vm,
                    thunk,
                    *child_registry,
                    primitive_slots);
            });

        auto* child_vm = state->child_vm.get();
        auto capture_payload = eta::nng::deserialize_spawn_capture(
            std::span<const std::uint8_t>(state->captures_bytes),
            *state->child_heap,
            *state->child_intern,
            [child_registry, base_idx](std::uint32_t remapped_idx)
                -> const runtime::vm::BytecodeFunction* {
                return child_registry->get(base_idx + remapped_idx);
            },
            [child_vm](std::uint32_t slot) -> std::optional<runtime::nanbox::LispVal> {
                /// A captured builtin must be a real primitive here, not a lazy marker.
                auto value = child_vm->global_value(slot);
                if (!value) return std::nullopt;
                return *value;
            });
        if (!capture_payload) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::visit(
                [](const auto& err) {
                    using Err = std::decay_t<decltype(err)>;
                    if constexpr (std::is_same_v<Err, runtime::error::VMError>) {
                        std::cerr << "[actor-spawn] capture deserialize failed: "
                                  << err.message << "\n";
                    } else if constexpr (std::is_same_v<Err, runtime::nanbox::NaNBoxError>) {
                        std::cerr << "[actor-spawn] capture deserialize failed: "
                                  << runtime::nanbox::to_string(err) << "\n";
                    } else if constexpr (std::is_same_v<Err, runtime::memory::heap::HeapError>) {
                        std::cerr << "[actor-spawn] capture deserialize failed: "
                                  << runtime::memory::heap::to_string(err) << "\n";
                    } else if constexpr (
                        std::is_same_v<Err, runtime::memory::intern::InternTableError>) {
                        std::cerr << "[actor-spawn] capture deserialize failed: "
                                  << runtime::memory::intern::to_string(err) << "\n";
                    }
                },
                capture_payload.error());
            return;
        }

        /**
         * The decoder's own roots end when it returns; the decoded upvalues
         * are held only in capture_payload until make_closure, which allocates.
         */
        auto capture_roots = state->child_heap->make_external_root_frame();
        for (const auto uv : capture_payload->upvals) capture_roots.push(uv);
        for (const auto& captured_global : capture_payload->globals) capture_roots.push(captured_global.value);

        for (const auto& captured_global : capture_payload->globals) {
            if (child_globals.size() <= captured_global.slot) {
                child_globals.resize(captured_global.slot + 1, runtime::nanbox::Nil);
            }
            child_globals[captured_global.slot] = captured_global.value;
        }

        const auto* entry_function = child_registry->get(base_idx);
        if (!entry_function) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] missing entry function\n";
            return;
        }

        auto closure = runtime::memory::factory::make_closure(
            *state->child_heap,
            entry_function,
            std::move(capture_payload->upvals));
        if (!closure) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] make_closure failed\n";
            return;
        }

        const std::uint32_t closure_global_slot = static_cast<std::uint32_t>(child_globals.size());
        child_globals.push_back(*closure);

        state->actor_entry.name = "actor_spawn_entry";
        state->actor_entry.arity = 0;
        state->actor_entry.has_rest = false;
        state->actor_entry.stack_size = 1;
        state->actor_entry.code.push_back({runtime::vm::OpCode::LoadGlobal, closure_global_slot});
        state->actor_entry.code.push_back({runtime::vm::OpCode::Call, 0u});
        state->actor_entry.code.push_back({runtime::vm::OpCode::Return, 0u});
        if (auto verified = runtime::vm::verify_standalone(state->actor_entry, std::nullopt);
            !verified) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            std::cerr << "[actor-spawn] " << verified.error() << "\n";
            return;
        }

        state->enable_yield = actor_scheduler_supports_vm_yield(actor_scheduler_mode_);
        state->scheduler_pool_mode = actor_scheduler_mode_ == ActorSchedulerMode::Pool;
        state->execute_options.enable_yield = state->enable_yield;
        state->execute_options.reduction_budget = actor_reduction_budget_;
        state->initialized = true;
    }

    for (;;) {
        auto child_result =
            state->child_vm->execute_with_status(state->actor_entry, state->execute_options);
        if (!child_result) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::Error);
            }
            log_child_runtime_error(child_result.error());
            return;
        }

        if (child_result->status == runtime::vm::VM::ExecuteSliceStatus::BudgetExhausted) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::BudgetExhausted);
            }
            if (state->scheduler_pool_mode) {
                return;
            }
            continue;
        }

        if (child_result->status == runtime::vm::VM::ExecuteSliceStatus::BlockedOnReceive) {
            if (actor_system_) {
                actor_system_->set_current_thread_last_yield_reason(
                    runtime::actor::ActorSystem::YieldReason::BlockedOnReceive);
            }
            if (state->scheduler_pool_mode) {
                return;
            }
            std::this_thread::yield();
            continue;
        }

        if (state->enable_yield && actor_system_) {
            actor_system_->set_current_thread_last_yield_reason(
                runtime::actor::ActorSystem::YieldReason::Finished);
        }
        return;
    }
}

std::string Driver::detect_etai_path() {
    const fs::path fallback = util::sibling_executable_path("etai").filename();
    const auto candidate = util::sibling_executable_path("etai");
    if (!candidate.is_absolute()) {
        return fallback.string();
    }

    std::error_code ec;
    if (fs::is_regular_file(candidate, ec) && !ec) {
        return candidate.string();
    }
    return fallback.string();
}

uint32_t Driver::allocate_file_id(const std::string& raw_path) {
    return source_files_.allocate_file_id(raw_path);
}

bool Driver::ensure_current_thread_actor_identity(std::string_view context) {
    if (!actor_system_) {
        return true;
    }
    if (actor_system_->current_pid().has_value()) {
        return true;
    }

    auto registered = actor_system_->register_current_thread_actor();
    if (registered.has_value()) {
        return true;
    }

    diag_engine_.emit_error(
        diagnostic::DiagnosticCode::InternalError,
        {},
        std::string(context)
            + ": failed to register actor identity for current thread: "
            + registered.error());
    return false;
}

bool Driver::hydrate_executed_module_source(const std::string& module_name) {
    return compilation_.hydrate_executed_module_source(*this, module_name);
}

void Driver::emit_link_error(const reader::LinkError& e) {
    diag_engine_.emit(diagnostic::to_diagnostic(e));
}

void Driver::emit_runtime_error(const runtime::error::RuntimeError& err) {
    std::visit([this](auto&& e) {
        diag_engine_.emit(diagnostic::to_diagnostic(e));
    }, err);
}

} // namespace eta::session
