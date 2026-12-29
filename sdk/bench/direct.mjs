// Direct SDK complement to compare.py. Run with Node.js 22+.
import { randomBytes } from 'node:crypto';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { performance } from 'node:perf_hooks';
import { pathToFileURL } from 'node:url';
import { parseArgs } from 'node:util';

const { values } = parseArgs({ options: {
  sdk: { type:'string', multiple:true },
  rounds: { type:'string', default:'30' },
  warmups: { type:'string', default:'0' },
  modes: { type:'string', default:'cold,template' },
  suite: { type:'string', default:'full' },
  image: { type:'string' },
  bytes: { type:'string', default:'512' },
} });
const rounds = Number(values.rounds), warmups = Number(values.warmups), bytes = Number(values.bytes);
const modes = values.modes.split(',');
if (![rounds, warmups, bytes].every(Number.isSafeInteger) || rounds < 1 || warmups < 0 || bytes < 1 ||
    bytes > 5_000_000 || !['full','linux','exec','node'].includes(values.suite) || !values.sdk?.length ||
    !['auto', 'cold', 'template', 'cold,template'].includes(values.modes)) {
  throw Error('Usage: node direct.mjs --sdk NAME=CHECKOUT [--sdk NAME=CHECKOUT ...] [--rounds 30] [--warmups 0] [--modes auto|cold|template|cold,template] [--suite full|linux|exec|node] [--image NAME] [--bytes 512]');
}
const linux = values.suite === 'linux';
const lifecycle = linux || values.suite === 'full';
const image = values.image ?? (linux || values.suite === 'exec' ? 'base' : 'node');
const payload = randomBytes(bytes);
const script = linux ? 'echo $((6 * 7))\n' : 'console.log(6 * 7)\n';
const source = linux ? '/tmp/answer.sh' : '/tmp/answer.js';
const destination = linux ? '/tmp/run.sh' : '/tmp/run.js';
const file = '/tmp/bench.bin';
const clients = [];
const names = new Set();
for (const spec of values.sdk) {
  const split = spec.indexOf('='), name = spec.slice(0, split);
  if (split < 1 || split === spec.length - 1 || names.has(name)) throw Error('Expected unique NAME=CHECKOUT');
  names.add(name);
  const rootDir = resolve(spec.slice(split + 1));
  const { Sandbox } = await import(pathToFileURL(join(rootDir, 'sdk/dist/index.js')));
  clients.push({ name, Sandbox, options:{ rootDir, image, vcpus:1, memoryMiB:512 } });
}

function check(result, expected) {
  if (result.exitCode !== 0 || result.signal || result.timedOut || result.truncated || result.stderr ||
      result.stdout !== expected) throw Error('Command failed: ' + JSON.stringify(result).slice(0, 300));
}

async function trial({ Sandbox, options }, bootMode) {
  const times = {};
  async function timed(method, operation) {
    const start = performance.now();
    const answer = await operation();
    times[method] = performance.now() - start;
    return answer;
  }
  const begin = performance.now();
  const vm = await timed('start', () => Sandbox.start({ ...options, bootMode }));
  try {
    if (vm.bootSource !== (bootMode === 'auto' ? 'cold' : bootMode)) throw Error('Unexpected boot source');
    if (values.suite === 'node') {
      // No preceding shell command or guest probe warms up the runtime.
      const result = await timed('node', () => vm.run("node -p '6*7'"));
      times.startToNode = performance.now() - begin;
      check(result, '42\n');
      return times;
    }
    const first = await timed('first', () => vm.run('echo hi'));
    times.startToFirst = performance.now() - begin;
    check(first, 'hi\n');
    check(await timed('repeat', () => vm.run('echo hi')), 'hi\n');
    check(await timed('shell', () => vm.run('x=6; y=7; printf \'%s\\n\' "$((x * y))"')), '42\n');
    check(await timed('external', () => vm.run('uname -s')), 'Linux\n');
    if (lifecycle) {
      if (linux) check(await timed('bash', () => vm.run("bash -c 'echo $((6*7))'")), '42\n');
      else check(await timed('node', () => vm.run("node -e 'console.log(6*7)'")), '42\n');
      await timed('write', () => vm.files.write(file, payload));
      const data = await timed('read', () => vm.files.read(file, {format:'bytes'}));
      if (!payload.equals(data)) throw Error('File mismatch');
      await vm.files.write(source, script);
      await timed('copy', () => vm.files.copy(source, destination));
      await timed('pause', () => vm.pause());
      const beginResume = performance.now();
      const restored = await timed('resume', () => Sandbox.resume(vm.sandboxId, {rootDir:options.rootDir}));
      const afterResume = await timed('afterResume', () => restored.run('echo hi'));
      times.resumeToFirst = performance.now() - beginResume;
      check(afterResume, 'hi\n');
      if (restored.bootSource !== 'snapshot') throw Error('Expected a durable snapshot');
      if (linux) check(await timed('bashAfterResume', () => restored.run('bash /tmp/run.sh')), '42\n');
      else check(await timed('nodeAfterResume', () => restored.run('node /tmp/run.js')), '42\n');
      if (!payload.equals(await restored.files.read(file, {format:'bytes'}))) throw Error('Restored file mismatch');
      await timed('memoryPause', () => restored.pause({mode:'memory'}));
      await timed('memoryResume', () => restored.resume());
      check(await timed('afterMemoryResume', () => restored.run('echo hi')), 'hi\n');
    }
  } finally {
    await timed('delete', () => Sandbox.delete(vm.sandboxId));
  }
  return times;
}

