#pragma once

/**
 * @file vector_ops.h
 * @brief vector-ref and vector-length, shared by the primitives
 *        (core_primitives_sequences.cpp) and the VM's VectorRef and
 *        VectorLength opcodes, so both give the same results and errors.
 */

#include <cstddef>
#include <cstdint>
#include <expected>

#include "eta/runtime/error.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/numeric_value.h"
#include "eta/runtime/types/types.h"

namespace eta::runtime::vector_ops {

/// The vector @p v is, or nullptr.
[[nodiscard]] inline types::Vector* as_vector(memory::heap::Heap& heap, const nanbox::LispVal v) {
    if (!nanbox::ops::is_boxed(v) || nanbox::ops::tag(v) != nanbox::Tag::HeapObject) return nullptr;
    return heap.try_get_as<memory::heap::ObjectKind::Vector, types::Vector>(nanbox::ops::payload(v));
}

/// (vector-length vec)
[[nodiscard]] inline std::expected<nanbox::LispVal, error::RuntimeError>
length(memory::heap::Heap& heap, const nanbox::LispVal vec) {
    auto* v = as_vector(heap, vec);
    if (!v) {
        return std::unexpected(error::RuntimeError{error::VMError{
            error::RuntimeErrorCode::TypeError, "vector-length: not a vector"}});
    }
    return memory::factory::make_fixnum(heap, static_cast<std::int64_t>(v->elements.size()));
}

/// (vector-ref vec index)
[[nodiscard]] inline std::expected<nanbox::LispVal, error::RuntimeError>
ref(memory::heap::Heap& heap, const nanbox::LispVal vec, const nanbox::LispVal index) {
    auto* v = as_vector(heap, vec);
    if (!v) {
        return std::unexpected(error::RuntimeError{error::VMError{
            error::RuntimeErrorCode::TypeError, "vector-ref: not a vector"}});
    }
    const auto idx = classify_numeric(index, heap);
    if (!idx.is_valid() || idx.is_flonum() || idx.int_val < 0
        || static_cast<std::size_t>(idx.int_val) >= v->elements.size()) {
        return std::unexpected(error::RuntimeError{error::VMError{
            error::RuntimeErrorCode::TypeError, "vector-ref: index out of bounds"}});
    }
    return v->elements[static_cast<std::size_t>(idx.int_val)];
}

} ///< namespace eta::runtime::vector_ops
