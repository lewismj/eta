#pragma once

namespace eta::runtime {

namespace memory::heap { class Heap; }
namespace memory::intern { class InternTable; }
namespace vm { class VM; }

/**
 * @brief The runtime a builtin primitive works on: heap, intern table, VM.
 *
 * A primitive captures one of these (by value) instead of references to a
 * heap, intern table and VM. It is either
 *
 *  - fixed: bound when the builtin is registered, as for the main runtime;
 *    one BuiltinEnvironment per runtime, or
 *  - dynamic: resolved on each call from the VM running on this thread.
 *    One BuiltinEnvironment then serves every runtime that runs it, which
 *    is how spawned actors share their builtins instead of each building
 *    its own.
 *
 * Registration code asks for_registration(): fixed, unless a
 * DynamicRegistrationScope is active on the thread.
 *
 * The VM makes itself current (CurrentVmScope) while it executes code, in
 * call_value, and around a primitive it runs on another thread.
 */
class PrimitiveRuntime {
public:
    using Heap = memory::heap::Heap;
    using InternTable = memory::intern::InternTable;

    [[nodiscard]] static PrimitiveRuntime fixed(Heap& heap, InternTable& intern_table, vm::VM* vm) noexcept {
        PrimitiveRuntime rt;
        rt.heap_ = &heap;
        rt.intern_table_ = &intern_table;
        rt.vm_ = vm;
        return rt;
    }

    [[nodiscard]] static PrimitiveRuntime dynamic() noexcept { return PrimitiveRuntime{}; }

    [[nodiscard]] static PrimitiveRuntime for_registration(
        Heap& heap, InternTable& intern_table, vm::VM* vm) noexcept {
        return registering_dynamic() ? dynamic() : fixed(heap, intern_table, vm);
    }

    [[nodiscard]] bool is_dynamic() const noexcept { return heap_ == nullptr; }

    /// Fixed: the bound heap. Dynamic: the current VM's (aborts if none).
    [[nodiscard]] Heap& heap() const;
    [[nodiscard]] InternTable& intern_table() const;
    /// Fixed: the bound VM (may be null). Dynamic: the current VM (aborts if none).
    [[nodiscard]] vm::VM* vm() const;
    [[nodiscard]] vm::VM& vm_ref() const;

    /// The VM executing on this thread, or null.
    [[nodiscard]] static vm::VM* current_vm() noexcept;

    /**
     * Where current_vm() comes from in a module that does not run VMs
     * itself: a native sidecar has its own copy of this code, so it asks the
     * host (the function the host passes in EtaNativeApiV1::current_runtime_vm).
     * Null (the default): this module's own CurrentVmScope.
     */
    using CurrentVmSource = void* (*)();
    static void set_current_vm_source(CurrentVmSource source) noexcept;

    /// The host side of CurrentVmSource: current_vm(), untyped.
    [[nodiscard]] static void* current_vm_untyped() noexcept;

    /// Makes `vm` current on this thread for the scope's lifetime.
    class CurrentVmScope {
    public:
        explicit CurrentVmScope(vm::VM* vm) noexcept;
        ~CurrentVmScope();
        CurrentVmScope(const CurrentVmScope&) = delete;
        CurrentVmScope& operator=(const CurrentVmScope&) = delete;

    private:
        vm::VM* saved_;
    };

    /// While active, for_registration() returns dynamic runtimes.
    class DynamicRegistrationScope {
    public:
        DynamicRegistrationScope() noexcept;
        ~DynamicRegistrationScope();
        DynamicRegistrationScope(const DynamicRegistrationScope&) = delete;
        DynamicRegistrationScope& operator=(const DynamicRegistrationScope&) = delete;

    private:
        bool saved_;
    };

private:
    [[nodiscard]] static bool registering_dynamic() noexcept;
    [[nodiscard]] static vm::VM& require_current_vm();

    Heap* heap_{nullptr};
    InternTable* intern_table_{nullptr};
    vm::VM* vm_{nullptr};
};

} // namespace eta::runtime
