# std.digest

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Message digests, computed natively. The values are the ones `sha256sum`
(or `certutil -hashfile <file> SHA256` on Windows) prints, so a digest a
program records can be checked by hand.

```scheme
(import std.digest)

(digest:sha256 "abc")
;; => "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
```

| Symbol | Description |
| --- | --- |
| `(digest:sha256 text)` | SHA-256 of the UTF-8 bytes of a string, as 64 lowercase hex digits. |
| `(digest:sha256-file path)` | SHA-256 of a file's bytes, or `#f` when it cannot be read. |

---

**Source:** [`stdlib/std/digest.eta`](../../../stdlib/std/digest.eta)
