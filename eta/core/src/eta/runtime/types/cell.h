#pragma once

#include <eta/runtime/nanbox.h>

namespace eta::runtime::types {

    /**
     * A variable that is both captured by a closure and assigned with set!.
     *
     * The stack slot and every closure that captured the variable hold the
     * same cell, so an assignment through any of them is seen by all. Cells are
     * internal: the emitter reads through them, so no Eta expression ever
     * evaluates to one.
     */
    struct Cell {
        nanbox::LispVal value {nanbox::Nil};
    };

}
