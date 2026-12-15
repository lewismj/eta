#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "eta/semantics/core_ir.h"
#include "eta/semantics/ir_visitor.h"
#include "eta/semantics/semantic_analyzer.h"

namespace eta::semantics {

/**
 * Finds the variables that must live in a heap cell.
 *
 * A closure copies the variables it captures. That is enough while a variable
 * never changes after it is captured; one that is also assigned needs a cell,
 * so that the enclosing function and every closure share it.
 *
 * letrec (and so named let, do and inner defines) expands to
 *     ((lambda (f n ...) (begin (set! f e1) (set! n e2) ... body)) '() '() ...)
 * Those first assignments only initialise the variables, and are not counted
 * when no closure can hold a stale copy:
 *   - the value is a lambda in a run of lambdas. The emitter patches the
 *     closures of one run with each other's final values;
 *   - the value is anything else, and no closure made so far captures the variable.
 */
class CellAnalysis : public IRVisitor<CellAnalysis> {
public:
    explicit CellAnalysis(ModuleSemantics& mod)
        : mod_(mod), captured_(mod.bindings.size(), false), assigned_(mod.bindings.size(), false) {}

    void run() {
        for (auto* node : mod_.toplevel_inits) visit(node, false);
        for (std::size_t i = 0; i < mod_.bindings.size(); ++i) {
            mod_.bindings[i].cell = captured_[i] && assigned_[i];
        }
    }

    void pre_visit(core::Node* node, bool) {
        if (const auto* call = std::get_if<core::Call>(&node->data)) {
            if (const auto* lam = std::get_if<core::Lambda>(&call->callee->data)) {
                let_args_[lam] = &call->args;
            }
        } else if (const auto* lam = std::get_if<core::Lambda>(&node->data)) {
            for (const auto& id : lam->upvals) captured_[id.id] = true;
            lambdas_.push_back(lam);
            mark_initialisers(*lam);
        } else if (const auto* set = std::get_if<core::Set>(&node->data)) {
            if (!initialisers_.contains(set)) {
                if (const auto id = binding_of(set->target)) assigned_[id->id] = true;
            }
        }
    }

    core::Node* post_visit(core::Node* node, bool) {
        if (std::holds_alternative<core::Lambda>(node->data)) lambdas_.pop_back();
        return node;
    }

private:
    using IdSet = std::unordered_set<std::uint32_t>;

    /// Collects every variable captured by a lambda within a node.
    struct CaptureCollector : IRVisitor<CaptureCollector> {
        IdSet& out;
        explicit CaptureCollector(IdSet& o) : out(o) {}
        void pre_visit(core::Node* node, bool) {
            if (const auto* lam = std::get_if<core::Lambda>(&node->data)) {
                for (const auto& id : lam->upvals) out.insert(id.id);
            }
        }
    };

    static void collect_captures(core::Node* node, IdSet& out) {
        CaptureCollector collector{out};
        collector.visit(node, false);
    }

    /// Index of the parameter that @p addr names in @p lam.
    [[nodiscard]] std::optional<std::size_t> own_param(const core::Lambda& lam,
                                                       const core::Address& addr) const {
        const auto* local = std::get_if<core::Address::Local>(&addr.where);
        if (!local) return std::nullopt;
        for (std::size_t i = 0; i < lam.params.size(); ++i) {
            if (mod_.bindings[lam.params[i].id].slot == local->slot) return i;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<core::BindingId> binding_of(const core::Address& addr) const {
        if (lambdas_.empty()) return std::nullopt;
        const auto& lam = *lambdas_.back();
        if (const auto* upval = std::get_if<core::Address::Upval>(&addr.where)) {
            return lam.upvals[upval->slot];
        }
        if (const auto i = own_param(lam, addr)) return lam.params[*i];
        if (const auto* local = std::get_if<core::Address::Local>(&addr.where)) {
            if (lam.rest && mod_.bindings[lam.rest->id].slot == local->slot) return lam.rest;
        }
        return std::nullopt;
    }

    /// True when the lambda is applied directly and this argument is the '() placeholder.
    [[nodiscard]] bool starts_as_placeholder(const core::Lambda& lam, std::size_t param) const {
        const auto it = let_args_.find(&lam);
        if (it == let_args_.end() || param >= it->second->size()) return false;
        const auto* c = std::get_if<core::Const>(&(*it->second)[param]->data);
        return c && std::holds_alternative<std::monostate>(c->value.payload);
    }

    void mark_initialisers(const core::Lambda& lam) {
        const auto* body = std::get_if<core::Begin>(&lam.body->data);
        if (!body) return;

        struct Init { const core::Set* set; std::size_t param; };
        std::vector<Init> inits;
        std::unordered_set<std::size_t> seen;
        for (const auto* expr : body->exprs) {
            const auto* set = std::get_if<core::Set>(&expr->data);
            if (!set) break;
            const auto param = own_param(lam, set->target);
            if (!param || !seen.insert(*param).second) break;
            inits.push_back({set, *param});
        }

        const auto is_lambda = [](const Init& init) {
            return std::holds_alternative<core::Lambda>(init.set->value->data);
        };

        IdSet captured; ///< by the initial values evaluated so far
        for (std::size_t i = 0; i < inits.size();) {
            if (!is_lambda(inits[i])) {
                collect_captures(inits[i].set->value, captured);
                if (!captured.contains(lam.params[inits[i].param].id)
                    && starts_as_placeholder(lam, inits[i].param)) {
                    initialisers_.insert(inits[i].set);
                }
                ++i;
                continue;
            }
            std::size_t end = i;
            while (end < inits.size() && is_lambda(inits[end])) ++end;
            for (std::size_t k = i; k < end; ++k) {
                if (!captured.contains(lam.params[inits[k].param].id)) {
                    initialisers_.insert(inits[k].set);
                }
            }
            for (std::size_t k = i; k < end; ++k) collect_captures(inits[k].set->value, captured);
            i = end;
        }
    }

    ModuleSemantics& mod_;
    std::vector<bool> captured_;
    std::vector<bool> assigned_;
    std::vector<const core::Lambda*> lambdas_;
    std::unordered_map<const core::Lambda*, const std::vector<core::Node*>*> let_args_;
    std::unordered_set<const core::Set*> initialisers_;
};

/// Sets BindingInfo::cell on every variable that is both captured and assigned.
inline void mark_cell_bindings(ModuleSemantics& mod) {
    CellAnalysis{mod}.run();
}

} ///< namespace eta::semantics
