import "./home.mjs";
import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { promisify } from "node:util";
import { Sandbox } from "@tachyonvm/sdk";

async function start(t, options) {
  const vm = await Sandbox.start(options);
  t.after(() => Sandbox.delete(vm.sandboxId));
  return vm;
}

async function inAnotherProcess(id, source) {
  const entry = new URL("../dist/index.js", import.meta.url);
  const script = `
    import assert from "node:assert/strict";
    import { Sandbox } from ${JSON.stringify(entry.href)};
    const id = process.argv[1];
    ${source}
  `;
  await promisify(execFile)(process.execPath, ["--input-type=module", "-e", script, id],
    { timeout: 45_000 });
}

async function waitForShutdown(vm, expected) {
  const deadline = performance.now() + 15_000;
  while (vm.state !== expected && performance.now() < deadline) await delay(25);
  assert.equal(vm.state, expected);
  assert.equal(vm.pid, undefined);
}

test("pause and stop retain the same ID across processes with only one running owner", async t => {
  const vm = await start(t);
  const id = vm.sandboxId;
  assert.match(id, /^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$/i);
  await vm.files.write("/tmp/saved", "parent");
  await vm.pause();
  assert.equal(vm.state, "paused");
  assert.equal(vm.pid, undefined);

  await inAnotherProcess(id, `
    const vm = await Sandbox.resume(id);
    try {
      assert.equal(vm.sandboxId, id);
      assert.equal(await vm.files.read("/tmp/saved"), "parent");
      await vm.files.write("/tmp/saved", "child");
    } finally {
      await vm.stop();
    }
  `);
  const resumed = await Sandbox.resume(id);
  assert.equal(resumed.sandboxId, id);
  assert.equal(await resumed.files.read("/tmp/saved"), "child");
  // An older checkpoint still exists. A second owner must not be allowed to fork it.
  await inAnotherProcess(id, `
    await assert.rejects(Sandbox.resume(id));
    await assert.rejects(Sandbox.delete(id));
  `);
  assert.equal(await resumed.files.read("/tmp/saved"), "child");
  await Sandbox.delete(id);
  assert.equal(resumed.state, "deleted");
  assert.equal(resumed.pid, undefined);
  await assert.rejects(Sandbox.resume(id));
  await Sandbox.delete(id);
});

test("idle shutdown waits for a long command and keeps its output by default", async t => {
  const vm = await start(t, { timeoutMs: 500 });
  const result = await vm.run("sleep 1 && printf finished > /tmp/result");
  assert.equal(result.exitCode, 0, result.stderr);
  assert.equal(await vm.files.read("/tmp/result"), "finished");
  await waitForShutdown(vm, "stopped");
  const resumed = await Sandbox.resume(vm.sandboxId);
  assert.equal(await resumed.files.read("/tmp/result"), "finished");
  await resumed.delete();
  await resumed.delete();
  await assert.rejects(Sandbox.resume(vm.sandboxId));
});

test("cleanupOnTimeout also removes the previous checkpoint of a resumed sandbox", async t => {
  const vm = await start(t);
  await vm.files.write("/tmp/saved", "old checkpoint");
  await vm.pause();
  const resumed = await Sandbox.resume(vm.sandboxId, { timeoutMs: 500, cleanupOnTimeout: true });
  assert.equal(await resumed.files.read("/tmp/saved"), "old checkpoint");
  await waitForShutdown(resumed, "deleted");
  await assert.rejects(Sandbox.resume(vm.sandboxId));
});

test("instance resume keeps the latest idle policy and a deleted ID stays deleted", async t => {
  const vm = new Sandbox({ timeoutMs: 250, cleanupOnTimeout: true });
  await vm.start({ timeout: 0, cleanupOnTimeout: false });
  t.after(() => vm.delete());
  await vm.pause();
  await vm.resume();
  await delay(550);
  assert.equal(vm.state, "running");
  assert.equal((await vm.run("printf awake")).stdout, "awake");
  await vm.stop();
  await Sandbox.delete(vm.id);
  await assert.rejects(vm.resume(), /not found/);
});
