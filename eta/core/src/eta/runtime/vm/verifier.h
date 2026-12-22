#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include "eta/runtime/vm/bytecode.h"

namespace eta::semantics { class BytecodeFunctionRegistry; }

namespace eta::runtime::vm {

/**
 * Bytecode verifier.
 *
 * Every function is verified before a VM runs it: code the compiler emits in
 * memory (CompilationSession), code loaded from .etac (EtacLoader) and code an
 * actor receives (Driver). It checks two things:
 *
 *  - Structure: known opcodes; constant, local, upvalue and global indices in
 *    range; jump and handler targets inside the function; MakeClosure names a
 *    function with the right number of upvalues.  A well-formed .etac file
 *    guarantees this much, so the deserializer runs this part alone.
 *  - Stack depth: following every path from the entry, no instruction takes
 *    more operands than the frame holds above its locals, paths that meet agree
 *    on the depth, and no path runs past the last instruction.
 *
 * A function that passes is marked verified; later steps of the VM plan let
 * only verified functions use the fast interpreter loop.
 */

/// What a function's code may refer to outside itself.
struct VerifyContext {
    /// Functions MakeClosure may name, by the index its constant encodes.
    const semantics::BytecodeFunctionRegistry* functions{nullptr};
    /**
     * Exclusive bound on global slots, when the layout is known.  The run loop
     * keeps its own bound check on globals, since an actor's globals grow
     * while it runs, so this check finds compiler bugs early and nothing more.
     */
    std::optional<std::uint32_t> global_limit;
};

struct VerifyError {
    std::uint32_t pc{0};
    std::string message;
};

/// The opcode, index and target checks: what a well-formed .etac guarantees.
std::expected<void, VerifyError> check_structure(const BytecodeFunction& func,
                                                 const VerifyContext& context);

/**
 * check_structure, then the stack-depth analysis.  Returns the deepest operand
 * stack any path reaches above the frame's locals.
 */
std::expected<std::uint32_t, VerifyError> verify_function(const BytecodeFunction& func,
                                                          const VerifyContext& context);

/**
 * Verify functions [begin, end) of @p registry and mark each verified.
 * Stops at the first failure and returns a message naming the function, the
 * instruction and the fault.
 */
std::expected<void, std::string> verify_registry_range(
    semantics::BytecodeFunctionRegistry& registry,
    std::uint32_t begin,
    std::uint32_t end,
    std::optional<std::uint32_t> global_limit);

/// Verify a function that lives outside any registry (it may not make closures).
std::expected<void, std::string> verify_standalone(BytecodeFunction& func,
                                                   std::optional<std::uint32_t> global_limit);

/// "bytecode verifier: <name>, instruction <pc> (<Op>): <message>"
std::string describe(const BytecodeFunction& func, const VerifyError& error);

} ///< namespace eta::runtime::vm
