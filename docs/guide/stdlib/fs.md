# std.fs

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md) · [Detailed reference](../reference/fs.md)

Filesystem and path primitives. Re-exports of the runtime `%fs-*` built-ins.

```scheme
(import std.fs)
```

| Symbol | Description |
| --- | --- |
| `(fs:file-exists? path)` | True when `path` exists. |
| `(fs:directory? path)` | True when `path` is a directory. |
| `(fs:delete-file path)` | Delete a file. |
| `(fs:make-directory path)` | Create a directory. |
| `(fs:list-directory path)` | List directory entries (file names). |
| `(fs:path-join a b ...)` | Join path components using the platform separator. |
| `(fs:path-split path)` | Split into `(directory . basename)`. |
| `(fs:path-normalize path)` | Canonicalise separators and `.`/`..` segments. |
| `(fs:temp-file)` | Create a unique temporary file and return its path (no prefix argument). |
| `(fs:temp-directory)` | Create a unique temporary directory and return its path (no prefix argument). |
| `(fs:file-modification-time path)` | Modification time as Unix epoch seconds. |
| `(fs:file-size path)` | Size in bytes. |
| `(fs:drives)` | The machine's drives, as hash maps of `'path`, `'kind` (`'fixed`, `'removable`, `'cdrom`, `'network` or `'other`) and `'label` (a volume name, or what a network drive is connected to; `""` if none). Windows: the drive letters. Linux: `/`, mounts under `/media`, `/run/media` and `/mnt`, and network file systems. Never touches a network drive, so a disconnected one cannot hang. A drive listed may still not be readable (no disc or card in it, a network drive not connected): `fs:directory?` raises for one. |
| `(fs:module-source-path module)` | The `.eta` source of a module (`'std.causal` or `"std.causal"`) on the module path, or `#f` (not found, or installed as bytecode only). |

---

**Source:** [`stdlib/std/fs.eta`](../../../stdlib/std/fs.eta)

