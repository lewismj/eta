# std.ui

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md) · [std.chart](./chart.md)

Declarative interactive applications. A program describes its interface as a
tree of nodes built from its state; `ui:run` serves the front end from the Eta
process itself, sends the tree to every connected page, runs event handlers
and re-renders when the state changes. For an app with a separate screen for
each visitor, see [Many users](#many-users).

```scheme
(import std.ui)

(define state (ui:state 'count 0))

(defun view (s)
  (ui:window "Counter"
    (ui:column
      (ui:stat "Count" (ui:get s 'count) 'format "int")
      (ui:button "Add one"
        'on-click (lambda (ev) (ui:update! s 'count (lambda (n) (+ n 1))))))))

(ui:run view state)
```

Run it with `etai counter.eta`. The page opens in the browser; `--ui window`
opens a standalone window instead (Windows, using Microsoft Edge WebView2; on
other platforms it falls back to the browser), and `--ui none` only prints the
URL (for tests and remote use). Run from VS Code, the app opens in a panel beside the
editor (setting `eta.ui.openInEditor`); *Eta: Open App* reopens it.

The UI is served on `127.0.0.1` by default, so only this machine can reach it.
To open it from another machine, pass the host name or IP address this
machine is known by, for example one assigned by DHCP:

```
etai counter.eta --ui none --ui-host my-machine
```

`--ui-host` sets `ETA_UI_HOST` and applies only to the std.ui server, not to
the LSP or debug adapter. Wildcard addresses such as `0.0.0.0` are rejected,
because the printed URL must be one a browser can open. Off loopback, the
HTTP and WebSocket traffic is **unencrypted** and anyone who sees the URL's
token can drive the app, so use it only on a trusted network. Each run then
issues a new token, so reload the page from the newly printed URL after a
restart.

## What apps look like

[Maui](https://github.com/lewismj/maui), a tool for testing chess engines, is
written in Eta with std.ui. While an SPRT test runs, one board follows a game
move by move beside its evaluation chart, and the right-hand column keeps the
test's log likelihood ratio, its result and the engines' speeds up to date.
The board is Maui's own element (see [Elements of your own](#elements-of-your-own));
everything else is built in: panels, `ui:kv` lists, `ui:stat` figures, std.chart
lines and a table.

![Maui running an SPRT test: the conditions on the left, one game's board, moves and evaluation chart in the middle, and on the right the run's progress, the log likelihood ratio against its limits, the result and the engines' speeds](../../featured/img/maui-board.png)

"All boards" shows every game being played at once, each a small board with
both engines' clocks; they update as the engines move.

![Maui showing the seven games of an SPRT test at once, each a small board with the time left for each engine](../../featured/img/playing.png)

The [Risk Workbench](../../featured/risk-workbench.md) puts causal graphs, 3D
surfaces, heat maps and tables side by side, each with an ⓘ drawer explaining
the panel and showing the code behind it.

![The Risk Workbench's wrong-way risk tab: a causal graph, a 3D exposure surface, calibration and training charts, and CVA for every counterparty](../../featured/img/workbench-wwr.png)

## Writing elements

Every builder takes properties as `'name value` pairs and children as
further arguments, in any order. Lists of children are spliced in, and `#f`
and `'()` are ignored, so `(if cond node #f)` and `(map ...)` work inline.

- A property whose value is a procedure becomes an **event handler**.
- A property whose name starts with `%` stays in Eta and is never sent.
- `'info` (a markdown string) on a panel, card, chart or table adds an ⓘ
  button to its header that opens the text in a side drawer. The app stays
  usable while it is open; Esc closes it. Markdown covers headings, lists,
  tables, block quotes, code, links and LaTeX maths (`$...$` inline,
  `$$...$$` display), rendered as MathML by Temml, which loads on first use.
  A `$` is maths only when tight: `$x$` is maths, `$5 and $10` is text, and
  `\$` is a literal dollar.
- `'source` (a list from `ui:source`) adds the code behind a node: the ⓘ
  drawer gets **Explain** and **Code** tabs (or just the code when there is
  no `'info`). `(ui:source path name ...)` cuts each named top-level
  `defun` or `define`, with the `;;` comments directly above it, out of an
  Eta file exactly as formatted, so the excerpt always matches the running
  code; it returns `'()` when the file is missing. The Code tab colours
  comments, strings, numbers, quoted symbols, special forms and the defined
  name through `--code-*` theme tokens.
- `'key` gives a child a stable identity, so the front end can animate it.

`(ui:node type . props-and-children)` builds a node of any type; every
builder is a thin wrapper over it. `ui:node?`, `ui:node-type`,
`ui:node-props` and `ui:node-children` take one apart, and
`(ui:prop node name [default])` reads one property (tests use these).

## Layout and content

| Symbol | Description |
| --- | --- |
| `(ui:window title . children)` | Root of an app. `'id` names the app (port, saved session, reconnect); defaults to the title. `'window-width`, `'window-height` size the standalone window. |
| `(ui:row . children)` / `(ui:column . children)` | Flex layout. `'width` (px), `'height` (px), `'flex` (grow factor; `0` sizes to content), `'align` (`"start"`, `"center"`, `"end"` on the cross axis). Panels in a column keep their natural height; the column scrolls. |
| `(ui:panel . children)` / `(ui:card . children)` | Surface with an optional `'title` and `'icon`, an icon drawn before the title: `"chart-line"`, `"cloud"`, `"cpu"`, `"database"`, `"file-text"`, `"flask-conical"`, `"folder-open"`, `"key"`, `"layers"`, `"log-in"`, `"network"`, `"play"`, `"server"`, `"settings"`, `"shield-check"`, `"user"` or `"workflow"` ([Lucide](https://lucide.dev)'s names; any other draws nothing). A card with `'on-click` is itself the control. |
| `(ui:heading text)` / `(ui:text text)` | Text; `(ui:text s 'muted #t)` for secondary notes, `'tone "critical"` for an error (announced as an alert). |
| `(ui:progress label)` | Progress of a computation: `'value` 0..1 (omit for unknown length), `'detail` text, `'tone "critical"` on failure. |
| `(ui:float . children)` | A box floating over the page, pinned to a corner of the window: `'title`, `'corner` (`"bottom-right"` default, `"bottom-left"`, `"top-right"`, `"top-left"`), `'width`. Leave it out of the tree to close it. |
| `(ui:markdown text)` | Markdown in the page, as in panel help (tables, code, `$...$` and `$$...$$` maths); `'tone` `"critical"`, `"good"` or `"warning"` adds a coloured rule. |
| `(ui:stat label value)` | Headline figure. `'format`: `"num"`, `"pct"`, `"bp"`, `"int"`, `"usd"`. |
| `(ui:kv rows)` | Key/value list from `(label . value)` pairs. |
| `(ui:button label)` | `'on-click`, `'variant "primary"`, `'disabled #t` (shown dimmed; clicks are ignored). |
| `(ui:divider)` / `(ui:spacer)` | Separators. |
| `(ui:grid . tiles)` / `(ui:tile . children)` | Tiles the user moves and resizes; see [Pages people arrange](#pages-people-arrange). |

## Pages people arrange

`ui:grid` lays out tiles that the user can move and resize: a tile goes
where it is dropped, under, beside or above another. The others make room as
one moves, and the app keeps the layout it is given.

```scheme
(defun honesty-view (s)
  (ui:grid 'layout (ui:get s 'honesty-layout)
           'on-layout (lambda (l) (ui:set! s 'honesty-layout l))
    (ui:tile 'key "ic"    'w 7 'h 5 'min-w 4 (ic-plot s))
    (ui:tile 'key "dsr"   'w 5 'h 4 (dsr-panel s))
    (ui:tile 'key "folds" 'w 7 'h 5 (fold-bars s))
    (ui:tile 'key "seeds" 'w 5 'h 3 (seeds-panel s))))
```

The grid has `'columns` (default 12) and `'row-height` in pixels (default 80).
A tile is `'w` columns wide (default: the whole grid) and `'h` rows high
(default 4). `'min-w` and `'min-h` stop a resize from making it smaller, and
`'label` names it to screen readers (default: its child's title). Each tile
needs a `'key` of its own. `'x` and `'y`, the column and row of its top-left
cell counted from 0, place it when no saved layout does; without them it takes
the first free place, in the order the tiles are given. Tiles never overlap,
and each sits as high as it can: there are no gaps above a tile. The tile sets
its content's size: a `'width` the content asks for gives way.

**Moving and resizing.** A tile is dragged by its panel's title bar, or by
the grip at its top centre. While it moves it is see-through and follows the
pointer, a placeholder shows the cells it will take, and the others move out
of the way. Dropped on the lower half of another tile it goes under that
tile; on the upper half, or anywhere else that is taken, the tiles there move
down. Then every tile rises as far as it can. Its bottom-right corner resizes
it in whole columns and rows, pushing the tiles below down. Escape puts it
back. From the keyboard, Space or Enter on the grip picks the tile up; then
the left and right arrows move it a column, the up arrow puts it in the place
of the nearest tile above (which moves down), the down arrow puts it under the
nearest tile below, Shift and the arrow keys resize it, Space or Enter drops
it and Escape puts it back. Each step is announced to screen readers. In a
window narrower than 720 px the tiles stack in one column, in reading order,
and a move there changes the order.

**The layout** is a list of `(key x y w h)` with keys as strings, in reading
order: by row, then by column.
`'on-layout` is called once for each finished move or resize. While the user
drags, Eta hears nothing. The app stores the layout and passes it back as
`'layout`. Where it is saved, if anywhere, is the app's choice. A saved
layout always gives a whole page:

- tiles it does not name take the first free place, with their own sizes;
- keys that have no tile any more are dropped;
- sizes are kept within the grid and each tile's minimum, and places within
  the grid;
- tiles that overlap are pushed down, and then every tile rises as far as it
  can;
- a layout of `(key w h)` entries, as Eta 0.4.7 saved them, is still read: its
  tiles are placed in its order, each at the first free place.

So a layout saved before a panel was added or removed still works. Setting
the stored layout to `#f` resets the page. `(ui:grid-layout grid)` gives the
layout a grid shows. Without `'on-layout` the grid is fixed: no grips and no
resize handles.

Tiles are keyed, so moving one moves its elements: a chart keeps its zoom
and an input its text.

## Inputs

Input handlers receive the new value directly.

| Symbol | Description |
| --- | --- |
| `(ui:slider label)` | `'min`, `'max`, `'step`, `'value`, `'format`, `'on-change`. Sends live (throttled) updates while dragging; `'live #f` sends only on release. |
| `(ui:dial label)` | A knob to turn beside a box to type into. `'min`, `'max`, `'step`, `'value`, `'whole #t` (whole numbers; the handler gets an exact integer), `'strict #t` (typed values must be multiples of `'step`), `'log #t` (equal turns multiply equally), `'hint`, `'on-change`. Sends when the knob is let go; `'live #t` sends while turning too. The lit ticks shade from the accent to the highlight as the value rises, and values out of range never reach the handler. |
| `(ui:select label options)` | `options`: strings or `(value . label)` pairs. `'value`, `'on-change` (value string). |
| `(ui:toggle label)` | `'value` (`#t`/`#f`), `'on-change` (boolean). |
| `(ui:input label)` | `'value` (string), `'placeholder`, `'multiline`, `'rows`, `'on-change` (string, sent on Enter or leaving the field, only if changed). |
| `(ui:tabs tabs)` | Tab bar over the active tab's content. `tabs`: ids or `(id . label)` pairs; `'value` (active id), `'on-change` (chosen id). Pass only the active tab's content as children, so only the tab on screen is built and sent. |
| `(ui:file-button label)` | Opens the browser's file picker. `'accept` (e.g. `".csv"`), `'on-load` (called with the file name and its text). Files over 1 MB are refused in the browser. |
| `(ui:file-picker state key)` | Choose a file, several files or a folder on the machine running the app, by path (a browser's own file button gives contents, not a path). Open it with `(ui:file-picker-open! state key 'title "Open data" 'endings '(".csv") 'on-choose f)`; `'mode` is `'file` (default), `'files` (opening a file marks it; a button chooses those marked) or `'folder`; `'start`, `'hidden #t`, `'on-cancel`. `(ui:file-picker state key)` is the node while it is open and `#f` otherwise, so a view can be `(or (ui:file-picker s 'picker) (main-view s))`. Drives show as a tree; arrow keys move, Enter opens, Backspace goes up, typing jumps to a name. `ui:file-picker-open?` and `ui:file-picker-close!` too. Only for apps run by the person whose files they are. |
| `(ui:download text filename [mime])` | Not a node: called from a handler, it offers `text` to the user as a file (the browser saves it, usually to Downloads). `mime` defaults to `"text/plain"`. Raises outside `ui:run`. |

## Tables

`(ui:table rows columns . props)` shows a sortable, resizable, virtualised
table. `columns` is a list of specs: a field symbol, or
`(field "Label" [format [align]])`. Rows are hash maps, association lists, or
anything readable with accessor procedures (see `ui:field`). Props: `'key`
(field identifying rows), `'selected` (a key), `'on-select` (called with the
original row), `'title`, `'height`.

## Tables from data

`(ui:data-table source . props)` renders data directly: a **fact table**, a
list of **association-list rows** (what `duckdb:query` from the eta-duckdb package returns) or a list of
**hash maps**. Columns and number formats are inferred (all integers: `"int"`,
all numbers: `"num"`, otherwise text). Props: `'columns` (names to show, in
order), `'labels` and `'formats` (alists from column name), `'key`,
`'selected`, `'on-select` (called with the row as an alist), `'title`,
`'height`.

```scheme
(ui:data-table (duckdb:query conn "select sector, sum(cva) as cva from book group by 1")
  'labels '((cva . "CVA")) 'formats '((cva . "usd")) 'title "CVA by sector")
```

## Elements of your own

Combine existing elements with a function; that needs nothing special. For an
element that needs its own drawing, such as Maui's chess board (pictured
[above](#what-apps-look-like)), a package supplies the JavaScript too. No build step or framework is needed.

```scheme
(module maui.ui
  (import std.ui std.fs)
  (export maui:board)
  (begin
    ;; board/board.js, in a folder beside this module's source
    (ui:register-widget! 'maui/board
      (fs:path-normalize
        (fs:path-join (fs:module-source-path 'maui.ui) ".." "board" "board.js")))
    (defun maui:board (position . args)
      (apply ui:node 'maui/board 'position position args))))
```

The script's default export draws into an empty element:

```js
export default function mount(el, props, emit) {
  const draw = (p) => { el.textContent = p.position; };
  el.onclick = () => emit(props['on-move'], { from: 'e2', to: 'e4' });
  draw(props);
  return {
    update(next) { props = next; draw(next); },
    destroy() { /* stop timers, remove listeners on window */ },
  };
}
```

- The name has the form `package/name`, so packages cannot clash with each
  other or with the built-in elements.
- `props` is a plain object with the node's properties. Numeric vectors of 16
  or more elements arrive as a `Float64Array`. Children are ignored.
- `emit(handler, data)` calls a handler property; Eta reads the data with
  `ui:event-ref`. It does nothing if the app gave no handler.
- `update` is called when a property changes. Without it the element is
  destroyed and mounted again. Both methods are optional.
- `'width`, `'height` and `'flex` size the element as for a panel. Use the
  theme's CSS variables (`var(--text-primary)`, `var(--accent)`, ...) so that
  it follows light and dark.
- The script can load scripts, styles, images and fonts from its own folder:
  `import './pieces.js'`, `new URL('./king.svg', import.meta.url)`. Anyone who
  can reach the app's port can fetch those files, so keep the folder for the
  widget alone.
- A script that fails to load, or throws, shows an error in its own place; the
  rest of the page carries on.
- The script can do anything the page can, including calling the app's
  handlers. Use widgets only from packages you trust.

## Themes

There are two themes, each in dark and light:

- **Sumi** (Japanese for ink), the default: quiet surfaces without outlines, one
  orange for what a page is for, and chart colours after Sanzo Wada's *A
  Dictionary of Color Combinations*.
- **Classic**: the colours of the Eta VS Code themes, with rounded, outlined
  panels and brighter chart colours. It was the only theme before Eta 0.5.0.

Dark is the default. `'theme` on `ui:window` sets an app's own default, as a
theme, a mode or both: `"classic"`, `"light"` or `"classic-light"`.

```scheme
(ui:window "My app" 'theme "classic-light" ...)
```

Viewers choose the theme from the menu in the header and dark or light with the
button beside it. Each browser remembers both, and they win over the app's
default. In VS Code the panel is dark or light as the editor is.

Each theme has its own chart colours. A widget can use `var(--signal)` for the
page's strong colour (Sumi's orange, Classic's accent), and `var(--series-1)` to
`var(--series-8)` for the colours of a chart's series.

## State and events

| Symbol | Description |
| --- | --- |
| `(ui:state key value ...)` | Mutable application state. |
| `(ui:get s key [default])` / `(ui:set! s key v)` / `(ui:update! s key f)` | Read and change state; changes re-render. |
| `(ui:event-ref ev key [default])` | Read a raw event payload field. |
| `(ui:state? x)` / `(ui:state-dirty? s)` / `(ui:state-clean! s)` | Whether `x` is a state; whether it changed since the last render; mark it rendered (the run loop does this). |
| `(ui:field row spec)` | Read a field from a hash map, alist, or via a procedure. |

## Running

| Symbol | Description |
| --- | --- |
| `(ui:run view state)` | Serve the app and block until its last page or window closes. Returns the final state. |
| `(ui:run view state 'on-tick f 'tick-ms n)` | Also call `(f state)` about every `n` ms (default 100) between events: animation and incremental work such as training a model a few epochs at a time. A tick that changes the state re-renders; one that does not costs nothing. A tick that raises an error is reported once and stops the timer. |
| `(ui:serve view make-state 'id "app-id" ...)` | Serve many people, each with a state of their own. See [Many users](#many-users). |
| `(ui:stop)` | Stop the running app: its pages close and `ui:serve` returns. |
| `(ui:end-page [message])` | Under `ui:serve`, close this tab's page and free its place, showing `message`. See [Many users](#many-users). |
| `(ui:url)` | URL of the running app. |
| `(ui:render node)` | The wire form of a tree plus its handler table (for tests). |

**Rerun behaviour.** Each app keeps the same port and token between runs. A
page left open reconnects to the next run and animates to the new data; if a
previous run still holds the port, the new run asks it to quit.

## Many users

With `ui:run` there is one state, and everyone sees the same page. With
`ui:serve` each browser tab has its own state, page and handlers, in an actor of
its own:

```scheme
(ui:serve view (lambda (who) (ui:state 'count 0)) 'id "eta.app.counter" 'port 8080)
```

- `make-state` runs in the new actor, so `(self)` there is the page's own
  address. It is given a hash map with `"id"`, a number, and `"user"`, the
  signed-in person or `#f`.
- A slow or failing handler holds up only its own page. A `view` that fails ends
  that page with a short message; the details are printed by the program.
- `ui:download` and handler errors go only to the browser that caused them.
- `ui:serve` opens no browser, keeps running when nobody is connected, and
  ignores requests to quit. It returns after `ui:stop`.
- `(ui:end-page "message")`, from a handler, `'on-message` or `'on-tick`, closes
  that page with your own message and frees its place, for example to turn
  visitors away when the app is busy. The page's actor then ends; it is not
  reported as an error.

| Option | Description |
| --- | --- |
| `'id "app-id"` | Names the app. Required. |
| `'port n` | The port. Without it, one is chosen and remembered. If `n` is in use, `ui:serve` raises an error. |
| `'max-sessions n` | The most pages at once (default 200). Others see that the app is full, and keep trying. |
| `'on-message f` | Call `(f state message)` for each message sent to the page's actor. |
| `'on-tick f`, `'tick-ms n` | As for `ui:run`. Each page then wakes every `n` ms, so prefer `'on-message` where you can. |
| `'grace-ms n` | How long a page that closed or lost its connection can take to come back to its state (default 10000). |
| `'idle-ms n` | End a page after this long without an event from its browser (default an hour; `#f` for never). |
| `'user-header "Name"` | The request header in which a proxy names the signed-in person. |

**Shared data.** Actors share no memory. Keep what is common to everyone in one
actor, and let each page ask it for what is on its screen, as
[`cookbook/ui/many-users.eta`](../../../cookbook/ui/many-users.eta) does. `view`,
`make-state` and the functions in the options are copied to each actor with
everything they refer to. They cannot refer to database connections or other
native handles, and a change to a module-level vector in one page is not seen by
another.

**Memory.** Each actor keeps every different string it meets until it ends, as
all Eta actors do. `'idle-ms` limits that for pages left open.

**On a network.** Put a proxy with HTTPS in front, such as Caddy, and leave the
app on `127.0.0.1`. The proxy must send the app's own address as the `Host`
header, or pages load but never connect. Caddy needs a line for that:

```
app.example.com {
	reverse_proxy 127.0.0.1:8080 {
		header_up Host {upstream_hostport}
	}
}
```

The URL's token lets a browser in but does not say who it
is. Use `'user-header` only behind a proxy that always sets or removes that
header itself, or anyone could claim to be anyone. If a different person comes
back in the same tab, they get a new state.

---

**Source:** [`stdlib/std/ui.eta`](../../../stdlib/std/ui.eta), which re-exports [`stdlib/std/ui/`](../../../stdlib/std/ui) ·
native server: [`stdlib/native/ui`](../../../stdlib/native/ui) ·
front end: [`eta/tools/ui/frontend`](../../../eta/tools/ui/frontend)
