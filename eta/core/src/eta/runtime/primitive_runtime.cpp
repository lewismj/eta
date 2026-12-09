#include "eta/runtime/primitive_runtime.h"

#include <atomic>
#include <cstdlib>
#include <iostream>

#include "eta/runtime/vm/vm.h"

namespace eta::runtime {

namespace {
thread_local vm::VM* t_current_vm = nullptr;
thread_local bool t_registering_dynamic = false;
std::atomic<PrimitiveRuntime::CurrentVmSource> g_current_vm_source{nullptr};
} // namespace

vm::VM* PrimitiveRuntime::current_vm() noexcept {
    if (const auto source = g_current_vm_source.load(std::memory_order_acquire)) {
        return static_cast<vm::VM*>(source());
    }
    return t_current_vm;
}

void PrimitiveRuntime::set_current_vm_source(CurrentVmSource source) noexcept {
    g_current_vm_source.store(source, std::memory_order_release);
}

void* PrimitiveRuntime::current_vm_untyped() noexcept { return current_vm(); }

bool PrimitiveRuntime::registering_dynamic() noexcept { return t_registering_dynamic; }

vm::VM& PrimitiveRuntime::require_current_vm() {
    auto* vm = current_vm();
    if (vm == nullptr) {
        /// A shared builtin called outside any VM: a host bug, not a user error.
        std::cerr << "eta: a shared builtin primitive was called with no current VM\n";
        std::abort();
    }
    return *vm;
}

PrimitiveRuntime::Heap& PrimitiveRuntime::heap() const {
    return heap_ ? *heap_ : require_current_vm().heap();
}

PrimitiveRuntime::InternTable& PrimitiveRuntime::intern_table() const {
    return intern_table_ ? *intern_table_ : require_current_vm().intern_table();
}

vm::VM* PrimitiveRuntime::vm() const {
    return is_dynamic() ? &require_current_vm() : vm_;
}

vm::VM& PrimitiveRuntime::vm_ref() const {
    auto* v = vm();
    if (v == nullptr) {
        std::cerr << "eta: a builtin primitive needs a VM but none is bound\n";
        std::abort();
    }
    return *v;
}

PrimitiveRuntime::CurrentVmScope::CurrentVmScope(vm::VM* vm) noexcept : saved_(t_current_vm) {
    t_current_vm = vm;
}

PrimitiveRuntime::CurrentVmScope::~CurrentVmScope() { t_current_vm = saved_; }

PrimitiveRuntime::DynamicRegistrationScope::DynamicRegistrationScope() noexcept
    : saved_(t_registering_dynamic) {
    t_registering_dynamic = true;
}

PrimitiveRuntime::DynamicRegistrationScope::~DynamicRegistrationScope() {
    t_registering_dynamic = saved_;
}

} // namespace eta::runtime
