# Many pages on one `ui:serve` process

Measures memory, processor use and click delay with 1, 20 and 200 pages open on
[`cookbook/ui/many-users.eta`](../../../../cookbook/ui/many-users.eta), behind
Caddy with HTTPS. Not part of the build or the tests.

```bash
eta/qa/bench/ui_serve/run.sh                  # uses build-release
eta/qa/bench/ui_serve/run.sh /opt/eta/bin/etai
```

It needs Linux, Node.js 22, curl and [Caddy](https://caddyserver.com/download) on
`PATH`, and takes about four minutes. Each line of the result has:

| Field | Meaning |
| --- | --- |
| `board_ms` | Time between board updates; 0 is an app where nothing changes |
| `pages_lost` | Pages whose connection closed. Should be 0 |
| `click_ms` | From sending a click to receiving the page that shows it |
| `processes.eta.mb_per_page` | Memory each open page adds. Only meaningful with many pages |
| `processes.eta.cores` | Processor cores in use while pages are open and nobody clicks |

The pages are WebSocket clients that speak the protocol but draw nothing, and
they run on the same machine, as does Caddy. So click delays include competition
for the processor, but not a real network. The app is small: a larger one costs
more for each page, as its code and state are copied to each actor.
