// Runs inside the Linux guest. The microVM is the isolation boundary.
// Never execute a request in the host client.
'use strict';
if (process.platform !== 'linux' || process.arch !== 'arm64' || process.pid !== 1 ||
    process.getuid() !== 65534 || process.argv[1] !== '/app.js') {
  throw new Error('Expected the TachyonVM ARM64 guest init');
}

const fs = require('node:fs');
const limit = 4096;
function send(value) {
  let bytes = Buffer.from('!' + JSON.stringify(value) + '\n');
  if (bytes.length > limit)
    bytes = Buffer.from('!' + JSON.stringify({id: value.id, error: 'Response too large'}) + '\n');
  for (let off = 0; off < bytes.length;)
    off += fs.writeSync(1, bytes, off, bytes.length - off);
}

function receive() {
  const bytes = Buffer.alloc(limit);
  let count = 0;
  while (count < limit) {
    const n = fs.readSync(0, bytes, count, limit - count);
    if (n === 0) throw new Error('Serial input ended');
    count += n;
    // Only one request may be outstanding at a time.
    if (bytes[count - 1] === 10) return JSON.parse(bytes.toString('utf8', 0, count));
  }
  throw new Error('Request too large');
}

function blocked(host) {
  return new Promise(resolve => {
    const socket = require('node:net').createConnection({host, port: 443});
    function finish(result) { socket.destroy(); resolve(result); }
    socket.once('connect', () => finish('CONNECTED'));
    socket.once('error', error => finish(error.code));
    socket.setTimeout(500, () => finish('TIMEOUT'));
  });
}

async function inspect(paths) {
  const read = file => fs.readFileSync(file, 'utf8');
  const status = read('/proc/self/status');
  const field = name => status.match(new RegExp('^' + name + ':\\s+(\\S+)', 'm'))[1];
  const missing = paths.map(p => {
    try { fs.statSync(p); return 'VISIBLE'; }
    catch (error) { return error.code; }
  });
  const devices = read('/proc/net/dev').split('\n').slice(2).filter(Boolean);
  return {
    uid: process.getuid(), gid: process.getgid(), caps: field('CapEff'),
    noNewPrivs: field('NoNewPrivs'), seccomp: field('Seccomp'),
    interfaces: devices.map(line => line.split(':')[0].trim()),
    routes: read('/proc/net/route').trim().split('\n').length - 1,
    mounts: read('/proc/self/mounts').trim().split('\n').map(s => s.split(' ')[2]),
    missing, hostEnv: 'TACHYON_HOST_CANARY' in process.env,
    external: await blocked('192.0.2.1'), loopback: await blocked('127.0.0.1')
  };
}

// Deliberately normal Node semantics inside this disposable VM. Console
// messages become response data and never become host terminal commands.
async function evaluate(source, logs) {
  const write = (...args) => { logs.push(require('node:util').format(...args)); };
  const console = {log: write, info: write, warn: write, error: write};
  return await eval(source);
}

async function main() {
  send({ready: process.version, platform: process.platform, arch: process.arch});
  for (;;) {
    const {id, source, paths} = receive();
    try {
      if (paths) send({id, checks: await inspect(paths)});
      else {
        const logs = [];
        const value = await evaluate(source, logs);
        send({id, logs, value: value === undefined ? null : value});
      }
    } catch (error) {
      send({id, error: String(error).slice(0, 512)});
    }
  }
}
main().catch(error => { send({fatal: String(error)}); process.exit(1); });
