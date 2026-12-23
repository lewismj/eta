#pragma once

/**
 * @file tail_marks.h
 * @brief Node::tail, which says whether a call may reuse its caller's frame.
 *
 * The analyzer computes it; a pass that moves code from one position to
 * another (LetInlining) computes it again rather than adjusting it. The rules
 * are IRVisitor's: the context it passes down is the tail position.
 */

#include "eta/semantics/core_ir.h"
#include "eta/semantics/ir_visitor.h"
#include "eta/semantics/semantic_analyzer.h"

namespace eta::semantics {

/// Sets Node::tail on @p node and everything below it.
inline void mark_tail(core::Node* node, bool in_tail_context) {
    struct Marker : IRVisitor<Marker> {
        void pre_visit(core::Node* n, bool tail) { n->tail = tail; }
    };
    Marker{}.visit(node, in_tail_context);
}

/// Sets Node::tail throughout a module: its top-level forms are never in tail position.
inline void mark_tail(ModuleSemantics& mod) {
    for (auto* node : mod.toplevel_inits) mark_tail(node, false);
}

/// True when every Node::tail in @p mod is what mark_tail would set: for tests.
[[nodiscard]] inline bool tail_marks_consistent(ModuleSemantics& mod) {
    struct Checker : IRVisitor<Checker> {
        bool ok{true};
        void pre_visit(core::Node* n, bool tail) { ok = ok && n->tail == tail; }
    };
    Checker checker;
    for (auto* node : mod.toplevel_inits) checker.visit(node, false);
    return checker.ok;
}

} ///< namespace eta::semantics
