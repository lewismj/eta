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
  fixtures stay.
- The program uses builtins only, no imports, so a change to the standard
  library cannot break it. It does use builtins by slot, so builtins must keep
  their slots: add new ones at the end.

The loader itself rejects an `.etac` from another compiler build or with
another builtin count as stale and runs the source instead. The test stamps
today's values into a copy of the header so that it tests the format and the
opcodes, not that policy.

| Directory | Format | Written by |
| --------- | ------ | ---------- |
| `v9/`     | 9      | etac 0.4.7 (Windows, MSVC) |
