# Bytecode Compiler (`etac`)

[← Back to README](../../../README.md) · [Quick Start](../../quickstart.md) · [Build from Source](../../build.md) ·
[Architecture](../../architecture.md) ·
[NaN-Boxing](nanboxing.md) · [Bytecode & VM](bytecode-vm.md) ·
[Optimisations](optimisations.md) · [Runtime & GC](runtime.md) ·
[Modules & Stdlib](modules.md) · [Project Status](../../next-steps.md)

---

## Overview

**`etac`** is Eta's ahead-of-time bytecode compiler. It runs the full
compilation pipeline (lex → parse → expand → link → analyze → emit) and
**serializes** the resulting bytecode to a compact binary `.etac` file
instead of executing it.

The interpreter (`etai`) can then load `.etac` files directly, **skipping
every front-end stage** and jumping straight to VM execution. This is
useful for:

- **Faster startup** — large programs and library modules that rarely
  change are compiled once and loaded instantly.
- **Distribution** — ship pre-compiled `.etac` files without exposing
  source code.
- **Inspection** — the `--disasm` flag prints a human-readable
  disassembly of the emitted bytecode.

```
etac  hello.eta        →  hello.etac       # compile once
etai  hello.etac                           # run from cache (instant load)
```

---

## Quick Start

```console
# Compile an Eta source file to bytecode
$ etac cookbook/basics/hello.eta
compiled cookbook/basics/hello.eta → cookbook/basics/hello.etac (3 functions, 1 module(s))

# Run the compiled bytecode
$ etai cookbook/basics/hello.etac
Hello, world!
2432902008176640000
```

---

## CLI Reference

```
Usage: etac [options] <file.eta> [-o <file.etac>]
```

| Flag | Description |
|------|-------------|
| `-o <output>` | Output file path. Defaults to `<input>.etac`. |
| `-O`, `--optimize` | Enable IR optimization passes (let inlining, constant folding, dead code elimination). |
| `-O0` | Disable optimization (default). |
| `--disasm` | Print disassembly to stdout instead of writing a `.etac` file. |
| `--no-debug` | Strip debug info (source maps) from the output, producing a smaller file. |
| `--path <dirs>` | Module search path (semicolon-separated on Windows, colon-separated on Linux). Falls back to `ETA_MODULE_PATH`. |
| `--help` | Show the help message. |

Imports are searched in the current working directory, the project roots
discovered from the nearest `eta.toml`, and then configured module paths (or
the stdlib roots when no explicit path is set), followed by the directory of the source file containing each import. This
fallback also applies when `--path` or `ETA_MODULE_PATH` is set and follows
transitive imports.

---

## Compilation Pipeline

`etac` reuses the same six-stage pipeline as the interpreter, but
replaces the final VM execution step with binary serialization:

```mermaid
flowchart LR
    SRC["Source\n(.eta)"] --> LEX["Lexer"]
    LEX --> PAR["Parser"]
    PAR --> EXP["Expander"]
    EXP --> LNK["Module\nLinker"]
    LNK --> SEM["Semantic\nAnalyzer"]
    SEM --> OPT["Optimization\nPasses  (-O)"]
    OPT --> EMT["Emitter"]
    EMT --> SER["Serialize\n(.etac)"]
```

When `etai` is given a `.etac` file it takes the **fast-load path** —
deserializing the function registry directly into the VM:

```mermaid
flowchart LR
    ETAC[".etac file"] --> DES["Deserialize"]
    DES --> VM["VM\nExecution"]
```

---

## Optimization Passes

Every compile runs an IR optimization pipeline between semantic analysis
and bytecode emission. Primitive specialisation always runs; the `-O` flag
adds the rest, in this order:

| Pass | Description |
|------|-------------|
| **Primitive Specialisation** | Always. Lowers calls to the built-ins to dedicated VM opcodes (`+ - * /`, comparisons, `cons car cdr`, `null? pair? eq? not vector-ref vector-length`). |
| **Let Inlining** | `-O`. Runs a `let` (and `let*`, `letrec`, named `let`, `do`) in the enclosing function's frame instead of making a closure and calling it. |
| **Constant Folding** | `-O`. Evaluates compile-time-constant arithmetic expressions and replaces them with their result. |
| **Dead Code Elimination** | `-O`. Removes pure non-tail expressions in `begin` blocks. |

Passes are composable — the pipeline runs them in sequence and can be
extended with additional passes in the future.

> **Full details:** [Optimization Pipeline](optimisations.md) — architecture, IR node reference, pass authoring guide.

```console
# Compile with optimizations enabled
$ etac -O cookbook/basics/hello.eta -o hello-opt.etac
```

---

## Disassembly

The `--disasm` flag prints a human-readable dump of the emitted bytecode
to stdout, which is useful for understanding what the compiler produces
or debugging performance issues:

```console
$ etac --disasm cookbook/basics/hello.eta
```

Both `etac` and `etai` support disassembly:

