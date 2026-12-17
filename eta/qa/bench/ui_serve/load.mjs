// Open many pages on cookbook/ui/many-users.eta and measure the server.
//
//   node load.mjs --url https://localhost:8443/?t=<token> --pages 200 \
//                 --seconds 20 --pid eta=<pid> --pid caddy=<pid>
//
// Each page is a WebSocket that speaks the std.ui protocol as a browser does,
// without drawing. Prints one line of JSON. Memory and processor use come from
// /proc, so they are measured on Linux only. Needs Node.js 22 or later.

import { randomBytes } from 'node:crypto';
import { readFileSync } from 'node:fs';

const CLOCK_TICKS = 100; // per second: USER_HZ on Linux

function options(argv) {
  const opts = { pages: 1, seconds: 20, clicks: 100, pids: {} };
  for (let i = 0; i < argv.length; i += 2) {
    const [name, value] = [argv[i], argv[i + 1]];
    if (name === '--url') opts.url = new URL(value);
    else if (name === '--pid') opts.pids[value.split('=')[0]] = Number(value.split('=')[1]);
    else if (['--pages', '--seconds', '--clicks'].includes(name)) opts[name.slice(2)] = Number(value);
    else throw new Error(`unknown option ${name}`);
  }
  if (!opts.url) throw new Error('--url is needed');
  return opts;
}

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
const now = () => performance.now();

/** Resident memory in MB and processor time in seconds, or null off Linux. */
function usage(pid) {
  try {
    const rss = /VmRSS:\s+(\d+) kB/.exec(readFileSync(`/proc/${pid}/status`, 'utf8'));
    // The name, in brackets, may hold spaces: count fields after it.
    const stat = readFileSync(`/proc/${pid}/stat`, 'utf8');
    const fields = stat.slice(stat.lastIndexOf(')') + 2).split(' ');
    return { mb: Number(rss[1]) / 1024, cpu: (Number(fields[11]) + Number(fields[12])) / CLOCK_TICKS };
  } catch {
    return null;
  }
}

function find(node, test) {
  if (test(node)) return node;
  for (const child of node.c ?? []) {
    const hit = find(child, test);
    if (hit) return hit;
  }
  return null;
}

class Page {
  frames = 0;
  bytes = 0;
  tree = null;
  closed = null;
  waiting = [];
  pending = Buffer.alloc(0);

  constructor(url) {
    const scheme = url.protocol === 'https:' ? 'wss:' : 'ws:';
    const key = randomBytes(16).toString('hex');
    this.ws = new WebSocket(`${scheme}//${url.host}/ws?t=${url.searchParams.get('t')}&s=${key}`);
    this.ws.binaryType = 'arraybuffer';
    this.ws.onmessage = (ev) => this.feed(Buffer.from(ev.data));
    this.ws.onclose = (ev) => this.fail(`closed (${ev.code})`);
    this.ws.onerror = () => this.fail('connection failed');
  }

  fail(reason) {
    this.closed ??= reason;
    for (const w of this.waiting.splice(0)) w.reject(new Error(this.closed));
  }

  feed(chunk) {
    this.bytes += chunk.length;
    this.pending = this.pending.length ? Buffer.concat([this.pending, chunk]) : chunk;
    while (this.pending.length >= 4) {
      const size = 4 + this.pending.readUInt32LE(0);
      if (this.pending.length < size) break;
      const length = this.pending.readUInt32LE(4);
      const { body } = JSON.parse(this.pending.toString('utf8', 8, 8 + length));
      this.pending = this.pending.subarray(size);
      this.frames += 1;
      if (body.type === 'render') this.tree = body.tree;
      else if (body.type === 'busy' || body.type === 'ended') this.fail(`${body.type}: ${body.message}`);
      this.waiting = this.waiting.filter((w) => !w.check());
    }
  }

  /** Wait until `test` is true of this page. */
  until(test, ms = 30000) {
    if (this.closed) return Promise.reject(new Error(this.closed));
    if (test()) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('timed out')), ms);
      const stop = (then) => (value) => {
        clearTimeout(timer);
        then(value);
      };
      const [done, failed] = [stop(resolve), stop(reject)];
      this.waiting.push({ reject: failed, check: () => test() && (done(), true) });
    });
  }

  clicks() {
    return find(this.tree, (n) => n.t === 'stat' && n.p.label === 'Clicks').p.value;
  }

  /** Click "Add one"; returns the ms until the page shows it. */
  async click() {
    const button = find(this.tree, (n) => n.t === 'button' && n.p.label === 'Add one');
    const want = this.clicks() + 1;
    const json = Buffer.from(JSON.stringify({ type: 'event', h: button.p['on-click'].$h, data: {} }));
    const message = Buffer.alloc(4 + json.length);
    message.writeUInt32LE(json.length, 0);
    json.copy(message, 4);
    const start = now();
    this.ws.send(message);
    await this.until(() => this.clicks() === want);
    return now() - start;
  }
}

const round = (x, digits = 1) => Number(x.toFixed(digits));
const quantile = (sorted, q) => round(sorted[Math.min(sorted.length - 1, Math.floor(q * sorted.length))]);

const opts = options(process.argv.slice(2));
const measure = () => Object.fromEntries(Object.entries(opts.pids).map(([name, pid]) => [name, usage(pid)]));

const empty = measure();
const pages = [];
const opening = now();
for (let i = 0; i < opts.pages; i++) {
  pages.push(new Page(opts.url));
  await sleep(10);
}
await Promise.all(pages.map((p) => p.until(() => p.tree !== null)));
const openedMs = now() - opening;
await sleep(3000); // let start-up work finish

// Without clicks: what the pages cost by being open.
const count = () => pages.reduce((sum, p) => ({ frames: sum.frames + p.frames, bytes: sum.bytes + p.bytes }), { frames: 0, bytes: 0 });
const [before, sentBefore, start] = [measure(), count(), now()];
await sleep(opts.seconds * 1000);
const [after, sentAfter, seconds] = [measure(), count(), (now() - start) / 1000];

// Then clicks, one at a time on pages in turn, while boards keep coming.
const delays = [];
for (let i = 0; i < opts.clicks; i++) {
  delays.push(await pages[(i * 7) % pages.length].click());
  await sleep(20);
}
delays.sort((a, b) => a - b);

const processes = {};
for (const name of Object.keys(opts.pids)) {
  if (!empty[name] || !before[name] || !after[name]) continue;
  processes[name] = {
    mb_before_pages: round(empty[name].mb),
    mb: round(after[name].mb),
    mb_per_page: round((after[name].mb - empty[name].mb) / opts.pages, 2),
    cores: round((after[name].cpu - before[name].cpu) / seconds, 3),
  };
}
console.log(JSON.stringify({
  pages: opts.pages,
  opened_ms: round(openedMs, 0),
  pages_lost: pages.filter((p) => p.closed).length,
  updates_per_page_per_s: round((sentAfter.frames - sentBefore.frames) / opts.pages / seconds, 2),
  kb_per_page_per_s: round((sentAfter.bytes - sentBefore.bytes) / 1024 / opts.pages / seconds),
  click_ms: { median: quantile(delays, 0.5), p95: quantile(delays, 0.95), max: round(delays.at(-1)) },
  processes,
}));
process.exit(0);
