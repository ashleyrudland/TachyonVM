// The Linux guest owns this command interpreter. Never start it on the host.
'use strict';
if (process.platform !== 'linux' || !['arm64', 'x64'].includes(process.arch) ||
    process.ppid !== 1 || process.getuid() !== 65534 || process.getgid() !== 65534 ||
    process.argv[1] !== '/agent.js' || process.env.TACHYON_SDK_GUEST !== '1') {
  throw new Error('Expected TachyonVM SDK guest init');
}

const fs = require('node:fs');
const {spawn} = require('node:child_process');
const {signals} = require('node:os').constants;
const {O_DIRECTORY, O_NOFOLLOW, O_NONBLOCK, O_RDONLY, O_WRONLY, O_CREAT} = fs.constants;
const MAX_REQUEST = 4096;
const MAX_RESPONSE = 512 * 1024;
const MAX_OUTPUT = 64 * 1024;
const MAX_READ = 16384;

function check(valid, message, code = 'EINVAL') {
  if (!valid) throw Object.assign(new Error(message), {code});
}

function text(value) {
  check(typeof value === 'string' && !value.includes('\0'), 'Expected a string without NULs');
  return value;
}

function path(value) {
  check(text(value).startsWith('/'), 'Expected an absolute guest path');
  return value;
}

function integer(value, min, max) {
  check(Number.isSafeInteger(value) && value >= min && value <= max, 'Integer out of range');
  return value;
}

function receive() {
  // The client waits for each response before sending the next frame.
  const frame = Buffer.allocUnsafe(MAX_REQUEST);
  let used = 0;
  while (used < frame.length) {
    const n = fs.readSync(0, frame, used, frame.length - used);
    check(n > 0, 'Serial input closed', 'EPIPE');
    used += n;
    if (frame[used - 1] === 10) return JSON.parse(frame.toString('utf8', 0, used));
  }
  throw new Error('Request frame too large');
}

function writeAll(fd, data) {
  for (let at = 0; at < data.length;) {
    const n = fs.writeSync(fd, data, at, data.length - at);
    check(n > 0, 'Short write', 'EIO');
    at += n;
  }
}

function send(value) {
  const frame = Buffer.from('!' + JSON.stringify(value) + '\n');
  check(frame.length <= MAX_RESPONSE, 'Response frame too large', 'E2BIG');
  writeAll(1, frame);
}

// Only PID 1's agent inherits this unconnected-to-the-host socket pair.
// Shell children receive their own stdin, stdout and stderr only.
function reseed(encoded) {
  const seed = Buffer.from(text(encoded), 'base64');
  try {
    check(seed.length === 32 && seed.toString('base64') === encoded, 'Invalid guest seed');
    const ack = Buffer.alloc(1);
    check(fs.writeSync(3, seed) === seed.length &&
          fs.readSync(3, ack, 0, 1, null) === 1 && ack[0] === 49, 'Guest reseed failed', 'EIO');
    return 'seeded';
  } finally {
    seed.fill(0);
  }
}

function run({command, cwd = '/tmp', env = {}, timeoutMs}) {
  text(command);
  path(cwd);
  integer(timeoutMs, 1, 2147483647);
  check(env !== null && typeof env === 'object' && !Array.isArray(env), 'Invalid environment');
  const vars = Object.assign(Object.create(null), {
    PATH: '/usr/bin:/bin', HOME: '/tmp', LANG: 'C', TZ: 'UTC'
  });
  for (const [key, value] of Object.entries(env)) {
    check(/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(key), 'Invalid environment key');
    vars[key] = text(value);
  }
  return new Promise((resolve, reject) => {
    // Give Bash its own process group and no serial descriptors. Always
    // drain both pipes, even once the combined capture budget is exhausted.
    const child = spawn('/bin/bash', ['--noprofile', '--norc', '-c', '--', command], {
      cwd, env: vars, detached: true, stdio: ['ignore', 'pipe', 'pipe']
    });
    const stdout = [], stderr = [];
    let remaining = MAX_OUTPUT, timedOut = false, truncated = false, failure;
    // Failed spawns can report an asynchronous error without creating pipes.
    child.once('error', err => { failure = err; reject(err); });
    if (!child.stdout || !child.stderr) return;
    function capture(stream, chunks) {
      stream.on('data', data => {
        const size = Math.min(remaining, data.length);
        if (size) chunks.push(data.subarray(0, size));
        if (size < data.length) truncated = true;
        remaining -= size;
      });
      stream.on('error', err => { failure = err; });
    }
    capture(child.stdout, stdout);
    capture(child.stderr, stderr);
    function stopGroup() {
      if (!child.pid) return;
      try { process.kill(-child.pid, 'SIGKILL'); }
      catch (err) { if (err.code !== 'ESRCH') failure = err; }
    }
    const timer = setTimeout(() => {
      timedOut = true;
      stopGroup();
      // A descendant in another session may still hold a pipe open.
      child.stdout.destroy();
      child.stderr.destroy();
    }, timeoutMs);
    child.once('exit', stopGroup);
    child.once('close', (code, signal) => {
      clearTimeout(timer);
      if (failure) return reject(failure);
      resolve({
        stdout: Buffer.concat(stdout).toString('utf8'), stderr: Buffer.concat(stderr).toString('utf8'),
        exitCode: timedOut ? 124 : (code ?? (128 + signals[signal])), signal, timedOut, truncated
      });
    });
  });
}

