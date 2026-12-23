#pragma once

#include <memory>

#include "eta/semantics/optimization_pipeline.h"
#include "eta/semantics/passes/constant_folding.h"
#include "eta/semantics/passes/dead_code_elimination.h"
#include "eta/semantics/passes/let_inlining.h"

namespace eta::semantics::passes {

/**
 * The passes `etac -O` adds, in order, after the PrimitiveSpecialisation
 * the Driver always runs. Everything that compiles "as -O" (etac, eta_test
 * --optimize, the benchmarks, the differential tester) takes them from here.
 */
inline void add_optimising_passes(OptimizationPipeline& pipeline) {
    pipeline.add_pass(std::make_unique<LetInlining>());
    pipeline.add_pass(std::make_unique<ConstantFolding>());
    pipeline.add_pass(std::make_unique<DeadCodeElimination>());
}

} ///< namespace eta::semantics::passes
