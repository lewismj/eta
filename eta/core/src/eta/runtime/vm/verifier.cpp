#include "eta/runtime/vm/verifier.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "eta/runtime/numeric_ops.h"
#include "eta/runtime/vm/bytecode_serializer.h"
#include "eta/semantics/emitter.h"

namespace eta::runtime::vm {

namespace {

constexpr std::uint32_t kMaxFrameSlots = BytecodeSerializer::MAX_FRAME_SLOTS;

std::unexpected<VerifyError> fault(std::size_t pc, std::string message) {
    return std::unexpected(VerifyError{static_cast<std::uint32_t>(pc), std::move(message)});
}

/// Where control goes after an instruction.
enum class Flow : std::uint8_t {
    Next,     ///< the next instruction
    Jump,     ///< Jump's target only
    Branch,   ///< the next instruction and JumpIfFalse's target
    Catch,    ///< the next instruction, and SetupCatch's handler with the payload pushed
    Stop,     ///< nothing in this frame: return, tail call, throw, unimplemented opcode
};

struct Effect {
    std::uint64_t pops{0};
    std::uint64_t pushes{0};
    Flow flow{Flow::Next};
};

/**
 * Operands taken and results left on this frame's stack.  A call takes the
 * callee and its arguments and, once the callee returns, leaves its result;
 * run_loop's stack_operands() must agree with the pops here.
 */
Effect effect_of(const Instruction& instr) {
    using enum OpCode;
    const std::uint64_t arg = instr.arg;
    switch (instr.opcode) {
        case Nop:
        case PopCatch:
            return {0, 0, Flow::Next};
        case LoadConst:
        case LoadLocal:
        case LoadUpval:
        case LoadGlobal:
        case MakeLogicVar:
        case TrailMark:
            return {0, 1, Flow::Next};
        case StoreLocal:
        case StoreUpval:
        case StoreGlobal:
        case Pop:
            return {1, 0, Flow::Next};
        case Dup:
            return {1, 2, Flow::Next};
        case Car:
        case Cdr:
        case CallCC:
        case DerefLogicVar:
        case UnwindTrail:
        case CopyTerm:
        case MakeCell:
        case CellRef:
        case IsNull:
        case IsPair:
        case Not:
        case VectorLength:
            return {1, 1, Flow::Next};
        case Cons:
        case Add:
        case Sub:
        case Mul:
        case Div:
        case Eq:
        case NumCmp:
        case CallWithValues:
        case Unify:
        case IsEq:
        case VectorRef:
            return {2, 1, Flow::Next};
        case PatchClosureUpval:
        case CellSet:
            return {2, 0, Flow::Next};
        case DynamicWind:
            return {3, 1, Flow::Next};
        case Values:
            return {arg, 1, Flow::Next};
        case MakeClosure:
            return {arg & 0xFFFFu, 1, Flow::Next};
        case Call:
        case Apply:
            return {arg + 1, 1, Flow::Next};
        case TailCall:
        case TailApply:
            return {arg + 1, 0, Flow::Stop};
        case Return:
            return {1, 0, Flow::Stop};
        case Throw:
            return {2, 0, Flow::Stop};
        case Jump:
            return {0, 0, Flow::Jump};
        case JumpIfFalse:
            return {1, 0, Flow::Branch};
        case SetupCatch:
            return {0, 0, Flow::Catch};
        case _Reserved1:
        case _Reserved2:
        case WamGetVar:
        case WamGetVal:
        case WamGetConst:
        case WamGetStruct:
        case WamGetList:
        case WamPutVar:
        case WamPutVal:
        case WamPutConst:
        case WamPutStruct:
        case WamPutList:
        case WamUnifyVar:
        case WamUnifyVal:
        case WamUnifyConst:
        case WamUnifyVoid:
        case WamAllocate:
        case WamDeallocate:
        case WamCall:
        case WamExecute:
        case WamProceed:
        case WamTryMeElse:
        case WamRetryMeElse:
        case WamTrustMe:
        case WamSwitchOnTerm:
        case WamSwitchOnConst:
        case WamSwitchOnStruct:
            /// Not implemented: run_loop stops with an error.
            return {0, 0, Flow::Stop};
    }
    return {0, 0, Flow::Stop};
}

/**
 * Target of a Jump (signed) or JumpIfFalse/SetupCatch (unsigned) at @p pc.
 * Only the three jumps have one: every other opcode goes to the next
 * instruction, so this switch names those three and no others. The
 * stack-depth switch in effect_of() names every opcode, and is where a new one
 * must be considered.
 */
std::int64_t jump_target(const Instruction& instr, std::size_t pc) {
    const auto next = static_cast<std::int64_t>(pc) + 1;
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch-enum"
#endif
    switch (instr.opcode) {
        case OpCode::Jump:
            return next + static_cast<std::int32_t>(instr.arg);
        case OpCode::JumpIfFalse:
            return next + static_cast<std::int64_t>(instr.arg);
        case OpCode::SetupCatch:
            return next + static_cast<std::int64_t>(instr.arg & 0xFFFFu);
        default:
            return next;
    }
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}

std::expected<std::uint32_t, VerifyError> check_stack(const BytecodeFunction& func) {
    const auto& code = func.code;
    const std::size_t n = code.size();
    if (n == 0) return fault(0, "the function has no instructions");

    /**
     * Locals the frame is sure to have: the VM sizes a frame to
     * max(stack_size, argc), and argc is at least the arity.  A rest list is
     * stored at slot `arity`, which exists only when stack_size covers it.
     */
    const std::uint64_t local_slots = std::max(func.stack_size, func.arity);
    if (func.has_rest && func.stack_size <= func.arity)
        return fault(0, "no slot for the rest argument (stack size " +
                            std::to_string(func.stack_size) + ", arity " +
                            std::to_string(func.arity) + ")");

    std::vector<std::int64_t> depth(n, -1);
    std::vector<std::size_t> work;
    std::int64_t max_depth = 0;

    const auto reach = [&](std::size_t from, std::size_t to,
                           std::int64_t d) -> std::expected<void, VerifyError> {
        if (depth[to] < 0) {
            depth[to] = d;
            work.push_back(to);
        } else if (depth[to] != d) {
            return fault(from, "paths meet at instruction " + std::to_string(to) +
                                   " with " + std::to_string(depth[to]) + " and " +
                                   std::to_string(d) + " operands");
        }
        return {};
    };

    depth[0] = 0;
    work.push_back(0);
    while (!work.empty()) {
        const std::size_t pc = work.back();
        work.pop_back();
        const auto& instr = code[pc];
        const std::int64_t d = depth[pc];

        if ((instr.opcode == OpCode::LoadLocal || instr.opcode == OpCode::StoreLocal) &&
            instr.arg >= local_slots)
            return fault(pc, "local slot " + std::to_string(instr.arg) + " is outside the frame (" +
                                 std::to_string(local_slots) + " slots)");

        const Effect e = effect_of(instr);
        if (static_cast<std::uint64_t>(d) < e.pops)
            return fault(pc, "takes " + std::to_string(e.pops) + " operands but the stack holds " +
                                 std::to_string(d));
        const std::int64_t after =
            d - static_cast<std::int64_t>(e.pops) + static_cast<std::int64_t>(e.pushes);
        max_depth = std::max({max_depth, d, after});

        const auto fall_through = [&]() -> std::expected<void, VerifyError> {
            if (pc + 1 >= n) return fault(pc, "execution runs past the last instruction");
            return reach(pc, pc + 1, after);
        };

        switch (e.flow) {
            case Flow::Next: {
                if (auto r = fall_through(); !r) return std::unexpected(r.error());
                break;
            }
            case Flow::Jump: {
                const auto target = static_cast<std::size_t>(jump_target(instr, pc));
                /**
                 * A backward jump to the entry is a self tail call: run_loop
                 * cuts the stack back to the frame's locals.
                 */
                const bool to_entry =
                    static_cast<std::int32_t>(instr.arg) < 0 && target == 0;
                if (auto r = reach(pc, target, to_entry ? 0 : after); !r)
                    return std::unexpected(r.error());
                break;
            }
            case Flow::Branch: {
                if (auto r = fall_through(); !r) return std::unexpected(r.error());
                const auto target = static_cast<std::size_t>(jump_target(instr, pc));
                if (auto r = reach(pc, target, after); !r) return std::unexpected(r.error());
                break;
            }
            case Flow::Catch: {
                if (auto r = fall_through(); !r) return std::unexpected(r.error());
                /// A throw cuts the stack back to its depth here and pushes the payload.
                const auto handler = static_cast<std::size_t>(jump_target(instr, pc));
                max_depth = std::max(max_depth, d + 1);
                if (auto r = reach(pc, handler, d + 1); !r) return std::unexpected(r.error());
                break;
            }
            case Flow::Stop:
                break;
        }
    }

    if (max_depth > static_cast<std::int64_t>(kMaxFrameSlots))
        return fault(0, "the operand stack reaches " + std::to_string(max_depth) + " values");
    return static_cast<std::uint32_t>(max_depth);
}

} ///< namespace

std::expected<void, VerifyError> check_structure(const BytecodeFunction& func,
                                                 const VerifyContext& context) {
    const auto nconsts    = static_cast<std::uint32_t>(func.constants.size());
    const auto stack_size = func.stack_size;
    const auto nupvals    = static_cast<std::uint32_t>(func.upval_names.size());
    const auto ncode      = static_cast<std::int64_t>(func.code.size());

    const auto target_ok = [ncode](std::int64_t target) { return target >= 0 && target < ncode; };

    for (std::size_t pc = 0; pc < func.code.size(); ++pc) {
        const auto& instr = func.code[pc];

        /**
         * The WAM opcodes reserve 0x80-0xBF, so the enum has gaps: to_string()
         * is the test for a known opcode.
         */
        if (std::strcmp(to_string(instr.opcode), "Unknown") == 0)
            return fault(pc, "unknown opcode byte " +
                                 std::to_string(static_cast<unsigned>(instr.opcode)));

        if (carries_global_slot(instr.opcode) && context.global_limit
            && instr.arg >= *context.global_limit) {
            return fault(pc, "global slot " + std::to_string(instr.arg) + " of " +
                                 std::to_string(*context.global_limit));
        }

        /**
         * The opcodes whose argument indexes something or counts operands,
         * and so has a range to check; the others take any argument. A subset
         * on purpose: effect_of() is the switch that names every opcode.
         */
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch-enum"
#endif
        switch (instr.opcode) {
            case OpCode::LoadConst:
                if (instr.arg >= nconsts)
                    return fault(pc, "constant " + std::to_string(instr.arg) + " of " +
                                         std::to_string(nconsts));
                break;
            case OpCode::LoadLocal:
            case OpCode::StoreLocal:
                if (stack_size > 0 && instr.arg >= stack_size)
                    return fault(pc, "local slot " + std::to_string(instr.arg) +
                                         " beyond the stack size " + std::to_string(stack_size));
                break;
            case OpCode::MakeClosure: {
                /// arg is (const_idx << 16 | num_upvals).
                const std::uint32_t const_idx  = instr.arg >> 16;
                const std::uint32_t num_upvals = instr.arg & 0xFFFFu;
                if (const_idx >= nconsts)
                    return fault(pc, "closure constant " + std::to_string(const_idx) + " of " +
                                         std::to_string(nconsts));
                const auto fval = func.constants[const_idx];
                if (!is_func_index(fval)) return fault(pc, "closure constant is not a function");
                if (context.functions == nullptr)
                    return fault(pc, "makes a closure, but no function table was given");
                const auto* target = context.functions->get(decode_func_index(fval));
                if (target == nullptr)
                    return fault(pc, "closure of missing function " +
                                         std::to_string(decode_func_index(fval)));
                if (target->upval_names.size() != num_upvals)
                    return fault(pc, "closure captures " + std::to_string(num_upvals) +
                                         " values; the function has " +
                                         std::to_string(target->upval_names.size()) + " upvalues");
                break;
            }
            case OpCode::LoadUpval:
            case OpCode::StoreUpval:
                if (instr.arg >= nupvals)
                    return fault(pc, "upvalue " + std::to_string(instr.arg) + " of " +
                                         std::to_string(nupvals));
                break;
            case OpCode::Jump:
            case OpCode::JumpIfFalse:
                if (!target_ok(jump_target(instr, pc)))
                    return fault(pc, "jump target outside the function");
                break;
            case OpCode::SetupCatch:
                /// arg is (tag_const_idx << 16 | handler_offset).
                if ((instr.arg >> 16) >= nconsts) return fault(pc, "catch tag constant out of range");
                if (!target_ok(jump_target(instr, pc)))
                    return fault(pc, "catch handler outside the function");
                break;
            case OpCode::Call:
            case OpCode::TailCall:
            case OpCode::Values:
                /// Stack operands: nothing needs more than a whole frame's worth.
                if (instr.arg > kMaxFrameSlots) return fault(pc, "operand count too large");
                break;
            case OpCode::Apply:
            case OpCode::TailApply:
                if (instr.arg == 0) return fault(pc, "apply without its list argument");
                if (instr.arg > kMaxFrameSlots) return fault(pc, "operand count too large");
                break;
            case OpCode::NumCmp:
                if (instr.arg > numeric_ops::kMaxCmpOp) return fault(pc, "unknown comparison");
                break;
            default:
                break;
        }
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    }
    return {};
}

std::expected<std::uint32_t, VerifyError> verify_function(const BytecodeFunction& func,
                                                          const VerifyContext& context) {
    if (auto r = check_structure(func, context); !r) return std::unexpected(r.error());
    return check_stack(func);
}

std::string describe(const BytecodeFunction& func, const VerifyError& error) {
    std::string out = "bytecode verifier: ";
    out += func.name.empty() ? std::string("<anonymous>") : func.name;
    out += ", instruction " + std::to_string(error.pc);
    if (error.pc < func.code.size()) {
        out += " (";
        out += to_string(func.code[error.pc].opcode);
        out += ")";
    }
    out += ": " + error.message;
    return out;
}

std::expected<void, std::string> verify_registry_range(
    semantics::BytecodeFunctionRegistry& registry,
    std::uint32_t begin,
    std::uint32_t end,
    std::optional<std::uint32_t> global_limit) {
    const VerifyContext context{&registry, global_limit};
    for (std::uint32_t i = begin; i < end; ++i) {
        const auto* func = registry.get(i);
        if (func == nullptr) continue;
        if (func->verified) continue;
        auto r = verify_function(*func, context);
        if (!r) return std::unexpected(describe(*func, r.error()));
        registry.mark_verified(i, *r);
    }
    return {};
}

std::expected<void, std::string> verify_standalone(BytecodeFunction& func,
                                                   std::optional<std::uint32_t> global_limit) {
    const VerifyContext context{nullptr, global_limit};
    auto r = verify_function(func, context);
    if (!r) return std::unexpected(describe(func, r.error()));
    func.verified = true;
    func.max_stack_depth = *r;
    return {};
}

} ///< namespace eta::runtime::vm