function type(entry) {
  if (entry.isFile()) return 'file';
  if (entry.isDirectory()) return 'directory';
  if (entry.isSymbolicLink()) return 'symlink';
  return 'other';
}

// Keep a parent directory open while mutating its contents. Each component
// is opened separately without following symlinks, including the copy target.
function mutate(name, mkdir, action) {
  const parts = path(name).split('/').filter(p => p && p !== '.');
  check(!parts.includes('..'), 'Parent traversal is not allowed');
  const leaf = mkdir ? null : parts.pop();
  check(mkdir || leaf, 'Expected a file or subdirectory');
  const flags = O_DIRECTORY | O_NOFOLLOW | O_RDONLY;
  let dir = fs.openSync('/', flags);
  try {
    for (const part of parts) {
      const child = '/proc/self/fd/' + dir + '/' + part;
      if (mkdir) {
        try { fs.mkdirSync(child, 0o700); }
        catch (err) { if (err.code !== 'EEXIST') throw err; }
      }
      const next = fs.openSync(child, flags);
      fs.closeSync(dir);
      dir = next;
    }
    if (!mkdir) return action('/proc/self/fd/' + dir + '/' + leaf);
    return null;
  } finally { fs.closeSync(dir); }
}

function regular(name, flags, action) {
  const fd = fs.openSync(path(name), flags | O_NOFOLLOW | O_NONBLOCK, 0o600);
  try {
    const info = fs.fstatSync(fd);
    check(info.isFile(), 'Expected a regular file', info.isDirectory() ? 'EISDIR' : 'EINVAL');
    return action(fd, info);
  } finally { fs.closeSync(fd); }
}

function read({path: name, offset, length}) {
  integer(offset, 0, Number.MAX_SAFE_INTEGER - MAX_READ);
  integer(length, 1, MAX_READ);
  return regular(name, O_RDONLY, (fd, info) => {
    const data = Buffer.allocUnsafe(length);
    const n = fs.readSync(fd, data, 0, length, offset);
    return {data: data.toString('base64', 0, n), eof: n < length || (info.size > 0 && offset + n >= info.size)};
  });
}

function write({path: name, offset, data}) {
  integer(offset, 0, Number.MAX_SAFE_INTEGER - MAX_REQUEST);
  const bytes = Buffer.from(text(data), 'base64');
  check(bytes.toString('base64') === data, 'Invalid base64 payload');
  return mutate(name, false, file => regular(file, O_WRONLY | (offset ? 0 : O_CREAT), (fd, info) => {
    if (offset === 0) fs.ftruncateSync(fd, 0);
    else check(info.size === offset, 'File changed between chunks', 'ESTALE');
    for (let at = 0; at < bytes.length;) {
      const n = fs.writeSync(fd, bytes, at, bytes.length - at, offset + at);
      check(n > 0, 'Short file write', 'EIO');
      at += n;
    }
    return {written: bytes.length};
  }));
}

function copy({from, to}) {
  return regular(from, O_RDONLY, (src, a) => mutate(to, false, file =>
    regular(file, O_WRONLY | O_CREAT, (dst, b) => {
      check(a.dev !== b.dev || a.ino !== b.ino, 'Source and destination are the same file');
      fs.ftruncateSync(dst, 0);
      const bytes = Buffer.allocUnsafe(MAX_READ);
      for (;;) {
        const n = fs.readSync(src, bytes, 0, bytes.length, null);
        if (!n) return null;
        writeAll(dst, bytes.subarray(0, n));
      }
    })));
}

function list(name) {
  const dir = fs.opendirSync(path(name));
  const entries = [];
  try {
    for (let entry; (entry = dir.readSync());) {
      check(entries.length < 4096, 'Directory listing too large', 'E2BIG');
      entries.push({name: entry.name, type: type(entry)});
    }
  } finally { dir.closeSync(); }
  return entries.sort((a, b) => a.name < b.name ? -1 : a.name > b.name ? 1 : 0);
}

function dispatch(request) {
  switch (request.op) {
    case 'ping': return 'pong';
    case 'reseed': return reseed(request.seed);
    case 'run': return run(request);
    case 'read': return read(request);
    case 'write': return write(request);
    case 'copy': return copy(request);
    case 'mkdir': return mutate(request.path, true);
    case 'list': return list(request.path);
    case 'remove':
      return mutate(request.path, false, file => {
        if (fs.lstatSync(file).isDirectory()) fs.rmdirSync(file);
        else fs.unlinkSync(file);
        return null;
      });
    case 'stat': {
      const info = fs.lstatSync(path(request.path));
      return {size: info.size, type: type(info)};
    }
    default: throw Object.assign(new Error('Unknown guest operation'), {code: 'ENOSYS'});
  }
}

async function main() {
  send({ready: 'tachyon-sdk/1', arch: process.arch, node: process.version, uid: process.getuid(), reseed: true});
  for (;;) {
    const request = receive();
    const id = integer(request.id, 0, Number.MAX_SAFE_INTEGER);
    try { send({id, result: await dispatch(request)}); }
    catch (err) {
      send({id, error: {code: err.code || 'EIO', message: String(err.message).slice(0, 512)}});
    }
  }
}

// A broken console is fatal. PID 1 reaps this process and any orphaned jobs.
main().catch(() => process.exit(1));
