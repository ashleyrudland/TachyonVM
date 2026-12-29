import "./home.mjs";
import assert from "node:assert/strict";
import { randomBytes } from "node:crypto";
import { existsSync } from "node:fs";
import { mkdtemp, readFile, rm, stat, symlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { GuestError, Sandbox, VirtualMachine, start } from "@tachyonvm/sdk";

async function tempDir(t) {
  const path = await mkdtemp(join(tmpdir(), "tachyon-test-"));
  t.after(() => rm(path, { recursive: true, force: true }));
  return path;
}

const arch = process.arch === "arm64" ? "aarch64" : "x86_64";
const images = fileURLToPath(new URL("../../build/sdk/" + arch + "/images/", import.meta.url));
const nodeImage = join(images, "node");
const nodeExample = { skip: !existsSync(nodeImage) && "Build the optional guest with make sdk-node-image" };

test("an agentless Linux guest keeps its serial console across queued pause and resume", async t => {
  const assets = fileURLToPath(new URL(process.platform === "darwin" ? "../../.assets/" :
    "../../.assets/linux/" + arch + "/", import.meta.url));
  const dir = await tempDir(t);
  const rootfsPath = join(dir, "disk.img");
  const contents = randomBytes(4096);
  await writeFile(rootfsPath, contents);
  const vm = await VirtualMachine.start({
    kernelPath: join(assets, "Image"), initrdPath: join(assets, "restored.cpio"), rootfsPath,
    bootArgs: "console=ttyS0 quiet reboot=k panic=1",
  });
  const deadline = setTimeout(() => void vm.stop(), 15_000);
  try {
    let replies = 0;
    for await (const bytes of vm.stdout) {
      if (!bytes.includes(1)) continue;
      if (++replies === 2) break;
      await Promise.all([vm.pause(), vm.resume()]);
      vm.stdin.write("p");
    }
    assert.equal(replies, 2);
  } finally {
    clearTimeout(deadline);
    await vm.stop();
  }
  await vm.closed;
  assert.deepEqual(await readFile(rootfsPath), contents);
});

const splitBase = arch === "x86_64";
async function checkBase(vm, mounted = splitBase) {
  const result = await vm.run(`set -eu
    if command -v node || command -v npm; then exit 1; fi
    [[ ! -e /usr/bin/node && ! -e /usr/local/bin/node && ! -e /dev/pmem0 ]]
    [[ ! -e /runtime && ! -L /runtime && ! -L /dev/pmem0 ]]
    if (exec 8<>/usr/bin/grep) 2>/dev/null; then exit 73; fi
    printf 'two\\none\\ntwo\\n' | /bin/sh -c 'sort -u' | grep -x two
    echo $((6 * 7))
    awk '{ print $2, $4 }' /proc/self/mounts`);
  assert.equal(result.exitCode, 0, result.stderr);
  const [filtered, answer, ...rows] = result.stdout.trim().split("\n");
  assert.equal(filtered, "two");
  assert.equal(answer, "42");
  checkMounts(rows, mounted, false);
}

async function checkNode(vm, mounted) {
  const result = await vm.run(`set -euo pipefail
    [[ -f /usr/bin/node && -x /usr/bin/node && ! -L /usr/bin/node && ! -w /usr/bin/node ]]
    [[ ! -e /runtime && ! -L /runtime && ! -e /dev/pmem0 && ! -L /dev/pmem0 ]]
    if (exec 8<>/usr/bin/node) 2>/dev/null; then exit 73; fi
    node -p 'process.getuid() + " " + process.execPath + " " + (6 * 7)'
    printf 'two\\none\\ntwo\\n' | /bin/sh -c 'sort -u' | grep -x two
    awk '{ print $2, $4 }' /proc/self/mounts`);
  assert.equal(result.exitCode, 0, result.stderr);
  const [identity, filtered, ...rows] = result.stdout.trim().split("\n");
  assert.equal(identity, "65534 /usr/bin/node 42");
  assert.equal(filtered, "two");
  checkMounts(rows, mounted, true);
}

function checkMounts(rows, mounted, node) {
  const mounts = new Map(rows.map(row => row.split(" ")));
  assert(!mounts.has("/runtime") && !mounts.has("/dev"), rows.join("\n"));
  const lib = "/lib/x86_64-linux-gnu";
  const tools = ["/usr/bin", "/usr/bin/bash", lib, lib + "/libc.so.6"];
  const required = [];
  if (mounted && node) required.push("/usr/bin/node");
  else assert(!mounts.has("/usr/bin/node"));
  if (mounted && arch === "x86_64") required.push(...tools);
  else assert(!tools.some(path => mounts.has(path)));
  for (const path of required) {
    const flags = mounts.get(path)?.split(",");
    for (const flag of ["ro", "nosuid", "nodev"])
      assert(flags?.includes(flag), `Missing ${flag} on ${path}\n${rows.join("\n")}`);
  }
}

test("the default guest runs shell commands without a JavaScript runtime", async t => {
  const vm = await start({ bootMode: "cold" });
  t.after(() => vm.delete());
  assert.equal(vm.bootSource, "cold");
  await checkBase(vm);
});

test("the self-contained base needs no runtime device", async t => {
  const vm = await start({ initrdPath: join(images, "base", "guest.cpio") });
  t.after(() => vm.delete());
  await checkBase(vm, false);
});

test("the optional Node guest preserves its read-only runtime on resume by ID", nodeExample, async t => {
  const vm = await start({ image: "node", bootMode: "cold", vcpus: 2 });
  t.after(() => Sandbox.delete(vm.sandboxId));
  await checkNode(vm, true);
  const socket = await vm.run('node -e \'require("node:net").connect(80,"127.0.0.1").on("error", e => console.log(e.code))\'');
  assert.equal(socket.stdout.trim(), "EPERM", socket.stderr);
  const checkpoint = join(await tempDir(t), "node-checkpoint");
  await vm.pause();
  await vm.snapshot(checkpoint);
  const metadata = JSON.parse(await readFile(join(checkpoint, "sdk.json"), "utf8"));
  const digest = (await readFile(join(nodeImage, "runtime.sha256"), "utf8")).trim();
  assert.equal(metadata.runtimeImage, digest);
  const resumed = await Sandbox.resume(vm.sandboxId);
  assert.equal(resumed.bootSource, "snapshot");
  await checkNode(resumed, true);
  await resumed.delete();
  const clone = await Sandbox.restore(checkpoint);
  t.after(() => clone.delete());
  await checkNode(clone, true);
});

test("a self-contained custom guest boots and resumes without a runtime device", nodeExample, async t => {
  const vm = await start({ initrdPath: join(nodeImage, "guest.cpio") });
  t.after(() => vm.delete());
  await checkNode(vm, false);
  await vm.pause();
  await vm.resume();
  assert.equal(vm.bootSource, "snapshot");
  await checkNode(vm, false);
});

test("base and Node templates cannot be substituted for one another", nodeExample, async t => {
  await Sandbox.prepare();
  const options = { image: "node", bootMode: "template" };
  await assert.rejects(Sandbox.start(options), /prepare/);
  await Sandbox.prepare({ image: "node" });
  const node = await Sandbox.start(options);
  t.after(() => node.delete());
  assert.equal(node.bootSource, "template");
  await checkNode(node, true);
  const base = await Sandbox.start({ bootMode: "template" });
  t.after(() => base.delete());
  assert.equal(base.bootSource, "template");
  await checkBase(base);
});

test("Bash runs in an unprivileged Linux guest with no host mounts, environment or network", async t => {
  const dir = await tempDir(t);
  const marker = join(dir, "host-only");
  await writeFile(marker, "private");
  process.env.TACHYON_SDK_TEST_SECRET = "host-only";
  t.after(() => { delete process.env.TACHYON_SDK_TEST_SECRET; });
  const vm = await Sandbox.create();
  t.after(() => vm.delete());
  const result = await vm.commands.run(
    'set -eu; test ! -e "$MARKER"; [[ ! -v TACHYON_SDK_TEST_SECRET ]]; ' +
    'test "$(id -u)" = 65534; grep -Eq "^NoNewPrivs:[[:space:]]+1" /proc/self/status; ' +
    'grep -Eq "^Seccomp:[[:space:]]+2" /proc/self/status; ' +
    'uname -s; pwd; printf "%s" "$MESSAGE" | tr a-z A-Z; echo warning >&2; exit 17',
    { cwd: "/", env: { MARKER: marker, MESSAGE: "hello $world" } },
  );
  assert.deepEqual(result, {
    stdout: "Linux\n/\nHELLO $WORLD", stderr: "warning\n", exitCode: 17,
    signal: null, timedOut: false, truncated: false,
  });
  const socket = await vm.run("exec 7<>/dev/tcp/127.0.0.1/80");
  assert.notEqual(socket.exitCode, 0);
  assert.match(socket.stderr, /Operation not permitted/);
  await assert.rejects(vm.run("echo hi", { env: { "not-valid": "x" } }), /environment/);
  await assert.rejects(vm.run("echo hi", { timeoutMs: 0 }), /timeoutMs/);
  await assert.rejects(vm.run("x".repeat(4096)), /4096/);
  assert.equal((await vm.run("echo still-alive")).stdout, "still-alive\n");
});

test("each command gets fresh Bash state, private descriptors and EOF on stdin", async t => {
  const vm = await start();
  t.after(() => vm.delete());
  // A waiting interpreter must report this command, with a new clock.
  await delay(1200);
  const identity = 'printf "%s\\n%s" "$SECONDS" "$BASH_EXECUTION_STRING"';
  assert.equal((await vm.run(identity)).stdout, "0\n" + identity);
  const probe = [
    "set -eu",
    '[[ ! -L /proc/$$/fd/3 && ! -t 0 ]]',
    "if IFS= read -r line; then exit 71; fi",
    'printf "%s\\n%s\\n" "$$" "$PWD"',
  ].join("\n");
  const first = await vm.run(probe + '\nexport LEAK=wrong; cd /; exec 3>/tmp/first; printf ok >&3', { timeoutMs: 2000 });
  assert.equal(first.exitCode, 0, first.stderr);
  assert.match(first.stdout, /^\d+\n\/tmp\n$/);
  assert.equal(await vm.files.read("/tmp/first"), "ok");

  const dir = "/tmp/space ' and λ";
  const value = "line one\nline two = '$HOME' \\ $(echo unexpanded)";
  await vm.files.mkdir(dir);
  const custom = await vm.run(probe + '\n[[ ! -v LEAK ]]; printf "%s" "$MESSAGE"', {
    cwd: dir, env: { MESSAGE: value }, timeoutMs: 2000,
  });
  assert.equal(custom.exitCode, 0, custom.stderr);
  const pid = custom.stdout.split("\n")[0];
  assert.match(pid, /^\d+$/);
  assert.equal(custom.stdout, pid + "\n" + dir + "\n" + value);
  const next = await vm.run(probe + '\n[[ ! -v LEAK && ! -v MESSAGE ]]', { timeoutMs: 2000 });
  assert.equal(next.exitCode, 0, next.stderr);
  assert.match(next.stdout, /^\d+\n\/tmp\n$/);
  assert.equal(new Set([first.stdout, custom.stdout, next.stdout].map(s => s.split("\n")[0])).size, 3);
});

test("multiline scripts preserve literal text and command output cannot impersonate the guest agent", async t => {
  const vm = await start();
  t.after(() => vm.delete());
  const literal = "λ 🙂 $HOME $(printf wrong) `printf wrong` ' \" | & * \\\\";
  const script = [
    "# A here-document and a function spanning multiple lines",
    "emit() {",
    "  cat <<'TEXT'",
    literal,
    "TEXT",
    "}",
    "emit",
    "printf '!{\"id\":1,\"result\":\"pong\"}\\n'",
    "printf '\\006\\000\\000\\000\\001\\000' >&2",
    "exit 23",
  ].join("\n");
  assert.deepEqual(await vm.run(script), {
    stdout: literal + '\n!{"id":1,"result":"pong"}\n', stderr: "\x06\0\0\0\x01\0",
    exitCode: 23, signal: null, timedOut: false, truncated: false,
  });
  assert.equal((await vm.run("printf ready")).stdout, "ready");
});

test("a full command frame reaches a fresh shell after a long job and memory resume", async t => {
  const vm = await start({ bootMode: "cold" });
  t.after(() => vm.delete());
  const first = await vm.run("printf %s \"$$\"");
  const slow = await vm.run("export PRIOR=1; cd /; sleep 0.04; printf %s \"$$\"");
  assert.equal(slow.exitCode, 0, slow.stderr);
  assert.notEqual(first.stdout, slow.stdout);
  await vm.pause({ mode: "memory" });
  await vm.resume();
  // Four header bytes, four timeout bytes, and two terminating NULs.
  const prefix = '[[ "$PWD" = /tmp && ! -v PRIOR && ! -e /proc/self/fd/3 ]] || exit 1; printf ';
  const body = "z".repeat(4096 - 10 - Buffer.byteLength(prefix));
  const result = await vm.run(prefix + body);
  assert.equal(result.exitCode, 0, result.stderr);
  assert.equal(result.stdout, body);
  assert.equal((await vm.run("printf next")).stdout, "next");
});

test("signals and timeouts leave no running children and the guest remains controllable", async t => {
  const vm = await start();
  t.after(() => vm.delete());
  const signal = await vm.run("kill -USR1 $$");
  assert.deepEqual(signal, {
    stdout: "", stderr: "", exitCode: 138, signal: "SIGUSR1", timedOut: false, truncated: false,
  });
  for (const wait of [false, true]) {
    const command = 'sleep 30 & child=$!; printf "%s" "$child"; ' + (wait ? 'wait "$child"' : "exit 0");
    const job = await vm.run(command, { timeoutMs: wait ? 250 : 2000 });
    assert.equal(job.timedOut, wait);
    assert.equal(job.exitCode, wait ? 124 : 0, job.stderr);
    assert.match(job.stdout, /^\d+$/);
    // Allow PID 1 to reap a killed background process before checking its PID.
    const gone = await vm.run(
      'for i in {1..100}; do kill -0 "$CHILD" 2>/dev/null || exit 0; sleep 0.01; done; exit 1',
      { env: { CHILD: job.stdout } },
    );
    assert.equal(gone.exitCode, 0, "Background process survived its command");
  }
  await vm.files.write("/tmp/after", "still in control");
  await vm.pause();
  await vm.resume();
  assert.equal((await vm.run("cat /tmp/after")).stdout, "still in control");
});

test("command timeout, capture limit, and queue recovery", async t => {
  const vm = await start();
  t.after(() => vm.delete());
  const timeout = await vm.run("sleep 10", { timeoutMs: 100 });
  assert.equal(timeout.timedOut, true);
  assert.equal(timeout.exitCode, 124);
  const output = await vm.run("head -c 70000 /dev/zero | tr '\\0' a");
  assert.equal(output.exitCode, 0, output.stderr);
  assert.equal(output.truncated, true);
  assert.equal(output.stdout.length, 65536);
  const [, , read] = await Promise.all([
    vm.files.write("/tmp/a", "a"), vm.run("printf b >> /tmp/a"), vm.files.read("/tmp/a"),
  ]);
  assert.equal(read, "ab");
});

test("binary writes cross the worker frame and guest chunk boundaries in order", async t => {
  const vm = await Sandbox.start({ bootMode: "cold" });
  t.after(() => vm.delete());
  // The v2 header, path, NUL and offset occupy 23 bytes. Exercise both
  // sides of the 255-byte worker threshold, then overwrite a longer file.
  const path = "/tmp/bench.bin";
  for (const size of [232, 233, 234, 512, 2048, 2049, 4097, 1, 0]) {
    const data = randomBytes(size);
    await vm.files.write(path, data);
    assert.deepEqual(await vm.files.read(path, { format: "bytes" }), data);
  }
  assert.equal((await vm.run("echo done")).stdout, "done\n");
});

test("binary and empty files, guest copies, explicit host transfers and errors", async t => {
  const dir = await tempDir(t);
  const vm = await Sandbox.start();
  t.after(() => vm.delete());
  const data = randomBytes(16 * 1024 + 11);
  const source = join(dir, "local");
  const dest = join(dir, "output");
  await writeFile(source, data);
  await vm.files.mkdir("/tmp/a/b");
  const a = "/tmp/a/b/quoted ' path";
  const b = "/tmp/a/b/file";
  await vm.files.copy({ host: source }, a);
  assert.deepEqual(await vm.files.stat(a), { type: "file", size: data.length });
  await vm.files.copy(a, b);
  assert.deepEqual(await vm.files.read(b, { format: "bytes" }), data);
  await vm.files.copy(b, { host: dest });
  assert.deepEqual(await readFile(dest), data);
  assert.equal((await stat(dest)).mode & 0o077, 0);
  await assert.rejects(vm.files.copy(b, { host: dest }), { code: "EEXIST" });
  await assert.rejects(vm.files.copy({ host: dest }, { host: source }), /guest path/);
  await symlink(source, join(dir, "link"));
  await assert.rejects(vm.files.copy({ host: join(dir, "link") }, b), { code: "ELOOP" });
  await vm.files.write(a, new Uint8Array());
  assert.equal(await vm.files.read(a), "");
  await vm.files.write(a, "café 🥐");
  assert.equal(await vm.files.read(a), "café 🥐");
  assert.deepEqual((await vm.files.list("/tmp/a/b")).map(e => e.name), ["file", "quoted ' path"]);
  await assert.rejects(vm.files.write("/tmp/../etc/passwd", "x"), /guest path/);
  await assert.rejects(vm.files.write("relative", "x"), /guest path/);
  await assert.rejects(vm.files.write(a, new Uint8Array(8 * 1024 ** 2 + 1)), /8 MiB/);
  await assert.rejects(vm.files.copy(a, a), { code: "EINVAL" });
  assert.equal((await vm.run("ln -s /tmp/a/b/file /tmp/link")).exitCode, 0);
  await assert.rejects(vm.files.write("/tmp/link", "x"), { code: "ELOOP" });
  await vm.files.remove(b);
  await assert.rejects(vm.files.read(b), err => err instanceof GuestError && err.code === "ENOENT");
  await vm.files.remove(a);
  await vm.files.remove("/tmp/a/b");
});

test("pause, resume, snapshot and independent restore preserve guest state", async t => {
  const dir = await tempDir(t);
  const checkpoint = join(dir, "checkpoint");
  const vm = new Sandbox({ vcpus: 2 });
  assert.equal(await vm.start(), vm);
  t.after(() => vm.delete());
  assert.equal((await vm.run("grep -c '^processor' /proc/cpuinfo")).stdout.trim(), "2");
  await vm.files.write("/tmp/state", "original");
  await vm.pause();
  assert.equal(vm.state, "paused");
  await assert.rejects(vm.run("true"), /paused/);
  await assert.rejects(vm.files.list("/tmp"), /paused/);
  await vm.snapshot(checkpoint);
  assert.equal(vm.state, "paused");
  assert.equal((await stat(checkpoint)).mode & 0o077, 0);
  const metadata = JSON.parse(await readFile(join(checkpoint, "sdk.json"), "utf8"));
  const digest = splitBase ? (await readFile(join(images, "base", "runtime.sha256"), "utf8")).trim() : undefined;
  assert.equal(metadata.runtimeImage, digest);
  await vm.resume();
  await checkBase(vm);
  await assert.rejects(vm.snapshot(checkpoint), { code: "EEXIST" });
  assert.equal(vm.state, "running");
  await vm.files.write("/tmp/state", "changed");
  assert.equal(await vm.files.read("/tmp/state"), "changed");
  await vm.stop();
  assert.equal(vm.state, "stopped");
  await assert.rejects(Sandbox.restore(checkpoint, { vcpus: 1 }), /does not match/);
  const clone = await Sandbox.restore(checkpoint);
  t.after(() => clone.delete());
  await checkBase(clone);
  assert.equal(await clone.files.read("/tmp/state"), "original");
  assert.equal((await clone.run("echo live")).stdout, "live\n");
});

test("kill interrupts a running job, rejects subsequent work, and reaps the VMM", async t => {
  const vm = await Sandbox.start();
  t.after(() => vm.delete());
  const pid = vm.pid;
  const running = assert.rejects(vm.run("sleep 60", { timeoutMs: 65_000 }));
  const pending = assert.rejects(vm.run("true"), /stopp/);
  await delay(50);
  await Promise.all([vm.stop(), vm.kill(), running, pending]);
  assert.equal(vm.state, "stopped");
  assert.equal(vm.pid, undefined);
  assert.throws(() => process.kill(pid, 0), { code: "ESRCH" });
  await assert.rejects(vm.run("true"), /stopped/);
});
