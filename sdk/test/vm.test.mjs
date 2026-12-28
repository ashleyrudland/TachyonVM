import "./home.mjs";
import assert from "node:assert/strict";
import { randomBytes } from "node:crypto";
import { mkdtemp, readFile, rm, stat, symlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { GuestError, Sandbox, start } from "@tachyonvm/sdk";

async function tempDir(t) {
  const path = await mkdtemp(join(tmpdir(), "tachyon-test-"));
  t.after(() => rm(path, { recursive: true, force: true }));
  return path;
}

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
  const socket = await vm.run('node -e \'require("node:net").connect(80,"127.0.0.1").on("error", e => console.log(e.code))\'');
  assert.equal(socket.stdout.trim(), "EPERM", socket.stderr);
  assert.equal((await vm.run("node -p '6 * 7'")).stdout.trim(), "42");
  await assert.rejects(vm.run("echo hi", { env: { "not-valid": "x" } }), /environment/);
  await assert.rejects(vm.run("echo hi", { timeoutMs: 0 }), /timeoutMs/);
  await assert.rejects(vm.run("x".repeat(4096)), /4096/);
  assert.equal((await vm.run("echo still-alive")).stdout, "still-alive\n");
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
  await vm.resume();
  await assert.rejects(vm.snapshot(checkpoint), { code: "EEXIST" });
  assert.equal(vm.state, "running");
  await vm.files.write("/tmp/state", "changed");
  assert.equal(await vm.files.read("/tmp/state"), "changed");
  await vm.stop();
  assert.equal(vm.state, "stopped");
  await assert.rejects(Sandbox.restore(checkpoint, { vcpus: 1 }), /does not match/);
  const clone = await Sandbox.restore(checkpoint);
  t.after(() => clone.delete());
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
