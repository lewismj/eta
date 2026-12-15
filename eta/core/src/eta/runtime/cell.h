#pragma once

#include <eta/runtime/memory/heap.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/types/cell.h>

namespace eta::runtime {

    /// The variable's value when @p v is a cell, otherwise @p v itself.
    [[nodiscard]] inline nanbox::LispVal unwrap_cell(const memory::heap::Heap& heap,
                                                     nanbox::LispVal v) {
        if (!nanbox::ops::is_boxed(v) || nanbox::ops::tag(v) != nanbox::Tag::HeapObject) return v;
        const auto* cell = heap.try_get_as<memory::heap::ObjectKind::Cell, types::Cell>(
            nanbox::ops::payload(v));
        return cell ? cell->value : v;
    }

}
