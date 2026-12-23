#pragma once

#include <cassert>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "eta/semantics/core_ir.h"
#include "eta/semantics/ir_visitor.h"
#include "eta/semantics/optimization_pass.h"
#include "eta/semantics/tail_marks.h"

namespace eta::semantics::passes {

/**
 * @brief Inlines `let`: a call whose callee is a literal lambda.
 *
 * `let`, `let*`, `letrec`, named `let`, `do` and inner defines all expand to
 * `((lambda (p ...) body) init ...)`, which makes a closure and calls it. This
 * pass gives the lambda's variables slots in the enclosing frame instead, and
 * turns the call into a core::Let, so no closure and no frame are made.
 *
 * Inlined when the lambda has no rest parameter, takes exactly the arguments
 * given (otherwise the call stays, so the arity error is the same), and the
 * enclosing frame stays within the 16-bit slot limit.
 *
 * Inner calls are inlined first, so a lambda's frame may already hold the
 * variables of lets inlined into it when it is inlined itself. Its addresses
 * are moved at its own level only: its slots by the enclosing frame's slot
 * count, its captured variables to where they come from in the enclosing
 * frame; lambdas inside it keep their own addresses, but the sources of
 * their captures move too. Slots are not shared between lets.
 *
 * The body was in tail position in its lambda and may not be in the
 * enclosing function, so tail marks are computed again for the whole module.
 *
 * What changes, though no result does: an inlined let has no frame of its
 * own in traces, profiles or the debugger; a value in one of its slots may
 * stay alive until the enclosing function returns; an actor is charged fewer
 * reductions; and recursion can go deeper before the stack limit.
 */
class LetInlining : public OptimizationPass {
public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "let-inlining";
    }

    void run(ModuleSemantics& mod) override {
        Inliner inliner{mod};
        for (auto*& node : mod.toplevel_inits) node = inliner.visit(node, false);
        mark_tail(mod);
    }

    /// The most slots a frame may have: addresses and bindings hold 16-bit slots.
    static constexpr std::uint32_t kMaxSlots = std::numeric_limits<std::uint16_t>::max();

private:
    /// Moves a lambda's own-level addresses into the frame it is inlined into.
    struct Relocator : IRVisitor<Relocator> {
        ModuleSemantics& mod;
        const core::Lambda& from;
        std::uint32_t base;
        int depth{0};  ///< lambdas entered below `from`

        Relocator(ModuleSemantics& m, const core::Lambda& f, std::uint32_t b) : mod(m), from(f), base(b) {}

        [[nodiscard]] core::Address moved(const core::Address& addr) const {
            if (const auto* local = std::get_if<core::Address::Local>(&addr.where)) {
                return core::Address{core::Address::Local{static_cast<std::uint16_t>(local->slot + base)}};
            }
            if (const auto* upval = std::get_if<core::Address::Upval>(&addr.where)) {
                assert(upval->slot < from.upval_sources.size());
                return from.upval_sources[upval->slot];
            }
            return addr;
        }

        void pre_visit(core::Node* node, bool) {
            if (depth == 0) {
                if (auto* var = std::get_if<core::Var>(&node->data)) {
                    var->addr = moved(var->addr);
                } else if (auto* set = std::get_if<core::Set>(&node->data)) {
                    set->target = moved(set->target);
                } else if (auto* let = std::get_if<core::Let>(&node->data)) {
                    /// A let inlined into `from` earlier: its slots are `from`'s.
                    for (const auto& id : let->bindings) {
                        auto& info = mod.bindings[id.id];
                        info.slot = static_cast<std::uint16_t>(info.slot + base);
                    }
                } else if (auto* lam = std::get_if<core::Lambda>(&node->data)) {
                    for (auto& source : lam->upval_sources) source = moved(source);
                }
            }
            if (std::holds_alternative<core::Lambda>(node->data)) ++depth;
        }

        core::Node* post_visit(core::Node* node, bool) {
            if (std::holds_alternative<core::Lambda>(node->data)) --depth;
            return node;
        }
    };

    struct Inliner : IRVisitor<Inliner> {
        ModuleSemantics& mod;
        /// stack_size of each enclosing function, innermost last; the module's first.
        std::vector<std::uint32_t*> frames;

        explicit Inliner(ModuleSemantics& m) : mod(m) { frames.push_back(&m.stack_size); }

        void pre_visit(core::Node* node, bool) {
            if (auto* lam = std::get_if<core::Lambda>(&node->data)) frames.push_back(&lam->stack_size);
        }

        core::Node* post_visit(core::Node* node, bool) {
            if (std::holds_alternative<core::Lambda>(node->data)) {
                frames.pop_back();
                return node;
            }
            auto* call = std::get_if<core::Call>(&node->data);
            if (!call) return node;
            auto* lam = std::get_if<core::Lambda>(&call->callee->data);
            if (!lam || !inlinable(*lam, call->args.size())) return node;

            const std::uint32_t base = *frames.back() - kFrameReserve;
            Relocator{mod, *lam, base}.visit(lam->body, false);
            for (const auto& id : lam->params) {
                auto& info = mod.bindings[id.id];
                info.slot = static_cast<std::uint16_t>(info.slot + base);
                info.kind = BindingInfo::Kind::Local;
            }
            *frames.back() += lam->stack_size - kFrameReserve;
            return mod.emplace<core::Let>(node->span, lam->params, std::move(call->args), lam->body);
        }

        [[nodiscard]] bool inlinable(const core::Lambda& lam, std::size_t argc) const {
            if (lam.arity.has_rest || lam.rest || lam.arity.optional != 0) return false;
            if (argc != lam.params.size()) return false;
            const std::uint32_t frame = *frames.back();
            if (frame < kFrameReserve || lam.stack_size < kFrameReserve) return false;
            const std::uint64_t slots = std::uint64_t{frame - kFrameReserve} + (lam.stack_size - kFrameReserve);
            return slots <= kMaxSlots;
        }
    };
};

} ///< namespace eta::semantics::passes
