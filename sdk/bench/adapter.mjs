// Benchmark-only, one authenticated local client and at most one sandbox at a time.
import { createServer } from 'node:http';
import { mkdtemp, rm } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { tmpdir } from 'node:os';
import { pathToFileURL } from 'node:url';

const rootDir = resolve(process.argv[2]);
const { Sandbox } = await import(pathToFileURL(join(rootDir, 'sdk/dist/index.js')));
const apiKey = process.env.COMPARISON_KEY;
delete process.env.COMPARISON_KEY;
if (!apiKey) throw Error('Run via compare.py');
const options = { rootDir, image: process.argv[3], vcpus: 1, memoryMiB: 512 };
const home = await mkdtemp(join(tmpdir(), 'tachyon-compare-'));
process.env.TACHYONVM_HOME = home;
let vm;
async function drop() {
  if (!vm) return;
  await Sandbox.delete(vm.sandboxId);
  vm = undefined;
}
async function handle(req, res) {
  if (req.headers.authorization !== 'Bearer ' + apiKey) { res.writeHead(401).end(); return; }
  const url = new URL(req.url, 'http://127.0.0.1');
  const route = req.method + ' ' + url.pathname;
  const chunks = [];
  let size = 0;
  for await (const data of req) {
    if ((size += data.length) > 5_000_000) throw Error('Oversized request');
    chunks.push(data);
  }
  const body = Buffer.concat(chunks);
  const json = data => res.writeHead(200, {'Content-Type':'application/json'}).end(JSON.stringify(data));
  const info = () => ({ id:vm.sandboxId, cpus:1, memory_mb:512, internet:false, state:vm.state, source:vm.bootSource });
  if (route === 'POST /v1/prepare') {
    await Sandbox.prepare(options);
    return json({});
  }
  if (route === 'POST /v1/sandboxes') {
    if (vm) throw Error('Overlapping trials');
    const create = JSON.parse(body);
    const bootMode = create.snapshot === 'template' ? 'template' : 'cold';
    if (bootMode === 'cold' && create.internet !== false) throw Error('Networking must be disabled');
    vm = await Sandbox.start({ ...options, bootMode });
    if (vm.bootSource !== bootMode) throw Error('Wrong boot mode');
    return json(info());
  }
  if (!vm) throw Error('No active VM');
  const path = '/v1/sandboxes/' + vm.sandboxId;
  switch (route) {
    case 'POST ' + path + '/exec': {
      const { command } = JSON.parse(body);
      const { stdout, stderr, exitCode, timedOut, truncated } = await vm.run(command);
      return json({ stdout, stderr, exit_code:exitCode, timed_out:timedOut, truncated });
    }
    case 'PUT ' + path + '/files':
      await vm.files.write(url.searchParams.get('path'), body);
      return res.writeHead(204).end();
    case 'GET ' + path + '/files':
      return res.writeHead(200, {'Content-Type':'application/octet-stream'}).end(
        await vm.files.read(url.searchParams.get('path'), {format:'bytes'}));
    case 'POST ' + path + '/pause':
      await vm.pause();
      return json(info());
    case 'POST ' + path + '/resume':
      vm = await Sandbox.resume(vm.sandboxId, { rootDir });
      if (vm.bootSource !== 'snapshot') throw Error('Missing durable snapshot');
      return json(info());
    case 'DELETE ' + path:
      await drop();
      return res.writeHead(204).end();
    default: throw Error('Unsupported operation');
  }
}
const server = createServer((req, res) => {
  handle(req, res).catch(err => {
    console.error(err);
    res.writeHead(500).end('SDK benchmark operation failed');
  });
});
server.listen(0, '127.0.0.1', () => console.log(server.address().port));
// The Python parent holds stdin open. Clean up even if it exits abnormally.
process.stdin.resume();
let closing = false;
async function end() {
  if (closing) return;
  closing = true;
  await new Promise(resolve => server.close(resolve));
  try { await drop(); } finally { await rm(home, {recursive:true, force:true}); }
  process.stdin.destroy();
}
process.stdin.once('end', end);
process.once('SIGTERM', end);
process.once('SIGINT', end);
