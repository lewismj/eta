# std.json

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

JSON read/write wrappers over the `%json-*` runtime primitives.

```scheme
(import std.json)
```

| Symbol | Description |
| --- | --- |
| `(json:read port)` | Parse a JSON value from `port`. |
| `(json:read-string str)` | Parse a JSON value from a string. |
| `(json:write value port)` | Serialise `value` to `port`. |
| `(json:write-string value)` | Serialise `value` to a string. |

JSON objects map to hash maps (string keys), arrays to vectors, `null` to
`'()`, and booleans to `#t` / `#f`. Writing takes the same values back:
lists other than `'()` are refused, so pass arrays as vectors.

---

**Source:** [`stdlib/std/json.eta`](../../../stdlib/std/json.eta)