function summarize(samples) {
  return Object.fromEntries(Object.keys(samples[0]).map(key => {
    const sorted = samples.map(s => s[key]).sort((a,b) => a-b), n = sorted.length;
    const median = (sorted[Math.floor((n-1)/2)] + sorted[Math.floor(n/2)]) / 2;
    const p95Rank = sorted[Math.ceil(n * 0.95) - 1];
    // Match statistics.quantiles(..., n=20, method="exclusive")[18] in Bloodbox.
    const rank = (n + 1) * 19 / 20, lo = Math.max(1, Math.min(n - 1, Math.floor(rank)));
    const p95 = n === 1 ? sorted[0] : sorted[lo-1] + (rank - lo) * (sorted[lo] - sorted[lo-1]);
    return [key, { median, p95, p95Rank }];
  }));
}

const order = modes.flatMap(mode => clients.map(client => ({ client, mode, label: client.name + '.' + mode })));
const results = Object.fromEntries(order.map(({label}) => [label, {warmups:[], samples:[]}]));
const prepareMs = Object.create(null);
const home = await mkdtemp(join(tmpdir(), 'tachyon-sdk-direct-'));
try {
  for (const [index, client] of clients.entries()) {
    client.home = join(home, String(index));
    process.env.TACHYONVM_HOME = client.home;
    if (modes.includes('template')) {
      const start = performance.now();
      await client.Sandbox.prepare(client.options);
      prepareMs[client.name] = performance.now() - start;
    }
  }
  for (let i = -warmups; i < rounds; ++i) {
    const k = i % order.length;
    for (const { client, mode, label } of [...order.slice(k), ...order.slice(0, k)]) {
      // Each automatic start sees an empty, isolated template store.
      const fresh = mode === 'auto' ? await mkdtemp(join(home, 'empty-')) : undefined;
      process.env.TACHYONVM_HOME = fresh ?? client.home;
      console.error('round', (i + 1) + '/' + rounds, label);
      try {
        const times = await trial(client, mode);
        results[label][i < 0 ? 'warmups' : 'samples'].push(times);
      } finally {
        if (fresh) {
          // Join background preparation outside all user-facing timings.
          // Older builds have already saved the template during start().
          try { await client.Sandbox.prepare(client.options); }
          finally { await rm(fresh, {recursive:true, force:true}); }
        }
      }
    }
  }
  for (const row of Object.values(results)) row.summary = summarize(row.samples);
} finally {
  await rm(home, {recursive:true, force:true});
}
console.log(JSON.stringify({
  unit:'ms', transport:'performance.now() immediately before SDK call through promise resolution',
  suite:values.suite, sdkImage:image, fileBytes:lifecycle ? bytes : null, rounds, warmups, prepareMs, results,
  p95:'statistics.quantiles(n=20, method=exclusive)[18], as in Bloodbox', p95Rank:'nearest rank',
  cpus:1, memoryMiB:512, internet:false,
}, null, 2));
