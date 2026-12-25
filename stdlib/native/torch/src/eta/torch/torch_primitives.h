#pragma once

/**
 * @file torch_primitives.h
 * @brief Register libtorch tensor/autograd/nn/optim primitives into an Eta BuiltinEnvironment.
 *
 * All primitives capture Heap& by reference for allocation.
 */

#include "eta/runtime/primitive_runtime.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <mutex>
#include <algorithm>
#include <optional>
#include <span>
#include <utility>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include <torch/torch.h>
#include <torch/csrc/jit/serialization/pickle.h>
#include <ATen/DeviceAccelerator.h>
#include <ATen/ScalarOps.h>

#include <eta/runtime/builtin_env.h>
#include <eta/runtime/memory/heap.h>
#include <eta/runtime/memory/intern_table.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/error.h>
#include <eta/runtime/numeric_value.h>
#include <eta/runtime/random_engines.h>
#include <eta/runtime/vm/vm.h>
#include <eta/native/libtorch_runtime.h>

#include "tensor_ptr.h"
#include "nn_module_ptr.h"
#include "optimizer_ptr.h"
#include "torch_factory.h"

namespace eta::torch_bindings {

using namespace eta::runtime;
using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::intern;
using namespace eta::runtime::error;
using Args = std::span<const LispVal>;

/// Helpers

inline TensorPtr* get_tensor(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::Tensor, TensorPtr>(ops::payload(v));
}

inline types::FactTable* get_fact_table(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::FactTable, types::FactTable>(ops::payload(v));
}

inline NNModulePtr* get_nn_module(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::NNModule, NNModulePtr>(ops::payload(v));
}

inline OptimizerPtr* get_optimizer(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::Optimizer, OptimizerPtr>(ops::payload(v));
}

/// Extract a double from a LispVal (fixnum or flonum).
inline std::optional<double> to_double(LispVal v, Heap& heap) {
    auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return static_cast<double>(n.int_val);
    if (n.is_flonum()) return n.float_val;
    return std::nullopt;
}

/// Extract an int64 from a LispVal fixnum.
inline std::optional<int64_t> to_int64(LispVal v, Heap& heap) {
    auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return n.int_val;
    if (n.is_flonum() && n.float_val == std::floor(n.float_val))
        return static_cast<int64_t>(n.float_val);
    return std::nullopt;
}

/// A number as a libtorch Scalar: a fixnum stays an integer, a flonum a double.
inline std::optional<::torch::Scalar> to_scalar(LispVal v, Heap& heap) {
    auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return ::torch::Scalar(static_cast<int64_t>(n.int_val));
    if (n.is_flonum()) return ::torch::Scalar(n.float_val);
    return std::nullopt;
}

/// Build a shape vector from an Eta list of fixnums.
inline std::vector<int64_t> list_to_shape(LispVal v, Heap& heap) {
    std::vector<int64_t> shape;
    while (v != Nil) {
        if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) break;
        auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v));
        if (!cons) break;
        auto dim = to_int64(cons->car, heap);
        if (dim) shape.push_back(*dim);
        v = cons->cdr;
    }
    return shape;
}

inline RuntimeError torch_error(const std::string& msg) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, msg}};
}

/// Dtypes

/// Eta's name for each dtype, as a symbol: (zeros '(2 2) 'int64).
struct DtypeName {
    const char* name;
    ::torch::ScalarType type;
};

inline constexpr DtypeName dtype_names[] = {
    {"float32",  ::torch::kFloat},
    {"float64",  ::torch::kDouble},
    {"float16",  ::torch::kHalf},
    {"bfloat16", ::torch::kBFloat16},
    {"int64",    ::torch::kLong},
    {"int32",    ::torch::kInt},
    {"int16",    ::torch::kShort},
    {"int8",     ::torch::kChar},
    {"uint8",    ::torch::kByte},
    {"bool",     ::torch::kBool},
};

inline std::string dtype_list() {
    std::string out;
    for (const auto& d : dtype_names) {
        if (!out.empty()) out += ", ";
        out += d.name;
    }
    return out;
}

inline std::optional<::torch::ScalarType> dtype_from_symbol(LispVal v, InternTable& intern) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::Symbol) return std::nullopt;
    auto sv = intern.get_string(ops::payload(v));
    if (!sv) return std::nullopt;
    for (const auto& d : dtype_names)
        if (*sv == d.name) return d.type;
    return std::nullopt;
}

inline std::expected<LispVal, RuntimeError> dtype_symbol(::torch::ScalarType type, InternTable& intern) {
    for (const auto& d : dtype_names)
        if (d.type == type) return memory::factory::make_symbol(intern, d.name);
    return memory::factory::make_symbol(intern, std::string(c10::toString(type)));
}

/// The dtype argument at @p index, or the default floating dtype when it is absent.
inline std::expected<::torch::ScalarType, RuntimeError>
optional_dtype(const std::string& who, Args args, std::size_t index, InternTable& intern) {
    if (args.size() > index + 1)
        return std::unexpected(torch_error(who + ": too many arguments"));
    if (args.size() <= index) return c10::get_default_dtype_as_scalartype();
    auto dtype = dtype_from_symbol(args[index], intern);
    if (!dtype) return std::unexpected(torch_error(who + ": unknown dtype; expected one of " + dtype_list()));
    return *dtype;
}

/**
 * The device new tensors and modules are made on: CUDA device 0 when CUDA
 * came up, else the CPU. Process-wide, as the default dtype is:
 * set-default-device! changes it for every actor. Kept as one atomic word,
 * the device type and index + 1.
 */
class DefaultDevice {
public:
    static ::torch::Device get() {
        const auto code = word().load(std::memory_order_relaxed);
        return {static_cast<c10::DeviceType>(code >> 8), static_cast<c10::DeviceIndex>((code & 0xff) - 1)};
    }
    static void set(const ::torch::Device& d) {
        word().store((static_cast<std::int32_t>(d.type()) << 8) | ((d.index() + 1) & 0xff),
                     std::memory_order_relaxed);
    }

private:
    static std::atomic<std::int32_t>& word() {
        static std::atomic<std::int32_t> code{static_cast<std::int32_t>(c10::DeviceType::CPU) << 8};
        return code;
    }
};

/// Options for a new tensor: @p dtype, on the default device.
inline ::torch::TensorOptions new_tensor_options(::torch::ScalarType dtype) {
    return ::torch::TensorOptions().dtype(dtype).device(DefaultDevice::get());
}

/// A tensor made on the CPU (from Eta values or a generator's draws), moved to the default device.
inline ::torch::Tensor on_default_device(::torch::Tensor t) {
    const auto device = DefaultDevice::get();
    return t.device() == device ? std::move(t) : t.to(device);
}

/**
 * Once per process, when std.torch first registers: the default device.
 * CUDA when libtorch reports it available and ETA_TORCH_DEVICE is not "cpu";
 * else the CPU, with one line saying why when there is something to fix
 * (native/libtorch_runtime.h). ETA_TORCH_DEVICE=cuda without CUDA makes
 * every torch primitive an error instead (cuda_required_but_missing).
 */
inline bool& cuda_required_but_missing() {
    static bool missing = false;
    return missing;
}

inline void choose_default_device() {
    static std::once_flag once;
    std::call_once(once, [] {
        namespace lt = eta::native::libtorch;
        const auto requested = lt::requested_device();
        if (requested == "cpu") return;
        if (::torch::cuda::is_available()) {
            DefaultDevice::set(::torch::Device(::torch::kCUDA, 0));
            return;
        }
        if (requested == "cuda") {
            cuda_required_but_missing() = true;
            return;
        }
        if (const auto reason = lt::cpu_reason(); !reason.empty()) std::cerr << reason << "\n";
    });
}

/// The error every torch primitive gives under ETA_TORCH_DEVICE=cuda when CUDA did not start.
inline std::string cuda_required_message() {
    auto reason = eta::native::libtorch::cpu_reason();
    return "ETA_TORCH_DEVICE=cuda but CUDA is not available"
        + (reason.empty() ? std::string(" (no NVIDIA driver was found)") : "; " + reason);
}

/// A std.random generator argument, or nullptr.
inline types::ByteVector* generator_arg(Heap& heap, LispVal v) {
    auto* g = ops::is_boxed(v) && ops::tag(v) == Tag::HeapObject
        ? heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(v)) : nullptr;
    return g && random::kind_of(g->data) ? g : nullptr;
}

/// @p n draws from generator @p g, normal or uniform, as a float64 CPU tensor of @p shape.
inline std::expected<::torch::Tensor, std::string>
generator_draws(types::ByteVector& g, at::IntArrayRef shape, bool normal) {
    auto out = ::torch::empty(shape, ::torch::kFloat64);
    std::span<double> xs(out.data_ptr<double>(), static_cast<std::size_t>(out.numel()));
    auto filled = normal ? random::fill_normal(g.data, xs, random::NormalMethod::Inverse, false)
                         : random::fill_uniform(g.data, xs, false);
    if (!filled) return std::unexpected(filled.error());
    return out;
}

/// Conversions

/**
 * A flat Eta list of numbers (or booleans, as 1 and 0) as a 1-D tensor of
 * @p dtype, or of the default dtype.
 */
inline std::expected<::torch::Tensor, RuntimeError>
list_to_tensor(LispVal v, Heap& heap, std::optional<::torch::ScalarType> dtype = std::nullopt) {
    std::vector<double> vals;
    while (v != Nil) {
        if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject)
            return std::unexpected(torch_error("expected a proper list of numbers"));
        auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v));
        if (!cons) return std::unexpected(torch_error("expected a proper list of numbers"));
        if (cons->car == True || cons->car == False) {
            vals.push_back(cons->car == True ? 1.0 : 0.0);
        } else {
            auto d = to_double(cons->car, heap);
            if (!d) return std::unexpected(torch_error("expected a list of numbers or booleans"));
            vals.push_back(*d);
        }
        v = cons->cdr;
    }
    return on_default_device(::torch::tensor(vals, ::torch::kFloat64)
        .to(dtype.value_or(c10::get_default_dtype_as_scalartype())));
}

/**
 * Every element of @p t, in order, as Eta values: fixnums for integer
 * tensors, booleans for bool tensors, flonums for floating tensors.
 */
