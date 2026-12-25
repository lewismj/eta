# Old-format .etac fixtures

Each `v<N>/` directory holds a program compiled by the `etac` of the release
that introduced `.etac` format N:

- `vm_fixture.eta`: the source, for reading only;
- `vm_fixture.etac`: what that `etac` wrote;
- `vm_fixture.expected`: what the program printed then.

`etac_fixture_tests.cpp` loads each `.etac` in today's VM and checks that it
prints the same output. A change that breaks a fixture breaks every `.etac`
already shipped in that format.

Rules:

- Never recompile a fixture, and never edit its `.etac` or `.expected`.
- A new format version (new opcodes, a new header field) gets a new `v<N>/`,
  compiled by the release that introduces it, and a test case for it. The old
  fixtures stay while the loader still reads their format.
- The program uses builtins only, no imports, so a change to the standard
  library cannot break it. From format 11 a `.etac` names each builtin it
  uses, and the loader links it by name: a builtin may be added anywhere in
  the list, but one the fixture uses must keep its name, arity and rest flag.

The loader itself rejects an `.etac` from another compiler build as stale and
runs the source instead. The test stamps today's compiler id into a copy of
the header so that it tests the format and the opcodes, not that policy.

Format 11 dropped reading formats 3 to 10 (an older `.etac` runs its source
instead), so the format 9 fixture written by etac 0.4.7 was removed.

| Directory | Format | Written by |
| --------- | ------ | ---------- |
| `v11/`    | 11     | etac 0.5.0 (Windows, MSVC) |
