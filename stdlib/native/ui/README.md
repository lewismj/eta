# eta-ui (bundled stdlib sidecar)

Native support for `std.ui`: a localhost HTTP + WebSocket server, built on
the NNG already linked into the runtime, that serves the front-end bundle and
carries the Eta UI protocol.

| Primitive | Purpose |
|-----------|---------|
| `(%ui-start app-id)` | Start the server (once per process); returns the page URL |
| `(%ui-send value retain?)` | Serialise `value` and send it to every page |
| `(%ui-recv timeout-ms)` | Next message from a page (JSON string) or `#f` |
| `(%ui-open url)` | Open the URL in the system browser |
| `(%ui-stop)` | Close all pages and stop listening |
| `(%ui-client-count)` | Number of connected pages |
| `(%ui-window url title w h)` | Open a native window; `#f` if there is no support |
| `(%ui-add-widget name path)` | Serve a package's own element |

For `ui:serve`, where each browser tab has a session, numbered from 1:

| Primitive | Purpose |
|-----------|---------|
| `(%ui-serve-start app-id port max-sessions user-header)` | Start the server with sessions; returns the page URL |
| `(%ui-serve-next timeout-ms)` | A session with something new, `#f`, or 0 once stopped |
| `(%ui-session-recv id)` | Its oldest event (JSON string) or `#f`; never waits |
| `(%ui-session-send id value page?)` | Send to its browser; a page is kept for a reconnect |
| `(%ui-session-away-ms id)` | 0 with a browser, else ms without one; `#f` if ended |
| `(%ui-session-user id)` | The person named by the user header, or `#f` |
| `(%ui-session-end id reason min-away-ms)` | End it, showing `reason`; whether it ended |

User code should use `std.ui` and `std.chart`, not these primitives.

## Behaviour

- **Localhost only**, with a random session token in the URL; WebSocket
  connections without the token are closed.
- **Stable port per app id.** The port and token are remembered in the UI
  config directory (`%APPDATA%\eta\ui` or `~/.config/eta/ui`). A page left
  open from a previous run reconnects to the next run and animates to its
  data. If the port is still held by a previous run, the new process asks it
  to quit and takes the port over.
- **Sessions.** Each tab sends a random key, which finds its session again after
  a reload. For each session at most 512 events wait (the oldest go first), and
  a page not yet sent is replaced by a newer one.
- **Discovery:** `<config>/eta/ui/<app-id>.url` holds the current URL; the
  VS Code command *Eta: Open App* reads it.
- **Binary buffers:** vectors of 16 or more numbers are sent as Float64
  buffers instead of JSON.

## Front end

`web/` is built from `eta/tools/ui/frontend` by the CMake target
`eta_ui_frontend`. Set `ETA_UI_DEV_DIR` to serve a different build.
