import "./home.mjs";
import assert from "node:assert/strict";
import { readdir, stat } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { Sandbox } from "@tachyonvm/sdk";

test("preparation produces independent guests, each with a private writable filesystem", async t => {
  const options = { bootMode: "template" };
  await assert.rejects(Sandbox.start(options), /prepare/);
  await Sandbox.prepare();
  await Sandbox.prepare();
  const templates = join(process.env.TACHYONVM_HOME, "templates");
  const entries = await readdir(templates);
  assert.equal(entries.length, 1);
  const file = join(templates, entries[0], "memory");
  const before = await stat(file);
  assert.equal(before.mode & 0o077, 0);
  const first = await Sandbox.start(options);
  t.after(() => first.delete());
  assert.equal(first.bootSource, "template");
  // The readiness marker belongs to the builder. The first user sees only
  // their command output and no builder policy in their environment.
  const firstReply = await first.run('printf "ready"');
  assert.equal(firstReply.exitCode, 0, firstReply.stderr);
  assert.equal(firstReply.stdout, "ready");
  await first.files.write("/tmp/marker", "first");
  const second = await Sandbox.start();
  t.after(() => second.delete());
  assert.equal(second.bootSource, "template");
  assert.notEqual(first.sandboxId, second.sandboxId);
  assert.notEqual(first.pid, second.pid);
  await assert.rejects(second.files.read("/tmp/marker"), { code: "ENOENT" });
  await second.files.write("/tmp/marker", "second");
  assert.equal(await first.files.read("/tmp/marker"), "first");
  const [one, two] = await Promise.all([first, second].map(vm =>
    vm.run("test ! -e /proc/self/fd/3 && test \"$(id -u)\" = 65534 && head -c 32 /dev/urandom | base64")));
  assert.equal(one.exitCode, 0, one.stderr);
  assert.equal(two.exitCode, 0, two.stderr);
  assert.equal(Buffer.from(one.stdout, "base64").length, 32);
  assert.equal(Buffer.from(two.stdout, "base64").length, 32);
  assert.notEqual(one.stdout, two.stdout);
  await second.pause();
  await second.resume();
  assert.equal(second.bootSource, "snapshot");
  assert.equal(await second.files.read("/tmp/marker"), "second");
  assert.equal((await stat(file)).mtimeMs, before.mtimeMs);
});

test("the first automatic start saves a clean template for its exact VM size", async t => {
  const size = { vcpus: 2, memoryMiB: 512 };
  await assert.rejects(Sandbox.start({ ...size, bootMode: "template" }), /prepare/);
  const vm = await Sandbox.start(size);
  t.after(() => vm.delete());
  assert.equal(vm.bootSource, "cold");
  await vm.files.write("/tmp/after-boot", "private");
  await vm.delete();
  // The builder survives deletion of the foreground VM. Explicit
  // preparation joins any outstanding background save for this size.
  await Sandbox.prepare(size);
  const next = await Sandbox.start(size);
  t.after(() => next.delete());
  assert.equal(next.bootSource, "template");
  await assert.rejects(next.files.read("/tmp/after-boot"), { code: "ENOENT" });
  assert.equal((await next.run("grep -c '^processor' /proc/cpuinfo")).stdout.trim(), "2");
});

test("an in-memory pause holds its process and can be converted to a disk checkpoint", async t => {
  const vm = await Sandbox.start({ bootMode: "cold" });
  t.after(() => vm.delete());
  assert.equal(vm.bootSource, "cold");
  assert.equal((await vm.run("printf ready")).stdout, "ready");
  const pid = vm.pid;
  await vm.files.write("/tmp/state", "before");
  await vm.pause({ mode: "memory" });
  assert.equal(vm.pid, pid);
  assert.equal(vm.state, "paused");
  await assert.rejects(vm.run("true"), /paused/);
  await assert.rejects(Sandbox.resume(vm.id), /in use/);
  await vm.resume();
  assert.equal(vm.pid, pid);
  assert.equal(await vm.files.read("/tmp/state"), "before");
  await vm.pause({ mode: "memory" });
  await vm.stop();
  assert.equal(vm.pid, undefined);
  const next = await Sandbox.resume(vm.id);
  t.after(() => next.delete());
  assert.equal(await next.files.read("/tmp/state"), "before");
});