inline std::expected<std::vector<LispVal>, RuntimeError> tensor_values(const ::torch::Tensor& t) {
    auto flat = t.detach().flatten().cpu().contiguous();
    const auto n = flat.numel();
    std::vector<LispVal> out;
    out.reserve(static_cast<std::size_t>(n));
    const auto type = flat.scalar_type();
    if (type == ::torch::kBool) {
        const auto* p = flat.data_ptr<bool>();
        for (int64_t i = 0; i < n; ++i) out.push_back(p[i] ? True : False);
    } else if (c10::isIntegralType(type, /*includeBool=*/false)) {
        auto longs = flat.to(::torch::kLong);
        const auto* p = longs.data_ptr<int64_t>();
        for (int64_t i = 0; i < n; ++i) {
            auto enc = ops::encode(p[i]);
            if (!enc) return std::unexpected(torch_error("integer element outside the fixnum range"));
            out.push_back(*enc);
        }
    } else if (c10::isFloatingType(type)) {
        auto doubles = flat.to(::torch::kDouble);
        const auto* p = doubles.data_ptr<double>();
        for (int64_t i = 0; i < n; ++i) out.push_back(*ops::encode(p[i]));
    } else {
        return std::unexpected(torch_error(std::string("tensors of dtype ") + c10::toString(type) + " are not supported"));
    }
    return out;
}

/// Flat tensor to Eta list.
inline std::expected<LispVal, RuntimeError> tensor_to_list(const ::torch::Tensor& t, Heap& heap) {
    auto values = tensor_values(t);
    if (!values) return std::unexpected(values.error());
    /// The list built so far is held only in `result` while the next cell allocates.
    auto roots = heap.make_external_root_frame();
    LispVal result = Nil;
    for (auto it = values->rbegin(); it != values->rend(); ++it) {
        auto cell = memory::factory::make_cons(heap, *it, result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/**
 * An operand of an element-wise operator: a tensor, or a number, which takes
 * part as a wrapped scalar (as a Python number does in PyTorch). A number
 * does not change the tensor's dtype, except that an integer tensor with a
 * flonum gives the default floating dtype.
 */
inline std::optional<::torch::Tensor> tensor_operand(Heap& heap, LispVal v) {
    if (auto* t = get_tensor(heap, v)) return t->tensor;
    if (auto s = to_scalar(v, heap)) return at::native::wrapped_scalar_tensor(*s);
    return std::nullopt;
}

/**
 * A clamp bound, a number or a tensor, on @p device. The arithmetic operators
 * take a number's CPU scalar tensor beside a GPU tensor; clamp does not.
 */
inline std::optional<::torch::Tensor> clamp_bound(Heap& heap, LispVal v, const ::torch::Device& device) {
    auto b = tensor_operand(heap, v);
    if (b && b->device() != device) b = b->to(device);
    return b;
}

/// The two operands of a binary operator: tensors or numbers, at least one a tensor.
inline std::optional<std::pair<::torch::Tensor, ::torch::Tensor>>
tensor_operands(Heap& heap, LispVal a, LispVal b) {
    if (!get_tensor(heap, a) && !get_tensor(heap, b)) return std::nullopt;
    auto ta = tensor_operand(heap, a);
    auto tb = tensor_operand(heap, b);
    if (!ta || !tb) return std::nullopt;
    return std::pair{std::move(*ta), std::move(*tb)};
}

/// The tensors of a proper Eta list of tensors, in order.
inline std::expected<std::vector<::torch::Tensor>, RuntimeError>
tensor_list(Heap& heap, LispVal v, const std::string& who) {
    std::vector<::torch::Tensor> out;
    while (v != Nil) {
        auto* cons = ops::is_boxed(v) && ops::tag(v) == Tag::HeapObject
            ? heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v)) : nullptr;
        auto* t = cons ? get_tensor(heap, cons->car) : nullptr;
        if (!t) return std::unexpected(torch_error(who + ": a list of tensors required"));
        out.push_back(t->tensor);
        v = cons->cdr;
    }
    return out;
}

/// A dimension or index argument: an integer.
inline std::expected<int64_t, RuntimeError> int_arg(Heap& heap, LispVal v, const std::string& who, const char* what) {
    if (auto n = to_int64(v, heap)) return *n;
    return std::unexpected(torch_error(who + ": " + what + " must be an integer"));
}

/// A tensor argument.
inline std::expected<::torch::Tensor, RuntimeError> tensor_arg(Heap& heap, LispVal v, const std::string& who, const char* what) {
    if (auto* t = get_tensor(heap, v)) return t->tensor;
    return std::unexpected(torch_error(who + ": " + what + " must be a tensor"));
}

inline types::Cons* cons_of(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v));
}

/// A string argument: a path or a device.
inline std::expected<std::string, RuntimeError>
string_arg(InternTable& intern, LispVal v, const std::string& who, const char* what) {
    if (ops::is_boxed(v) && ops::tag(v) == Tag::String) {
        if (auto sv = intern.get_string(ops::payload(v))) return std::string(*sv);
    }
    return std::unexpected(torch_error(who + ": " + what + " must be a string"));
}

/// The name of a symbol or a string; the keys of an association list may be either.
inline std::optional<std::string> name_of(InternTable& intern, LispVal v) {
    if (!ops::is_boxed(v) || (ops::tag(v) != Tag::Symbol && ops::tag(v) != Tag::String)) return std::nullopt;
    auto sv = intern.get_string(ops::payload(v));
    if (!sv) return std::nullopt;
    return std::string(*sv);
}

/// The pairs of a proper association list, in order.
inline std::expected<std::vector<std::pair<LispVal, LispVal>>, RuntimeError>
alist_pairs(Heap& heap, LispVal v, const std::string& who, const char* what) {
    std::vector<std::pair<LispVal, LispVal>> out;
    while (v != Nil) {
        auto* cell = cons_of(heap, v);
        auto* pair = cell ? cons_of(heap, cell->car) : nullptr;
        if (!pair) return std::unexpected(torch_error(who + ": " + what + " must be an association list"));
        out.emplace_back(pair->car, pair->cdr);
        v = cell->cdr;
    }
    return out;
}

/// The number at @p index, or @p fallback when the argument is absent.
inline std::optional<double> optional_number(Heap& heap, Args args, std::size_t index, double fallback) {
    if (args.size() <= index) return fallback;
    return to_double(args[index], heap);
}

/**
 * An association list of tensors, keyed by symbols, in the order given:
 * the result of nn/named-parameters and torch/load-tensors.
 */