| Command | What it disassembles |
|---------|---------------------|
| `etac --disasm file.eta` | Compile from source, print bytecode to stdout (no `.etac` written). |
| `etai --disasm file.eta` | Compile + execute from source, then dump the registry. |
| `etai --disasm file.etac` | Load a pre-compiled `.etac` file and dump its bytecode. |

---

## Binary Format (`.etac`)

Each `.etac` file stores a serialized `BytecodeFunctionRegistry` — the
same structure the emitter produces in memory — and, for each module, what
the loader needs to link it into the running program. The format is
designed for fast loading with minimal parsing. All integers are
little-endian; a string is a 4-byte length and its UTF-8 bytes.

```
┌──────────────────────────────────────────────────────┐
│  Magic          4 B   "ETAC"                         │
│  Version        2 B   format version (11)            │
│  Flags          2 B   debug info, package metadata,  │
│                       dependency hashes present      │
│  Source Hash    8 B   hash of the .eta source        │
│  Compiler Id   16 B   fingerprint of the etac build  │
│  Package Meta  var    (optional) name, version,      │
│                       manifest hash                  │
│  Dep Hashes    var    (optional) dependency, hash    │
├──────────────────────────────────────────────────────┤
│  Imports        var   modules the file needs loaded  │
├──────────────────────────────────────────────────────┤
│  Module Table   var   one entry per module           │
│    ├─ name, init function, global count, main slot   │
│    ├─ function range (first index, count)            │
│    ├─ owned globals    slots the module defines      │
│    ├─ imports          slot ← module, export name    │
│    ├─ exports          export name → slot            │
│    └─ primitives       slot, kind (builtin or        │
│                        extension), name, arity, rest │
├──────────────────────────────────────────────────────┤
│  Function Table var   one entry per BytecodeFunction │
│    ├─ name, arity, has_rest, stack_size              │
│    ├─ constants    tagged literals, function indices │
│    ├─ instructions (opcode:u8 + arg:u32) × n         │
│    ├─ spans        (optional) one per instruction    │
│    └─ local and upvalue names                        │
└──────────────────────────────────────────────────────┘
```

> [!NOTE]
> Use `--no-debug` to strip the spans, producing a smaller file at the cost
> of losing source-location information in error messages.

### Linking

Global slots in a `.etac` are the compiler's. Loading maps every one to the
running program's slot:

- **Primitives** by name. Each module lists the core builtins and the
  native-package (extension) primitives it uses; the loader finds each one
  in the running program by name, kind, arity and rest flag. Builtins may
  be added anywhere in the runtime's list, and packages registered in any
  order, without making a `.etac` stale.
- **Imports** by module and export name.
- **The module's own globals** to fresh slots.

A primitive the running program does not have (a package that is not a
dependency, or a builtin whose signature changed) makes the `.etac` stale.

---

## Stale Artifacts

Every `.etac` embeds a hash of the original `.eta` source text and the
fingerprint of the compiler build that wrote it. The loader treats a
`.etac` as stale, and runs the `.eta` beside it instead, when:

- it was written in another format version (only the current one is read);
- the compiler fingerprint or the source hash differs;
- the nearest package manifest has changed;
- a module uses a primitive the running program does not have.

```cpp
uint64_t hash = BytecodeSerializer::hash_source(source_text);
```

---

## Integration with `etai`

The interpreter auto-detects the `.etac` extension and uses the fast-load
path (`Driver::run_etac_file`). No special flags are needed:

```console
$ etai hello.etac          # just works — skips lex/parse/expand/link/analyze/emit
```

The fast-load path:

1. Deserializes the `BytecodeFunctionRegistry` from the binary stream.
2. Merges the deserialized functions into the interpreter's live registry.
3. Installs builtin primitives and resizes the globals vector.
4. Executes each module's `_init` function, then invokes `(defun main …)` if present.
   Supported signatures are `main()` and `main(args)`.
   When `main(args)` is used, `args` is the user argument list passed after `--`.

This means `.etac` files participate in the same module system as `.eta`
files — the prelude is loaded normally, and cross-module imports resolve
as expected.

---

## Key Source Files

| File | Role |
|------|------|
| [`main_etac.cpp`](../../../eta/tools/compiler/src/eta/compiler/main_etac.cpp) | `etac` entry point — CLI parsing, pipeline orchestration, serialization. |
| [`bytecode_serializer.h`](../../../eta/core/src/eta/runtime/vm/bytecode_serializer.h) | `BytecodeSerializer` — serialize / deserialize `.etac` binary format. |
| [`disassembler.h`](../../../eta/core/src/eta/runtime/vm/disassembler.h) | `Disassembler` — human-readable bytecode dump. |
| [`optimization_pipeline.h`](../../../eta/core/src/eta/semantics/optimization_pipeline.h) | `OptimizationPipeline` — composable IR pass runner. |
| [`constant_folding.h`](../../../eta/core/src/eta/semantics/passes/constant_folding.h) | Constant folding pass. |
| [`dead_code_elimination.h`](../../../eta/core/src/eta/semantics/passes/dead_code_elimination.h) | Dead code elimination pass. |
| [`driver.h`](../../../eta/session/src/eta/session/driver.h) | `Driver::run_etac_file` — fast-load path in the interpreter. |