inline std::expected<LispVal, RuntimeError>
named_tensor_alist(Heap& heap, InternTable& intern,
                   const std::vector<std::pair<std::string, ::torch::Tensor>>& named) {
    /// Each new tensor, pair and the list so far are held only in locals while the next object allocates.
    auto roots = heap.make_external_root_frame();
    LispVal result = Nil;
    for (auto it = named.rbegin(); it != named.rend(); ++it) {
        auto key = memory::factory::make_symbol(intern, it->first);
        if (!key) return std::unexpected(key.error());
        auto tensor = factory::make_tensor(heap, it->second);
        if (!tensor) return std::unexpected(tensor.error());
        roots.push(*tensor);
        auto pair = memory::factory::make_cons(heap, *key, *tensor);
        if (!pair) return std::unexpected(pair.error());
        roots.push(*pair);
        auto cell = memory::factory::make_cons(heap, *pair, result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/// Optimisers

/**
 * What an optimiser updates: a module's parameters, or a list of tensors,
 * each of which must require grad (see torch/parameter).
 */
inline std::expected<std::vector<::torch::Tensor>, RuntimeError>
optim_params(Heap& heap, LispVal v, const std::string& who) {
    std::vector<::torch::Tensor> params;
    if (auto* m = get_nn_module(heap, v)) {
        params = m->module->parameters();
    } else {
        auto list = tensor_list(heap, v, who);
        if (!list) return std::unexpected(torch_error(who + ": a module or a list of tensors required"));
        params = std::move(*list);
    }
    if (params.empty()) return std::unexpected(torch_error(who + ": there are no parameters to update"));
    for (const auto& p : params) {
        if (!p.requires_grad())
            return std::unexpected(torch_error(who + ": every tensor must require grad (see parameter)"));
    }
    return params;
}

/// The options of an optimiser, from an association list such as '((momentum . 0.9)).
struct OptimOptions {
    std::optional<std::tuple<double, double>> betas;
    std::optional<double> eps;
    std::optional<double> weight_decay;
    std::optional<double> momentum;
};

inline std::expected<OptimOptions, RuntimeError>
optim_options(Heap& heap, InternTable& intern, Args args, std::size_t index,
              const std::string& who, std::initializer_list<std::string_view> allowed) {
    OptimOptions out;
    if (args.size() <= index) return out;
    if (args.size() > index + 1) return std::unexpected(torch_error(who + ": too many arguments"));
    std::string names;
    for (auto name : allowed) names += (names.empty() ? "" : ", ") + std::string(name);
    auto pairs = alist_pairs(heap, args[index], who, "the options");
    if (!pairs) return std::unexpected(pairs.error());
    for (const auto& [key, value] : *pairs) {
        auto name = name_of(intern, key);
        if (!name || std::find(allowed.begin(), allowed.end(), *name) == allowed.end())
            return std::unexpected(torch_error(who + ": the options are " + names));
        if (*name == "betas") {
            auto* first = cons_of(heap, value);
            auto* second = first ? cons_of(heap, first->cdr) : nullptr;
            auto b1 = first ? to_double(first->car, heap) : std::nullopt;
            auto b2 = second ? to_double(second->car, heap) : std::nullopt;
            if (!b1 || !b2 || second->cdr != Nil)
                return std::unexpected(torch_error(who + ": betas must be a list of two numbers"));
            out.betas = std::tuple{*b1, *b2};
            continue;
        }
        auto x = to_double(value, heap);
        if (!x) return std::unexpected(torch_error(who + ": " + *name + " must be a number"));
        if (*name == "eps") out.eps = *x;
        else if (*name == "weight-decay") out.weight_decay = *x;
        else out.momentum = *x;
    }
    return out;
}

/// (optim/adam params lr [options]) and (optim/adamw ...): the same options, two optimisers.
template <typename Optimizer, typename Options>
std::expected<LispVal, RuntimeError>
make_adam(Heap& heap, InternTable& intern, Args args, const std::string& who, const std::string& label) {
    auto params = optim_params(heap, args[0], who);
    if (!params) return std::unexpected(params.error());
    auto lr = to_double(args[1], heap);
    if (!lr) return std::unexpected(torch_error(who + ": lr must be a number"));
    auto opts = optim_options(heap, intern, args, 2, who, {"betas", "eps", "weight-decay"});
    if (!opts) return std::unexpected(opts.error());
    Options options(*lr);
    if (opts->betas) options.betas(*opts->betas);
    if (opts->eps) options.eps(*opts->eps);
    if (opts->weight_decay) options.weight_decay(*opts->weight_decay);
    auto opt = std::make_shared<Optimizer>(std::move(*params), options);
    return factory::make_optimizer(heap, std::move(opt), label + "(lr=" + std::to_string(*lr) + ")");
}

/**
 * Grad mode per VM. libtorch's grad mode is thread-local, and an actor's VM
 * may run on more than one scheduler thread, so with-no-grad sets a flag for
 * its VM here and every primitive constructs a NoGradGuard from it for the
 * length of the call. A VM appears in the set only while grad is off in it.
 */
class GradModes {
public:
    static GradModes& instance() {
        static GradModes modes;
        return modes;
    }

    /// Whether grad is off in any VM: one atomic load when it is in none.
    [[nodiscard]] bool any_off() const noexcept { return count_.load(std::memory_order_acquire) != 0; }

    [[nodiscard]] bool off(const void* vm) const {
        std::lock_guard lock(mutex_);
        return off_.contains(vm);
    }

    void set_enabled(const void* vm, bool enabled) {
        std::lock_guard lock(mutex_);
        if (enabled) off_.erase(vm);
        else off_.insert(vm);
        count_.store(off_.size(), std::memory_order_release);
    }

private:
    mutable std::mutex mutex_;
    std::unordered_set<const void*> off_;
    std::atomic<std::size_t> count_{0};
};

/// Registration

inline void register_torch_primitives(BuiltinEnvironment& env, Heap& heap,
                                       [[maybe_unused]] InternTable& intern_table,
                                       [[maybe_unused]] vm::VM* vm = nullptr) {
    const auto rt = eta::runtime::PrimitiveRuntime::for_registration(heap, intern_table, vm);

    choose_default_device();

    /**
     * Every primitive is registered through `def`, which turns an exception
     * from libtorch (a shape mismatch, a dtype it does not support, a failed
     * file read) into a runtime error naming the primitive, and runs the call
     * without recording a graph when with-no-grad is in effect in its VM.
     * Under ETA_TORCH_DEVICE=cuda without CUDA, every call is an error.
     */
    auto def = [&env, rt](std::string name, uint32_t arity, bool has_rest, auto fn) {
        env.register_builtin(name, arity, has_rest,
            [rt, name, fn = std::move(fn)](Args args) -> std::expected<LispVal, RuntimeError> {
                try {
                    if (cuda_required_but_missing()) return std::unexpected(torch_error(name + ": " + cuda_required_message()));
                    std::optional<::torch::NoGradGuard> no_grad;
                    auto& modes = GradModes::instance();
                    if (modes.any_off() && modes.off(rt.vm())) no_grad.emplace();
                    return fn(args);
                } catch (const c10::Error& e) {
                    return std::unexpected(torch_error(name + ": " + e.what_without_backtrace()));
                } catch (const std::exception& e) {
                    return std::unexpected(torch_error(name + ": " + e.what()));
                }
            });
    };

    /// Tensor creation

    /**
     * (torch/tensor number-or-list option ...)
     *   Each option is a dtype symbol or #t (requires grad).
     */
    def("torch/tensor", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto dtype = c10::get_default_dtype_as_scalartype();
        bool requires_grad = false;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == True) { requires_grad = true; continue; }
            auto d = dtype_from_symbol(args[i], rt.intern_table());
            if (!d) return std::unexpected(torch_error("torch/tensor: options are a dtype (" + dtype_list() + ") or #t"));
            dtype = *d;
        }
        ::torch::Tensor t;
        if (auto s = to_scalar(args[0], heap)) {
            t = ::torch::scalar_tensor(*s, new_tensor_options(dtype));
        } else {
            auto list = list_to_tensor(args[0], heap, dtype);
            if (!list) return std::unexpected(torch_error("torch/tensor: a number or a list of numbers required"));
            t = std::move(*list);
        }
        if (requires_grad) t.set_requires_grad(true);
        return factory::make_tensor(heap, std::move(t));
    });

    /// (torch/ones shape-list [dtype])
    def("torch/ones", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto shape = list_to_shape(args[0], heap);
        if (shape.empty()) return std::unexpected(torch_error("torch/ones: invalid shape"));
        auto dtype = optional_dtype("torch/ones", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::ones(shape, new_tensor_options(*dtype)));
    });

    /// (torch/zeros shape-list [dtype])
    def("torch/zeros", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto shape = list_to_shape(args[0], heap);
        if (shape.empty()) return std::unexpected(torch_error("torch/zeros: invalid shape"));
        auto dtype = optional_dtype("torch/zeros", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::zeros(shape, new_tensor_options(*dtype)));
    });

    /**
     * (torch/randn shape-list [dtype] [g]), dtype floating. With g, a std.random
     * generator, the draws are random:normal-vector!'s from g, made on the CPU
     * and copied to the default device once; else libtorch's generator on that
     * device, which manual-seed seeds.
     */
    def("torch/randn", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "torch/randn";
        auto shape = list_to_shape(args[0], heap);
        if (shape.empty()) return std::unexpected(torch_error(who + ": invalid shape"));
        auto dtype = c10::get_default_dtype_as_scalartype();
        types::ByteVector* g = nullptr;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (auto* gen = generator_arg(heap, args[i]); gen && !g) { g = gen; continue; }
            auto d = dtype_from_symbol(args[i], rt.intern_table());
            if (!d || i > 2) return std::unexpected(torch_error(who + ": options are a dtype (" + dtype_list()
                + ") and a std.random generator"));
            dtype = *d;
        }
        if (!g) return factory::make_tensor(heap, ::torch::randn(shape, new_tensor_options(dtype)));
        if (!c10::isFloatingType(dtype)) return std::unexpected(torch_error(who + ": the dtype must be floating"));
        auto draws = generator_draws(*g, shape, true);
        if (!draws) return std::unexpected(torch_error(who + ": " + draws.error()));
        return factory::make_tensor(heap, on_default_device(draws->to(dtype)));
    });

    /**
     * (torch/randperm n [dtype] [g]): 0 .. n-1 in a random order, int64 unless
     * dtype says otherwise. With g, a std.random generator, a Fisher-Yates
     * shuffle drawing from g (random:integer's draws), on the CPU.
     */
    def("torch/randperm", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "torch/randperm";
        auto n = to_int64(args[0], heap);
        if (!n || *n < 0) return std::unexpected(torch_error(who + ": a non-negative integer n required"));
        auto dtype = ::torch::kLong;
        types::ByteVector* g = nullptr;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (auto* gen = generator_arg(heap, args[i]); gen && !g) { g = gen; continue; }
            auto d = dtype_from_symbol(args[i], rt.intern_table());
            if (!d || i > 2) return std::unexpected(torch_error(who + ": options are a dtype (" + dtype_list()
                + ") and a std.random generator"));
            dtype = *d;
        }
        if (!g) return factory::make_tensor(heap, ::torch::randperm(*n, new_tensor_options(dtype)));
        auto perm = ::torch::arange(*n, ::torch::kLong);
        auto* p = perm.data_ptr<int64_t>();
        for (int64_t i = *n - 1; i > 0; --i) {
            auto j = random::integer(g->data, i + 1);
            if (!j) return std::unexpected(torch_error(who + ": " + j.error()));
            std::swap(p[i], p[*j]);
        }
        return factory::make_tensor(heap, on_default_device(perm.to(dtype)));
    });

    /// (torch/manual-seed seed)
    def("torch/manual-seed", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto seed = to_int64(args[0], heap);
        if (!seed || *seed < 0)
            return std::unexpected(torch_error("torch/manual-seed: non-negative integer seed required"));
        ::torch::manual_seed(static_cast<uint64_t>(*seed));
        return args[0];
    });

    /// (torch/fill-uniform! t g [antithetic]) and (torch/fill-normal! t g [antithetic] [inverse | ziggurat]):
    /// the draws random:uniform-vector! or random:normal-vector! would give from a std.random
    /// generator, in element order, rounded to the tensor's dtype.
    const auto def_random_fill = [&def, rt](const char* name, bool normal) {
        def(name, 2, true, [rt, name, normal](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            const std::string who(name);
            auto* t = get_tensor(heap, args[0]);
            if (!t) return std::unexpected(torch_error(who + ": tensor required"));
            if (!t->tensor.is_floating_point()) {
                return std::unexpected(torch_error(who + ": the tensor must have a floating dtype"));
            }
            bool antithetic = false;
            auto method = random::NormalMethod::Inverse;
            for (std::size_t i = 2; i < args.size(); ++i) {
                std::string_view flag;
                if (ops::is_boxed(args[i]) && ops::tag(args[i]) == Tag::Symbol) {
                    if (auto name = rt.intern_table().get_string(ops::payload(args[i]))) flag = *name;
                }
                if (flag == "antithetic") antithetic = true;
                else if (normal && flag == "inverse") method = random::NormalMethod::Inverse;
                else if (normal && flag == "ziggurat") method = random::NormalMethod::Ziggurat;
                else return std::unexpected(torch_error(who + (normal
                    ? ": options are 'antithetic, 'inverse, 'ziggurat" : ": the option is 'antithetic")));
            }
            auto* g = ops::is_boxed(args[1]) && ops::tag(args[1]) == Tag::HeapObject
                ? heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(args[1])) : nullptr;
            if (!g || !random::kind_of(g->data)) {
                return std::unexpected(torch_error(who + ": not a random generator (see random:new)"));
            }
            std::vector<double> xs(static_cast<std::size_t>(t->tensor.numel()));
            auto filled = normal ? random::fill_normal(g->data, xs, method, antithetic)
                                 : random::fill_uniform(g->data, xs, antithetic);
            if (!filled) return std::unexpected(torch_error(who + ": " + filled.error()));
            ::torch::NoGradGuard no_grad;
            t->tensor.copy_(::torch::from_blob(xs.data(), t->tensor.sizes(), ::torch::kFloat64));
            return args[0];
        });
    };
    def_random_fill("torch/fill-uniform!", false);
    def_random_fill("torch/fill-normal!", true);

    /// (torch/arange start end step [dtype])
    def("torch/arange", 3, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto s = to_scalar(args[0], heap), e = to_scalar(args[1], heap), st = to_scalar(args[2], heap);
        if (!s || !e || !st) return std::unexpected(torch_error("torch/arange: numeric args required"));
        auto dtype = optional_dtype("torch/arange", args, 3, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::arange(*s, *e, *st, new_tensor_options(*dtype)));
    });

    /// (torch/linspace start end steps)
    def("torch/linspace", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto s = to_double(args[0], heap), e = to_double(args[1], heap);
        auto n = to_int64(args[2], heap);
        if (!s || !e || !n) return std::unexpected(torch_error("torch/linspace: numeric args required"));
        return factory::make_tensor(heap, ::torch::linspace(*s, *e, *n,
            new_tensor_options(c10::get_default_dtype_as_scalartype())));
    });

    /// (torch/from-list list [dtype])
    def("torch/from-list", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto dtype = optional_dtype("torch/from-list", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        auto t = list_to_tensor(args[0], heap, *dtype);
        if (!t) return std::unexpected(torch_error("torch/from-list: " + std::get<VMError>(t.error()).message));
        return factory::make_tensor(heap, std::move(*t));
    });

    /// Dtypes

    /// (torch/dtype t) -> symbol, e.g. float64
    def("torch/dtype", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto* t = get_tensor(rt.heap(), args[0]);
        if (!t) return std::unexpected(torch_error("torch/dtype: tensor required"));
        return dtype_symbol(t->tensor.scalar_type(), rt.intern_table());
    });

    /// (torch/to-dtype t dtype) -> a copy in dtype (t itself if it is already)
    def("torch/to-dtype", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/to-dtype: tensor required"));
        auto dtype = dtype_from_symbol(args[1], rt.intern_table());
        if (!dtype) return std::unexpected(torch_error("torch/to-dtype: unknown dtype; expected one of " + dtype_list()));
        return factory::make_tensor(heap, t->tensor.to(*dtype));
    });

    /**
     * (torch/view-dtype t dtype): the bytes of t read as dtype, without a
     * copy (as Tensor::view(dtype)). The last dimension scales by the ratio
     * of the element sizes, so it must divide evenly; t must be contiguous
     * in that dimension.
     */
    def("torch/view-dtype", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/view-dtype", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dtype = dtype_from_symbol(args[1], rt.intern_table());
        if (!dtype) return std::unexpected(torch_error("torch/view-dtype: unknown dtype; expected one of " + dtype_list()));
        return factory::make_tensor(heap, t->view(*dtype));
    });

    /// (torch/default-dtype) -> the dtype of new floating tensors and modules
    def("torch/default-dtype", 0, false, [rt](Args) -> std::expected<LispVal, RuntimeError> {
        return dtype_symbol(c10::get_default_dtype_as_scalartype(), rt.intern_table());
    });

    /// (torch/set-default-dtype! dtype), dtype float32 or float64; process-wide
    def("torch/set-default-dtype!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto dtype = dtype_from_symbol(args[0], rt.intern_table());
        if (!dtype || (*dtype != ::torch::kFloat && *dtype != ::torch::kDouble))
            return std::unexpected(torch_error("torch/set-default-dtype!: float32 or float64 required"));
        c10::set_default_dtype(c10::scalarTypeToTypeMeta(*dtype));
        return args[0];
    });

    /// Tensor predicates

    /// (torch/tensor? x)
    def("torch/tensor?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        return get_tensor(heap, args[0]) ? True : False;
    });

    /// Arithmetic: either argument may be a number

    auto def_elementwise = [&def, rt](std::string name, auto op) {
        def(name, 2, false, [rt, name, op](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto operands = tensor_operands(heap, args[0], args[1]);
            if (!operands)
                return std::unexpected(torch_error(name + ": tensors or numbers required, at least one a tensor"));
            return factory::make_tensor(heap, op(operands->first, operands->second));
        });
    };
    using ::torch::Tensor;
    def_elementwise("torch/add", [](const Tensor& a, const Tensor& b) { return a + b; });
    def_elementwise("torch/sub", [](const Tensor& a, const Tensor& b) { return a - b; });
    def_elementwise("torch/mul", [](const Tensor& a, const Tensor& b) { return a * b; });
    def_elementwise("torch/div", [](const Tensor& a, const Tensor& b) { return a / b; });
    def_elementwise("torch/pow", [](const Tensor& a, const Tensor& b) { return ::torch::pow(a, b); });
    /// Python's %: the result takes the sign of the divisor.
    def_elementwise("torch/remainder", [](const Tensor& a, const Tensor& b) { return ::torch::remainder(a, b); });
    /// Python's //: rounds toward negative infinity.
    def_elementwise("torch/floor-divide", [](const Tensor& a, const Tensor& b) { return ::torch::floor_divide(a, b); });

    /// Comparisons: bool tensors
    def_elementwise("torch/eq", [](const Tensor& a, const Tensor& b) { return ::torch::eq(a, b); });
    def_elementwise("torch/lt", [](const Tensor& a, const Tensor& b) { return ::torch::lt(a, b); });
    def_elementwise("torch/le", [](const Tensor& a, const Tensor& b) { return ::torch::le(a, b); });
    def_elementwise("torch/gt", [](const Tensor& a, const Tensor& b) { return ::torch::gt(a, b); });
    def_elementwise("torch/ge", [](const Tensor& a, const Tensor& b) { return ::torch::ge(a, b); });

    /// Logical: any dtype, zero is false; bool tensors
    def_elementwise("torch/logical-and", [](const Tensor& a, const Tensor& b) { return ::torch::logical_and(a, b); });
    def_elementwise("torch/logical-or", [](const Tensor& a, const Tensor& b) { return ::torch::logical_or(a, b); });

    /// Bitwise: integer and bool tensors
    def_elementwise("torch/bit-and", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_and(a, b); });
    def_elementwise("torch/bit-or", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_or(a, b); });
    def_elementwise("torch/bit-xor", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_xor(a, b); });
    def_elementwise("torch/shift-left", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_left_shift(a, b); });
    def_elementwise("torch/shift-right", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_right_shift(a, b); });

    /// (torch/where condition a b): a where condition is true, else b; a and b tensors or numbers
    def("torch/where", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* c = get_tensor(heap, args[0]);
        if (!c || c->tensor.scalar_type() != ::torch::kBool)
            return std::unexpected(torch_error("torch/where: the condition must be a bool tensor"));
        auto a = tensor_operand(heap, args[1]);
        auto b = tensor_operand(heap, args[2]);
        if (!a || !b) return std::unexpected(torch_error("torch/where: the values must be tensors or numbers"));
        return factory::make_tensor(heap, ::torch::where(c->tensor, *a, *b));
    });

    /**
     * (torch/clamp t min max): min and max are numbers, tensors or #f (no
     * bound on that side), at least one of them given.
     */
    def("torch/clamp", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/clamp", "the first argument");
        if (!t) return std::unexpected(t.error());
        if (args[1] == False && args[2] == False)
            return std::unexpected(torch_error("torch/clamp: give min, max or both"));
        std::optional<Tensor> lo, hi;
        if (args[1] != False && !(lo = clamp_bound(heap, args[1], t->device())))
            return std::unexpected(torch_error("torch/clamp: min must be a number, a tensor or #f"));
        if (args[2] != False && !(hi = clamp_bound(heap, args[2], t->device())))
            return std::unexpected(torch_error("torch/clamp: max must be a number, a tensor or #f"));
        return factory::make_tensor(heap, ::torch::clamp(*t, lo, hi));
    });

    /// (torch/matmul a b)
    def("torch/matmul", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* a = get_tensor(heap, args[0]);
        auto* b = get_tensor(heap, args[1]);
        if (!a || !b) return std::unexpected(torch_error("torch/matmul: tensor arguments required"));
        return factory::make_tensor(heap, ::torch::matmul(a->tensor, b->tensor));
    });

    /// (torch/dot a b)
    def("torch/dot", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* a = get_tensor(heap, args[0]);
        auto* b = get_tensor(heap, args[1]);
        if (!a || !b) return std::unexpected(torch_error("torch/dot: tensor arguments required"));
        return factory::make_tensor(heap, ::torch::dot(a->tensor.flatten(), b->tensor.flatten()));
    });

    /// (torch/bmm a b): batched matrix product, (b n m) x (b m p) -> (b n p)
    def("torch/bmm", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* a = get_tensor(heap, args[0]);
        auto* b = get_tensor(heap, args[1]);
        if (!a || !b) return std::unexpected(torch_error("torch/bmm: tensor arguments required"));
        return factory::make_tensor(heap, ::torch::bmm(a->tensor, b->tensor));
    });

    /// Linear algebra / distributions

    /// (torch/cholesky cov)
    def("torch/cholesky", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* cov = get_tensor(heap, args[0]);
        if (!cov) return std::unexpected(torch_error("torch/cholesky: tensor required"));

        if (cov->tensor.dim() < 2)
            return std::unexpected(torch_error("torch/cholesky: expected a matrix or batch of matrices"));
        auto n = cov->tensor.size(-1);
        auto m = cov->tensor.size(-2);
        if (n != m)
            return std::unexpected(torch_error("torch/cholesky: covariance matrix must be square"));

        return factory::make_tensor(heap, ::torch::linalg_cholesky(cov->tensor));
    });

    /// (torch/matrix-exp t)
    def("torch/matrix-exp", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/matrix-exp: tensor required"));

        return factory::make_tensor(heap, ::torch::linalg_matrix_exp(t->tensor));
    });

    /**
     * (torch/mvnormal mean cov)
     *   Draw one sample from N(mean, cov), where cov is SPD.
     *   Supports vector/batched-vector means and matrix/batched-matrix covariances.
     */
    def("torch/mvnormal", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* mean = get_tensor(heap, args[0]);
        auto* cov  = get_tensor(heap, args[1]);
        if (!mean || !cov) return std::unexpected(torch_error("torch/mvnormal: tensor arguments required"));

        if (cov->tensor.dim() < 2)
            return std::unexpected(torch_error("torch/mvnormal: covariance must be a matrix or batch of matrices"));
        auto d = cov->tensor.size(-1);
        if (cov->tensor.size(-2) != d)
            return std::unexpected(torch_error("torch/mvnormal: covariance matrix must be square"));
        if (mean->tensor.dim() < 1)
            return std::unexpected(torch_error("torch/mvnormal: mean must be a vector or batch of vectors"));
        if (mean->tensor.size(-1) != d)
            return std::unexpected(torch_error("torch/mvnormal: mean dimension must match covariance size"));

        if (mean->tensor.dim() + 1 != cov->tensor.dim())
            return std::unexpected(torch_error("torch/mvnormal: expected cov rank = mean rank + 1"));
        for (int64_t i = 0; i < mean->tensor.dim() - 1; ++i) {
            if (mean->tensor.size(i) != cov->tensor.size(i))
                return std::unexpected(torch_error("torch/mvnormal: batch dimensions of mean and covariance must match"));
        }
        if (mean->tensor.device() != cov->tensor.device())
            return std::unexpected(torch_error("torch/mvnormal: mean and covariance must be on the same device"));
        if (mean->tensor.scalar_type() != cov->tensor.scalar_type())
            return std::unexpected(torch_error("torch/mvnormal: mean and covariance must have the same dtype"));

        if (!mean->tensor.is_floating_point() || !cov->tensor.is_floating_point())
            return std::unexpected(torch_error("torch/mvnormal: mean and covariance must be floating-point tensors"));

        auto chol = ::torch::linalg_cholesky(cov->tensor);
        auto eps = ::torch::randn(mean->tensor.sizes(), mean->tensor.options());
        auto sample = mean->tensor + ::torch::matmul(chol, eps.unsqueeze(-1)).squeeze(-1);
        return factory::make_tensor(heap, std::move(sample));
    });

    /// Unary ops: (torch/<name> t)

    auto def_unary = [&def, rt](std::string name, auto op) {
        def(name, 1, false, [rt, name, op](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto* t = get_tensor(heap, args[0]);
            if (!t) return std::unexpected(torch_error(name + ": tensor required"));
            return factory::make_tensor(heap, op(t->tensor));
        });
    };
    def_unary("torch/neg", [](const Tensor& t) { return -t; });
    def_unary("torch/abs", [](const Tensor& t) { return ::torch::abs(t); });
    def_unary("torch/exp", [](const Tensor& t) { return ::torch::exp(t); });
    def_unary("torch/log", [](const Tensor& t) { return ::torch::log(t); });
    def_unary("torch/sqrt", [](const Tensor& t) { return ::torch::sqrt(t); });
    def_unary("torch/square", [](const Tensor& t) { return ::torch::square(t); });
    def_unary("torch/relu", [](const Tensor& t) { return ::torch::relu(t); });
    def_unary("torch/sigmoid", [](const Tensor& t) { return ::torch::sigmoid(t); });
    def_unary("torch/tanh", [](const Tensor& t) { return ::torch::tanh(t); });
    def_unary("torch/logical-not", [](const Tensor& t) { return ::torch::logical_not(t); });

    /// (torch/softmax t dim)
    def("torch/softmax", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        auto dim = to_int64(args[1], heap);
        if (!t || !dim) return std::unexpected(torch_error("torch/softmax: (tensor, dim) required"));
        return factory::make_tensor(heap, ::torch::softmax(t->tensor, *dim));
    });

    /// Shape ops

    def("torch/shape", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/shape: tensor required"));
        auto sizes = t->tensor.sizes();
        /// The list built so far is held only in `result` while the next cell allocates.
        auto roots = heap.make_external_root_frame();
        LispVal result = Nil;
        for (int64_t i = static_cast<int64_t>(sizes.size()) - 1; i >= 0; --i) {
            auto enc = ops::encode(sizes[i]);
            if (!enc) return std::unexpected(torch_error("torch/shape: encode error"));
            auto cell = memory::factory::make_cons(heap, *enc, result);
            if (!cell) return std::unexpected(torch_error("torch/shape: allocation error"));
            result = *cell;
            roots.push(result);
        }
        return result;
    });

    /// (torch/reshape t shape-list)
    def("torch/reshape", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/reshape: tensor required"));
        auto shape = list_to_shape(args[1], heap);
        return factory::make_tensor(heap, t->tensor.reshape(shape));
    });

    /// (torch/transpose t dim0 dim1)
    def("torch/transpose", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        auto d0 = to_int64(args[1], heap), d1 = to_int64(args[2], heap);
        if (!t || !d0 || !d1) return std::unexpected(torch_error("torch/transpose: (tensor, dim0, dim1) required"));
        return factory::make_tensor(heap, t->tensor.transpose(*d0, *d1));
    });

    /// (torch/squeeze t)
    def("torch/squeeze", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/squeeze: tensor required"));
        return factory::make_tensor(heap, t->tensor.squeeze());
    });

    /// (torch/unsqueeze t dim)
    def("torch/unsqueeze", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        auto d = to_int64(args[1], heap);
        if (!t || !d) return std::unexpected(torch_error("torch/unsqueeze: (tensor, dim) required"));
        return factory::make_tensor(heap, t->tensor.unsqueeze(*d));
    });

    /// (torch/cat tensor-list dim)
    def("torch/cat", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto tensors = tensor_list(heap, args[0], "torch/cat");
        if (!tensors) return std::unexpected(tensors.error());
        auto dim = int_arg(heap, args[1], "torch/cat", "dim");
        if (!dim) return std::unexpected(dim.error());
        return factory::make_tensor(heap, ::torch::cat(*tensors, *dim));
    });

    /// (torch/stack tensor-list dim): join equal-shaped tensors along a new dimension
    def("torch/stack", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto tensors = tensor_list(heap, args[0], "torch/stack");
        if (!tensors) return std::unexpected(tensors.error());
        auto dim = int_arg(heap, args[1], "torch/stack", "dim");
        if (!dim) return std::unexpected(dim.error());
        return factory::make_tensor(heap, ::torch::stack(*tensors, *dim));
    });

    /// (torch/narrow t dim start length): a view of `length` entries of dim from start
    def("torch/narrow", 4, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/narrow", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/narrow", "dim");
        auto start = int_arg(heap, args[2], "torch/narrow", "start");
        auto length = int_arg(heap, args[3], "torch/narrow", "length");
        if (!dim) return std::unexpected(dim.error());
        if (!start) return std::unexpected(start.error());
        if (!length) return std::unexpected(length.error());
        return factory::make_tensor(heap, t->narrow(*dim, *start, *length));
    });

    /// (torch/flatten t [start-dim [end-dim]]): dims start..end (default all) merged into one
    def("torch/flatten", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/flatten", "the first argument");
        if (!t) return std::unexpected(t.error());
        if (args.size() > 3) return std::unexpected(torch_error("torch/flatten: too many arguments"));
        int64_t start = 0, end = -1;
        if (args.size() > 1) {
            auto s = int_arg(heap, args[1], "torch/flatten", "start-dim");
            if (!s) return std::unexpected(s.error());
            start = *s;
        }
        if (args.size() > 2) {
            auto e = int_arg(heap, args[2], "torch/flatten", "end-dim");
            if (!e) return std::unexpected(e.error());
            end = *e;
        }
        return factory::make_tensor(heap, t->flatten(start, end));
    });

    /// (torch/expand t shape-list): a view repeating size-1 dims to shape; -1 keeps a dim
    def("torch/expand", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/expand", "the first argument");
        if (!t) return std::unexpected(t.error());
        return factory::make_tensor(heap, t->expand(list_to_shape(args[1], heap)));
    });

    /// (torch/contiguous t): t, or a copy laid out contiguously if t is a strided view
    def_unary("torch/contiguous", [](const Tensor& t) { return t.contiguous(); });

    /// (torch/index-select t dim index): the entries of dim at the integer tensor index (1-D)
    def("torch/index-select", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/index-select", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/index-select", "dim");
        if (!dim) return std::unexpected(dim.error());
        auto index = tensor_arg(heap, args[2], "torch/index-select", "index");
        if (!index) return std::unexpected(index.error());
        return factory::make_tensor(heap, ::torch::index_select(*t, *dim, *index));
    });

    /// (torch/gather t dim index): out[i][j] = t[index[i][j]][j] for dim 0, and so on
    def("torch/gather", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/gather", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/gather", "dim");
        if (!dim) return std::unexpected(dim.error());
        auto index = tensor_arg(heap, args[2], "torch/gather", "index");
        if (!index) return std::unexpected(index.error());
        return factory::make_tensor(heap, ::torch::gather(*t, *dim, *index));
    });

    /// (torch/index t i): t[i] with i an integer or bool tensor, on dim 0
    def("torch/index", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/index", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto i = tensor_arg(heap, args[1], "torch/index", "the index");
        if (!i) return std::unexpected(i.error());
        return factory::make_tensor(heap, t->index({*i}));
    });

    /// (torch/masked-select t mask): the entries where the bool mask is true, as a 1-D tensor
    def("torch/masked-select", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/masked-select", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto mask = tensor_arg(heap, args[1], "torch/masked-select", "the mask");
        if (!mask) return std::unexpected(mask.error());
        return factory::make_tensor(heap, ::torch::masked_select(*t, *mask));
    });

    /// (torch/fact-table->tensor ft col-idxs)
    def("torch/fact-table->tensor", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* ft = get_fact_table(heap, args[0]);
        if (!ft) return std::unexpected(torch_error("torch/fact-table->tensor: fact-table required"));

        std::vector<int64_t> col_indices;
        LispVal cols = args[1];
        while (cols != Nil) {
            if (!ops::is_boxed(cols) || ops::tag(cols) != Tag::HeapObject)
                return std::unexpected(torch_error("torch/fact-table->tensor: proper list of column indices required"));
            auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(cols));
            if (!cons)
                return std::unexpected(torch_error("torch/fact-table->tensor: proper list of column indices required"));

            auto col = to_int64(cons->car, heap);
            if (!col || *col < 0)
                return std::unexpected(torch_error("torch/fact-table->tensor: non-negative integer column index required"));
            if (static_cast<std::size_t>(*col) >= ft->columns.size())
                return std::unexpected(torch_error("torch/fact-table->tensor: column index out of range"));

            col_indices.push_back(*col);
            cols = cons->cdr;
        }

        auto live_rows = ft->live_rows();
        const int64_t row_count = static_cast<int64_t>(live_rows.size());
        const int64_t col_count = static_cast<int64_t>(col_indices.size());

        auto tensor = ::torch::zeros({row_count, col_count}, ::torch::kFloat64);
        auto* data = tensor.data_ptr<double>();
        for (int64_t r = 0; r < row_count; ++r) {
            const std::size_t row_id = live_rows[static_cast<std::size_t>(r)];
            for (int64_t c = 0; c < col_count; ++c) {
                const std::size_t col_id = static_cast<std::size_t>(col_indices[static_cast<std::size_t>(c)]);
                auto n = classify_numeric(ft->columns[col_id][row_id], heap);
                if (!n.is_valid())
                    return std::unexpected(torch_error("torch/fact-table->tensor: non-numeric cell"));
                data[r * col_count + c] = n.as_double();
            }
        }
        return factory::make_tensor(heap, on_default_device(tensor.to(c10::get_default_dtype_as_scalartype())));
    });

    /// (torch/column-l2-norm t axis)
    def("torch/column-l2-norm", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/column-l2-norm: tensor required"));

        auto axis = to_int64(args[1], heap);
        if (!axis) return std::unexpected(torch_error("torch/column-l2-norm: integer axis required"));

        auto squared = t->tensor * t->tensor;
        auto summed = squared.sum(*axis);
        return factory::make_tensor(heap, ::torch::sqrt(summed));
    });

    /// Reductions

    /// (torch/sum t)
    def("torch/sum", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/sum: tensor required"));
        return factory::make_tensor(heap, t->tensor.sum());
    });

    /// (torch/mean t)
    def("torch/mean", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/mean: tensor required"));
        return factory::make_tensor(heap, t->tensor.mean());
    });

    /// (torch/max t)
    def("torch/max", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/max: tensor required"));
        return factory::make_tensor(heap, t->tensor.max());
    });

    /// (torch/min t)
    def("torch/min", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/min: tensor required"));
        return factory::make_tensor(heap, t->tensor.min());
    });

    /// (torch/argmax t)
    def("torch/argmax", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/argmax: tensor required"));
        return factory::make_tensor(heap, t->tensor.argmax());
    });

    /// (torch/argmin t)
    def("torch/argmin", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/argmin: tensor required"));
        return factory::make_tensor(heap, t->tensor.argmin());
    });

    /// (torch/cumsum t dim): running sums along dim (integer and bool tensors sum in int64)
    def("torch/cumsum", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/cumsum", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/cumsum", "dim");
        if (!dim) return std::unexpected(dim.error());
        return factory::make_tensor(heap, ::torch::cumsum(*t, *dim));
    });

    /// (torch/any t [dim]) and (torch/all t [dim]): bool tensors, whole tensor or along dim
    const auto def_any_all = [&def, rt](std::string name, bool all) {
        def(name, 1, true, [rt, name, all](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto t = tensor_arg(heap, args[0], name, "the first argument");
            if (!t) return std::unexpected(t.error());
            if (args.size() > 2) return std::unexpected(torch_error(name + ": too many arguments"));
            if (args.size() == 1) return factory::make_tensor(heap, all ? t->all() : t->any());
            auto dim = int_arg(heap, args[1], name, "dim");
            if (!dim) return std::unexpected(dim.error());
            return factory::make_tensor(heap, all ? t->all(*dim) : t->any(*dim));
        });
    };
    def_any_all("torch/any", false);
    def_any_all("torch/all", true);

    /// Conversion

    def("torch/item", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/item: tensor required"));
        if (t->tensor.numel() != 1)
            return std::unexpected(torch_error("torch/item: scalar tensor required"));
        auto values = tensor_values(t->tensor);
        if (!values) return std::unexpected(values.error());
        return values->front();
    });

    def("torch/to-list", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/to-list: tensor required"));
        return tensor_to_list(t->tensor, heap);
    });

    def("torch/numel", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/numel: tensor required"));
        return ops::encode(t->tensor.numel());
    });

    /// Autograd

    def("torch/requires-grad!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/requires-grad!: tensor required"));
        t->tensor.set_requires_grad(args[1] != False && args[1] != Nil);
        return args[0];
    });

    def("torch/requires-grad?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/requires-grad?: tensor required"));
        return t->tensor.requires_grad() ? True : False;
    });

    def("torch/detach", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/detach: tensor required"));
        return factory::make_tensor(heap, t->tensor.detach());
    });

    def("torch/backward", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/backward: tensor required"));
        t->tensor.backward();
        return Nil;
    });

    def("torch/grad", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/grad: tensor required"));
        auto g = t->tensor.grad();
        if (!g.defined()) return Nil;
        return factory::make_tensor(heap, g);
    });

    def("torch/zero-grad!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/zero-grad!: tensor required"));
        if (t->tensor.grad().defined()) t->tensor.grad().zero_();
        return Nil;
    });

    /// (torch/parameter t): a leaf tensor that requires grad, sharing t's storage
    def("torch/parameter", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/parameter", "the argument");
        if (!t) return std::unexpected(t.error());
        if (!t->is_floating_point())
            return std::unexpected(torch_error("torch/parameter: the tensor must have a floating dtype"));
        auto p = t->detach();
        p.requires_grad_(true);
        return factory::make_tensor(heap, std::move(p));
    });

    /// (torch/grad-enabled?): whether operations in this VM record a graph
    def("torch/grad-enabled?", 0, false, [rt](Args) -> std::expected<LispVal, RuntimeError> {
        auto& modes = GradModes::instance();
        return modes.any_off() && modes.off(rt.vm()) ? False : True;
    });

    /// (torch/set-grad-enabled! flag): for this VM only; with-no-grad sets and restores it
    def("torch/set-grad-enabled!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        GradModes::instance().set_enabled(rt.vm(), args[0] != False);
        return args[0];
    });

    /**
     * In-place updates: (torch/<name>! t ...) changes t and returns it. Each
     * runs without recording a graph, so it may change a parameter (a leaf
     * that requires grad): clipping weights after a step, initialising them,
     * loading saved values. `op` returns an error message, or nothing.
     */
    const auto def_in_place = [&def, rt](std::string name, uint32_t arity, bool has_rest, auto op) {
        def(name, arity, has_rest, [rt, name, op](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto* t = get_tensor(heap, args[0]);
            if (!t) return std::unexpected(torch_error(name + ": the first argument must be a tensor"));
            ::torch::NoGradGuard no_grad;
            if (auto failed = op(heap, t->tensor, args)) return std::unexpected(torch_error(name + ": " + *failed));
            return args[0];
        });
    };
    using Failure = std::optional<std::string>;

    /// (torch/clamp! t min max): as torch/clamp, in place
    def_in_place("torch/clamp!", 3, false, [](Heap& heap, Tensor& t, Args args) -> Failure {
        if (args[1] == False && args[2] == False) return "give min, max or both";
        std::optional<Tensor> lo, hi;
        if (args[1] != False && !(lo = clamp_bound(heap, args[1], t.device()))) return "min must be a number, a tensor or #f";
        if (args[2] != False && !(hi = clamp_bound(heap, args[2], t.device()))) return "max must be a number, a tensor or #f";
        t.clamp_(lo, hi);
        return std::nullopt;
    });

    /// (torch/copy! t source): the values of source, a tensor of t's shape, into t
    def_in_place("torch/copy!", 2, false, [](Heap& heap, Tensor& t, Args args) -> Failure {
        auto* source = get_tensor(heap, args[1]);
        if (!source) return "the source must be a tensor";
        if (source->tensor.sizes() != t.sizes()) return "the source must have the shape of the tensor";
        t.copy_(source->tensor);
        return std::nullopt;
    });

    /// (torch/add! t x [alpha]): t + alpha * x, x a tensor or a number, alpha 1 by default
    def_in_place("torch/add!", 2, true, [](Heap& heap, Tensor& t, Args args) -> Failure {
        if (args.size() > 3) return "too many arguments";
        auto x = tensor_operand(heap, args[1]);
        if (!x) return "x must be a tensor or a number";
        auto alpha = args.size() > 2 ? to_scalar(args[2], heap) : std::optional<::torch::Scalar>(int64_t{1});
        if (!alpha) return "alpha must be a number";
        t.add_(*x, *alpha);
        return std::nullopt;
    });

    /// (torch/mul! t x): t * x, x a tensor or a number
    def_in_place("torch/mul!", 2, false, [](Heap& heap, Tensor& t, Args args) -> Failure {
        auto x = tensor_operand(heap, args[1]);
        if (!x) return "x must be a tensor or a number";
        t.mul_(*x);
        return std::nullopt;
    });

    /// (torch/fill! t x): every element x
    def_in_place("torch/fill!", 2, false, [](Heap& heap, Tensor& t, Args args) -> Failure {
        auto x = to_scalar(args[1], heap);
        if (!x) return "x must be a number";
        t.fill_(*x);
        return std::nullopt;
    });

    /// (torch/zero! t)
    def_in_place("torch/zero!", 1, false, [](Heap&, Tensor& t, Args) -> Failure {
        t.zero_();
        return std::nullopt;
    });

    /**
     * (torch/normal! t [mean [std]] [g]): 0 and 1 by default. The draws are
     * libtorch's, from the generator manual-seed seeds, or with g, a std.random
     * generator, random:normal-vector!'s from g, copied in once.
     */
    def_in_place("torch/normal!", 1, true, [](Heap& heap, Tensor& t, Args args) -> Failure {
        auto* g = args.size() > 1 ? generator_arg(heap, args.back()) : nullptr;
        if (g) args = args.first(args.size() - 1);
        if (args.size() > 3) return "too many arguments";
        if (!t.is_floating_point()) return "the tensor must have a floating dtype";
        auto mean = optional_number(heap, args, 1, 0.0), sd = optional_number(heap, args, 2, 1.0);
        if (!mean || !sd || *sd < 0.0) return "mean must be a number and std a non-negative number";
        if (!g) {
            t.normal_(*mean, *sd);
            return std::nullopt;
        }
        auto draws = generator_draws(*g, t.sizes(), true);
        if (!draws) return draws.error();
        t.copy_(draws->mul_(*sd).add_(*mean));
        return std::nullopt;
    });

    /// (torch/uniform! t [low [high]] [g]): 0 and 1 by default; draws as torch/normal!'s
    def_in_place("torch/uniform!", 1, true, [](Heap& heap, Tensor& t, Args args) -> Failure {
        auto* g = args.size() > 1 ? generator_arg(heap, args.back()) : nullptr;
        if (g) args = args.first(args.size() - 1);
        if (args.size() > 3) return "too many arguments";
        if (!t.is_floating_point()) return "the tensor must have a floating dtype";
        auto low = optional_number(heap, args, 1, 0.0), high = optional_number(heap, args, 2, 1.0);
        if (!low || !high || *low > *high) return "low and high must be numbers, low <= high";
        if (!g) {
            t.uniform_(*low, *high);
            return std::nullopt;
        }
        auto draws = generator_draws(*g, t.sizes(), false);
        if (!draws) return draws.error();
        t.copy_(draws->mul_(*high - *low).add_(*low));
        return std::nullopt;
    });

    /// NN Layer constructors

    def("nn/linear", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto in_f = to_int64(args[0], heap), out_f = to_int64(args[1], heap);
        if (!in_f || !out_f) return std::unexpected(torch_error("nn/linear: (in, out) required"));
        auto mod = ::torch::nn::Linear(::torch::nn::LinearOptions(*in_f, *out_f));
        if (const auto device = DefaultDevice::get(); !device.is_cpu()) mod->to(device);
        auto name = "Linear(" + std::to_string(*in_f) + ", " + std::to_string(*out_f) + ")";
        return factory::make_nn_module(heap, mod.ptr(), std::move(name));
    });

    def("nn/sequential", 0, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto seq = ::torch::nn::Sequential();
        for (size_t i = 0; i < args.size(); ++i) {
            auto* m = get_nn_module(heap, args[i]);
            if (!m) return std::unexpected(torch_error("nn/sequential: nn-module arguments required"));
            if (!m->forward_fn) return std::unexpected(torch_error("nn/sequential: module has no forward function"));
            /**
             * Wrap each sub-module's type-erased forward in a Functional node
             * because Sequential requires concrete module types with forward().
             */
            auto fn = m->forward_fn;
            seq->push_back("layer" + std::to_string(i),
                ::torch::nn::Functional([fn](::torch::Tensor t) { return fn(std::move(t)); }));
            /**
             * Also register the original module so its learnable parameters
             * (e.g. Linear weight/bias) are visible via parameters().
             * Functional wrappers are stateless and have no parameters.
             */
            if (!m->module->parameters().empty()) {
                seq->register_module("params" + std::to_string(i), m->module);
            }
        }
        return factory::make_nn_module(heap, seq.ptr(), "Sequential");
    });

    def("nn/relu-layer", 0, false, [rt]([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto mod = ::torch::nn::Functional(::torch::relu);
        return factory::make_nn_module(heap, mod.ptr(), "ReLU");
    });

    /// (nn/sigmoid-layer)
    def("nn/sigmoid-layer", 0, false, [rt]([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto mod = ::torch::nn::Sigmoid();
        return factory::make_nn_module(heap, mod.ptr(), "Sigmoid");
    });

    /// (nn/dropout rate)
    def("nn/dropout", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto rate = to_double(args[0], heap);
        if (!rate) return std::unexpected(torch_error("nn/dropout: rate required"));
        auto mod = ::torch::nn::Dropout(::torch::nn::DropoutOptions(*rate));
        return factory::make_nn_module(heap, mod.ptr(), "Dropout(" + std::to_string(*rate) + ")");
    });

    /**
     * (nn/embedding-bag weight indices offsets mode): for each bag, the sum,
     * mean or max of the rows of weight its indices pick, as
     * F::embedding_bag. indices is a 1-D integer tensor; offsets gives where
     * each bag starts in it. mode is 'sum, 'mean or 'max.
     */
    def("nn/embedding-bag", 4, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "nn/embedding-bag";
        auto weight = tensor_arg(heap, args[0], who, "weight");
        if (!weight) return std::unexpected(weight.error());
        auto indices = tensor_arg(heap, args[1], who, "indices");
        if (!indices) return std::unexpected(indices.error());
        auto offsets = tensor_arg(heap, args[2], who, "offsets");
        if (!offsets) return std::unexpected(offsets.error());
        namespace F = ::torch::nn::functional;
        auto options = F::EmbeddingBagFuncOptions().offsets(*offsets);
        const auto mode = ops::is_boxed(args[3]) && ops::tag(args[3]) == Tag::Symbol
            ? name_of(rt.intern_table(), args[3]) : std::nullopt;
        if (mode == "sum") options.mode(::torch::kSum);
        else if (mode == "mean") options.mode(::torch::kMean);
        else if (mode == "max") options.mode(::torch::kMax);
        else return std::unexpected(torch_error(who + ": mode must be 'sum, 'mean or 'max"));
        return factory::make_tensor(heap, F::embedding_bag(*indices, *weight, options));
    });

    /// NN forward / parameters

    def("nn/forward", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!m || !t) return std::unexpected(torch_error("nn/forward: (module, tensor) required"));
        if (!m->forward_fn) return std::unexpected(torch_error("nn/forward: module has no forward function"));
        auto output = m->forward_fn(t->tensor);
        return factory::make_tensor(heap, output);
    });

    def("nn/parameters", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/parameters: nn-module required"));
        /// Each new tensor and the list so far are held only in locals while the next object allocates.
        auto roots = heap.make_external_root_frame();
        LispVal result = Nil;
        auto params = m->module->parameters();
        for (int64_t i = static_cast<int64_t>(params.size()) - 1; i >= 0; --i) {
            auto tv = factory::make_tensor(heap, params[i]);
            if (!tv) return std::unexpected(torch_error("nn/parameters: allocation failed"));
            roots.push(*tv);
            auto cell = memory::factory::make_cons(heap, *tv, result);
            if (!cell) return std::unexpected(torch_error("nn/parameters: allocation failed"));
            result = *cell;
            roots.push(result);
        }
        return result;
    });

    /**
     * (nn/named-parameters m): an association list of m's parameters keyed
     * by their names as symbols (layer0.weight ...), in order; save-tensors
     * writes it and load-parameters! puts it back.
     */
    def("nn/named-parameters", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/named-parameters: nn-module required"));
        std::vector<std::pair<std::string, ::torch::Tensor>> named;
        for (const auto& item : m->module->named_parameters()) named.emplace_back(item.key(), item.value());
        return named_tensor_alist(heap, rt.intern_table(), named);
    });

    def("nn/train!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/train!: nn-module required"));
        m->module->train();
        return args[0];
    });

    def("nn/eval!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/eval!: nn-module required"));
        m->module->eval();
        return args[0];
    });

    def("nn/module?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        return get_nn_module(heap, args[0]) ? True : False;
    });

    /// Loss functions

    def("nn/mse-loss", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* p = get_tensor(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!p || !t) return std::unexpected(torch_error("nn/mse-loss: (prediction, target) required"));
        return factory::make_tensor(heap, ::torch::mse_loss(p->tensor, t->tensor));
    });

    def("nn/l1-loss", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* p = get_tensor(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!p || !t) return std::unexpected(torch_error("nn/l1-loss: (prediction, target) required"));
        return factory::make_tensor(heap, ::torch::l1_loss(p->tensor, t->tensor));
    });

    def("nn/cross-entropy-loss", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* p = get_tensor(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!p || !t) return std::unexpected(torch_error("nn/cross-entropy-loss: (input, target) required"));
        return factory::make_tensor(heap, ::torch::cross_entropy_loss(p->tensor, t->tensor));
    });

    /// Optimizers

    /**
     * (optim/sgd params lr [options]), (optim/adam ...), (optim/adamw ...):
     * params is a module or a list of tensors that require grad. options is
     * an association list: momentum and weight-decay for sgd; betas (a list
     * of two numbers), eps and weight-decay for adam and adamw.
     */
    def("optim/sgd", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "optim/sgd";
        auto params = optim_params(heap, args[0], who);
        if (!params) return std::unexpected(params.error());
        auto lr = to_double(args[1], heap);
        if (!lr) return std::unexpected(torch_error(who + ": lr must be a number"));
        auto opts = optim_options(heap, rt.intern_table(), args, 2, who, {"momentum", "weight-decay"});
        if (!opts) return std::unexpected(opts.error());
        ::torch::optim::SGDOptions options(*lr);
        if (opts->momentum) options.momentum(*opts->momentum);
        if (opts->weight_decay) options.weight_decay(*opts->weight_decay);
        auto opt = std::make_shared<::torch::optim::SGD>(std::move(*params), options);
        return factory::make_optimizer(heap, std::move(opt), "SGD(lr=" + std::to_string(*lr) + ")");
    });

    def("optim/adam", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        return make_adam<::torch::optim::Adam, ::torch::optim::AdamOptions>(
            rt.heap(), rt.intern_table(), args, "optim/adam", "Adam");
    });

    def("optim/adamw", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        return make_adam<::torch::optim::AdamW, ::torch::optim::AdamWOptions>(
            rt.heap(), rt.intern_table(), args, "optim/adamw", "AdamW");
    });

    def("optim/step!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* o = get_optimizer(heap, args[0]);
        if (!o) return std::unexpected(torch_error("optim/step!: optimizer required"));
        o->optimizer->step();
        return Nil;
    });

    def("optim/zero-grad!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* o = get_optimizer(heap, args[0]);
        if (!o) return std::unexpected(torch_error("optim/zero-grad!: optimizer required"));
        o->optimizer->zero_grad();
        return Nil;
    });

    def("optim/optimizer?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        return get_optimizer(heap, args[0]) ? True : False;
    });

    /// (optim/lr opt): the learning rate (of the first parameter group)
    def("optim/lr", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto* o = get_optimizer(rt.heap(), args[0]);
        if (!o) return std::unexpected(torch_error("optim/lr: optimizer required"));
        auto& groups = o->optimizer->param_groups();
        if (groups.empty()) return std::unexpected(torch_error("optim/lr: the optimizer has no parameter groups"));
        return memory::factory::make_flonum(groups.front().options().get_lr());
    });

    /// (optim/set-lr! opt lr): for every parameter group; a schedule calls it between steps
    def("optim/set-lr!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* o = get_optimizer(heap, args[0]);
        auto lr = to_double(args[1], heap);
        if (!o || !lr || *lr < 0.0)
            return std::unexpected(torch_error("optim/set-lr!: (optimizer, non-negative lr) required"));
        for (auto& group : o->optimizer->param_groups()) group.options().set_lr(*lr);
        return args[0];
    });

    /**
     * (optim/save opt path) and (optim/load! opt path): the optimiser's state
     * (Adam's moments, SGD's momentum buffers). Load into an optimiser of the
     * same kind built over the same parameters in the same order.
     */
    def("optim/save", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto* o = get_optimizer(rt.heap(), args[0]);
        if (!o) return std::unexpected(torch_error("optim/save: optimizer required"));
        auto path = string_arg(rt.intern_table(), args[1], "optim/save", "the path");
        if (!path) return std::unexpected(path.error());
        ::torch::serialize::OutputArchive archive;
        o->optimizer->save(archive);
        archive.save_to(*path);
        return args[0];
    });

    def("optim/load!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto* o = get_optimizer(rt.heap(), args[0]);
        if (!o) return std::unexpected(torch_error("optim/load!: optimizer required"));
        auto path = string_arg(rt.intern_table(), args[1], "optim/load!", "the path");
        if (!path) return std::unexpected(path.error());
        ::torch::serialize::InputArchive archive;
        archive.load_from(*path);
        o->optimizer->load(archive);
        return args[0];
    });

    /// Serialization

    /// (torch/save t path)
    def("torch/save", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/save: tensor required"));
        if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::String)
            return std::unexpected(torch_error("torch/save: path string required"));
        auto sv = intern_table.get_string(ops::payload(args[1]));
        if (!sv) return std::unexpected(torch_error("torch/save: invalid path"));
        ::torch::save(t->tensor, std::string(*sv));
        return Nil;
    });

    def("torch/load", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        if (!ops::is_boxed(args[0]) || ops::tag(args[0]) != Tag::String)
            return std::unexpected(torch_error("torch/load: path string required"));
        auto sv = intern_table.get_string(ops::payload(args[0]));
        if (!sv) return std::unexpected(torch_error("torch/load: invalid path"));
        ::torch::Tensor t;
        ::torch::load(t, std::string(*sv));
        return factory::make_tensor(heap, std::move(t));
    });

    /**
     * (torch/from-file path byte-offset rows row-bytes): a uint8 tensor
     * [rows, row-bytes] of the file's bytes from byte-offset, read with one
     * call into the tensor's storage (pinned when CUDA is present, so the
     * copy to the GPU can be non-blocking). A record's fields then come out
     * as narrow, contiguous and view-dtype.
     */
    def("torch/from-file", 4, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "torch/from-file";
        auto path = string_arg(rt.intern_table(), args[0], who, "the path");
        if (!path) return std::unexpected(path.error());
        auto offset = to_int64(args[1], heap), rows = to_int64(args[2], heap), row_bytes = to_int64(args[3], heap);
        if (!offset || !rows || !row_bytes || *offset < 0 || *rows < 0 || *row_bytes <= 0)
            return std::unexpected(torch_error(who + ": byte-offset and rows must be non-negative integers, row-bytes positive"));
        std::ifstream in(*path, std::ios::binary);
        if (!in) return std::unexpected(torch_error(who + ": cannot open " + *path));
        auto out = ::torch::empty({*rows, *row_bytes},
            ::torch::TensorOptions().dtype(::torch::kByte).pinned_memory(::torch::cuda::is_available()));
        const auto bytes = static_cast<std::streamsize>(*rows * *row_bytes);
        in.seekg(static_cast<std::streamoff>(*offset));
        in.read(reinterpret_cast<char*>(out.data_ptr<uint8_t>()), bytes);
        if (in.gcount() != bytes)
            return std::unexpected(torch_error(who + ": the file has fewer than " + std::to_string(bytes)
                + " bytes after byte " + std::to_string(*offset)));
        return factory::make_tensor(heap, std::move(out));
    });

    /// (torch/from-bytevector bv dtype shape): bv's bytes as a tensor of dtype and shape (a copy)
    def("torch/from-bytevector", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "torch/from-bytevector";
        auto* bv = ops::is_boxed(args[0]) && ops::tag(args[0]) == Tag::HeapObject
            ? heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(args[0])) : nullptr;
        if (!bv) return std::unexpected(torch_error(who + ": a bytevector required"));
        auto dtype = dtype_from_symbol(args[1], rt.intern_table());
        if (!dtype) return std::unexpected(torch_error(who + ": unknown dtype; expected one of " + dtype_list()));
        auto shape = list_to_shape(args[2], heap);
        int64_t count = 1;
        for (auto d : shape) count *= d;
        const auto size = static_cast<int64_t>(c10::elementSize(*dtype));
        if (shape.empty() || count * size != static_cast<int64_t>(bv->data.size()))
            return std::unexpected(torch_error(who + ": the shape must hold exactly the bytevector's "
                + std::to_string(bv->data.size()) + " bytes"));
        auto bytes = ::torch::from_blob(bv->data.data(), {static_cast<int64_t>(bv->data.size())}, ::torch::kByte);
        return factory::make_tensor(heap, on_default_device(bytes.clone().view(*dtype).reshape(shape)));
    });

    /**
     * (torch/save-tensors alist path): named tensors in one file, keys symbols
     * or strings. The format is torch.save's, a dict of name to tensor, so
     * Python's torch.load reads it. Tensors are written detached, from the CPU.
     */
    def("torch/save-tensors", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        const std::string who = "torch/save-tensors";
        auto pairs = alist_pairs(heap, args[0], who, "the tensors");
        if (!pairs) return std::unexpected(pairs.error());
        auto path = string_arg(rt.intern_table(), args[1], who, "the path");
        if (!path) return std::unexpected(path.error());
        c10::Dict<std::string, ::torch::Tensor> dict;
        for (const auto& [key, value] : *pairs) {
            auto name = name_of(rt.intern_table(), key);
            auto* t = get_tensor(heap, value);
            if (!name || !t) return std::unexpected(torch_error(who + ": each entry must be (name . tensor), name a symbol or string"));
            if (dict.contains(*name)) return std::unexpected(torch_error(who + ": the name " + *name + " appears twice"));
            dict.insert(*name, t->tensor.detach().cpu());
        }
        const auto bytes = ::torch::jit::pickle_save(c10::IValue(dict));
        std::ofstream out(*path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) return std::unexpected(torch_error(who + ": cannot write " + *path));
        return args[0];
    });

    /**
     * (torch/load-tensors path): what save-tensors wrote, or a dict of name to
     * tensor saved by Python's torch.save (a state_dict), as an association
     * list keyed by symbols, in the file's order.
     */
    def("torch/load-tensors", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        const std::string who = "torch/load-tensors";
        auto path = string_arg(rt.intern_table(), args[0], who, "the path");
        if (!path) return std::unexpected(path.error());
        std::ifstream in(*path, std::ios::binary);
        if (!in) return std::unexpected(torch_error(who + ": cannot open " + *path));
        std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto value = ::torch::jit::pickle_load(bytes);
        if (!value.isGenericDict())
            return std::unexpected(torch_error(who + ": the file does not hold a dict of name to tensor"));
        std::vector<std::pair<std::string, ::torch::Tensor>> named;
        for (const auto& entry : value.toGenericDict()) {
            if (!entry.key().isString() || !entry.value().isTensor())
                return std::unexpected(torch_error(who + ": the file does not hold a dict of name to tensor"));
            named.emplace_back(entry.key().toStringRef(), entry.value().toTensor());
        }
        return named_tensor_alist(rt.heap(), rt.intern_table(), named);
    });

    def("torch/print", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/print: tensor required"));
        std::cout << t->tensor << std::endl;
        return Nil;
    });

    /// Device management

    def("torch/cuda-available?", 0, false, []([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        return ::torch::cuda::is_available() ? True : False;
    });

    def("torch/cuda-device-count", 0, false, []([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        return ops::encode(static_cast<int64_t>(::torch::cuda::device_count()));
    });

    /// (torch/default-device) -> "cpu" or "cuda:0": where new tensors and modules are made
    def("torch/default-device", 0, false, [rt](Args) -> std::expected<LispVal, RuntimeError> {
        std::ostringstream oss;
        oss << DefaultDevice::get();
        auto id = rt.intern_table().intern(oss.str());
        if (!id) return std::unexpected(torch_error("torch/default-device: intern failed"));
        return ops::box(Tag::String, *id);
    });

    /// (torch/set-default-device! device-string), e.g. "cpu", "cuda", "cuda:1"; for every actor
    def("torch/set-default-device!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        const std::string who = "torch/set-default-device!";
        auto name = string_arg(rt.intern_table(), args[0], who, "the device");
        if (!name) return std::unexpected(name.error());
        ::torch::Device device(*name);
        if (device.is_cuda()) {
            if (!::torch::cuda::is_available())
                return std::unexpected(torch_error(who + ": CUDA is not available"));
            if (!device.has_index()) device.set_index(0);
            if (device.index() >= static_cast<c10::DeviceIndex>(::torch::cuda::device_count()))
                return std::unexpected(torch_error(who + ": there is no device " + *name));
        } else if (!device.is_cpu()) {
            return std::unexpected(torch_error(who + ": the device must be the CPU or a CUDA device"));
        }
        DefaultDevice::set(device);
        return args[0];
    });

    /// The CUDA device a CUDA primitive's optional index argument names: the default device's when absent.
    const auto cuda_index = [](Heap& heap, Args args, const std::string& who) -> std::expected<c10::DeviceIndex, RuntimeError> {
        if (args.size() > 1) return std::unexpected(torch_error(who + ": too many arguments"));
        if (args.empty()) {
            const auto d = DefaultDevice::get();
            return d.is_cuda() && d.has_index() ? d.index() : c10::DeviceIndex{0};
        }
        auto i = to_int64(args[0], heap);
        if (!i || *i < 0 || *i >= static_cast<int64_t>(::torch::cuda::device_count()))
            return std::unexpected(torch_error(who + ": not a CUDA device index"));
        return static_cast<c10::DeviceIndex>(*i);
    };

    /**
     * (torch/cuda-synchronize [index]): waits until the work queued on the
     * device is done, so a timing reads the work and not the queueing. Nothing
     * to wait for without CUDA.
     */
    def("torch/cuda-synchronize", 0, true, [rt, cuda_index](Args args) -> std::expected<LispVal, RuntimeError> {
        if (!::torch::cuda::is_available()) return Nil;
        auto index = cuda_index(rt.heap(), args, "torch/cuda-synchronize");
        if (!index) return std::unexpected(index.error());
        ::torch::cuda::synchronize(*index);
        return Nil;
    });

    /**
     * (torch/cuda-memory [index]) -> alist of bytes: allocated and
     * peak-allocated (tensors), reserved (held by libtorch's caching
     * allocator), free and total (the device's, as the driver reports them).
     */
    def("torch/cuda-memory", 0, true, [rt, cuda_index](Args args) -> std::expected<LispVal, RuntimeError> {
        const std::string who = "torch/cuda-memory";
        if (!::torch::cuda::is_available()) return std::unexpected(torch_error(who + ": CUDA is not available"));
        auto& heap = rt.heap();
        auto index = cuda_index(heap, args, who);
        if (!index) return std::unexpected(index.error());
        const auto stats = at::accelerator::getDeviceStats(*index);
        const auto [free_bytes, total_bytes] = at::accelerator::getMemoryInfo(*index);
        constexpr auto all = static_cast<std::size_t>(c10::CachingAllocator::StatType::AGGREGATE);
        const std::pair<const char*, int64_t> fields[] = {
            {"allocated", stats.allocated_bytes[all].current},
            {"peak-allocated", stats.allocated_bytes[all].peak},
            {"reserved", stats.reserved_bytes[all].current},
            {"free", static_cast<int64_t>(free_bytes)},
            {"total", static_cast<int64_t>(total_bytes)},
        };
        auto roots = heap.make_external_root_frame();
        LispVal result = Nil;
        for (auto it = std::rbegin(fields); it != std::rend(fields); ++it) {
            auto key = memory::factory::make_symbol(rt.intern_table(), it->first);
            if (!key) return std::unexpected(key.error());
            auto value = ops::encode(it->second);
            if (!value) return std::unexpected(torch_error(who + ": a byte count outside the fixnum range"));
            auto pair = memory::factory::make_cons(heap, *key, *value);
            if (!pair) return std::unexpected(pair.error());
            roots.push(*pair);
            auto cell = memory::factory::make_cons(heap, *pair, result);
            if (!cell) return std::unexpected(cell.error());
            result = *cell;
            roots.push(result);
        }
        return result;
    });

    def("torch/device", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/device: tensor required"));
        std::ostringstream oss;
        oss << t->tensor.device();
        auto id = intern_table.intern(oss.str());
        if (!id) return std::unexpected(torch_error("torch/device: intern failed"));
        return ops::box(Tag::String, *id);
    });

    /**
     *   device-string is e.g. "cpu", "cuda", "cuda:0", "cuda:1". The flag
     *   'non-blocking lets a copy from pinned memory (torch/from-file) to
     *   the GPU overlap with work already queued.
     */
    def("torch/to-device", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/to-device: tensor required as first arg"));
        if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::String)
            return std::unexpected(torch_error("torch/to-device: device string required as second arg"));
        auto sv = intern_table.get_string(ops::payload(args[1]));
        if (!sv) return std::unexpected(torch_error("torch/to-device: invalid device string"));
        bool non_blocking = false;
        if (args.size() == 3 && ops::is_boxed(args[2]) && ops::tag(args[2]) == Tag::Symbol
            && name_of(intern_table, args[2]) == "non-blocking") {
            non_blocking = true;
        } else if (args.size() > 2) {
            return std::unexpected(torch_error("torch/to-device: the only option is 'non-blocking"));
        }
        auto device = ::torch::Device(std::string(*sv));
        return factory::make_tensor(heap, t->tensor.to(::torch::TensorOptions().device(device), non_blocking));
    });

    def("nn/to-device", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/to-device: nn-module required as first arg"));
        if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::String)
            return std::unexpected(torch_error("nn/to-device: device string required as second arg"));
        auto sv = intern_table.get_string(ops::payload(args[1]));
        if (!sv) return std::unexpected(torch_error("nn/to-device: invalid device string"));
        auto device = ::torch::Device(std::string(*sv));
        m->module->to(device);
        return args[0];
    });
}


} ///< namespace eta::torch_bindings

