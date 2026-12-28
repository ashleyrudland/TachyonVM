import "./home.mjs";
import assert from "node:assert/strict";
import { mkdtemp, rm, truncate, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { Sandbox } from "@tachyonvm/sdk";
import { Files, guestPath } from "../dist/files.js";

async function tempDir(t) {
  const dir = await mkdtemp(join(tmpdir(), "tachyon-unit-"));
  t.after(() => rm(dir, { recursive: true, force: true }));
  return dir;
}

test("rejects invalid resources before launching anything", async () => {
  for (const vcpus of [0, -1, 9, 1.2, NaN, "1"]) {
    await assert.rejects(Sandbox.start({ vcpus }), /vcpus/);
  }
  for (const memoryMiB of [63, 513, Infinity, 128.5]) {
    await assert.rejects(Sandbox.start({ memoryMiB }), /memoryMiB/);
  }
  assert.throws(() => new Sandbox({ bootTimeoutMs: 0 }), /bootTimeoutMs/);
});

test("new, stopped and failed sandboxes reject invalid operations", async t => {
  const dir = await tempDir(t);
  const vm = new Sandbox({ rootDir: dir });
  assert.equal(vm.state, "new");
  await assert.rejects(vm.run("true"), /new/);
  await assert.rejects(vm.files.read("/tmp/data"), /new/);
  await assert.rejects(vm.pause(), /new/);
  await assert.rejects(vm.resume(), /new/);
  await assert.rejects(vm.start(), /make sdk/);
  assert.equal(vm.state, "stopped");
  await Promise.all([vm.stop(), vm.kill(), vm[Symbol.asyncDispose]()]);
  await assert.rejects(vm.start(), /stopped/);
  const other = new Sandbox();
  await other.stop();
  assert.equal(other.state, "stopped");
});

test("rejects an oversized initramfs and incompatible snapshot metadata", async t => {
  const dir = await tempDir(t);
  const archive = join(dir, "fake.cpio");
  await writeFile(archive, "");
  await truncate(archive, 33 * 1024 ** 2);
  await assert.rejects(Sandbox.create({ initrdPath: archive, memoryMiB: 64 }), /half/);
  await writeFile(join(dir, "sdk.json"), '{"version":2}');
  await assert.rejects(Sandbox.restore(dir), /Incompatible/);
});

test("accepts absolute guest paths only and rejects malformed read replies", async () => {
  for (const name of ["", 7, "../x", "/a/../b", "/a\0b", "/" + "a".repeat(1024)]) {
    assert.throws(() => guestPath(name), /guest path/);
  }
  assert.equal(guestPath("/tmp/文 件"), "/tmp/文 件");
  for (const invalid of [{ data: 0 }, { data: "bad", eof: true }, { data: "", eof: false }]) {
    const files = new Files(task => task({ rpc: async () => invalid }));
    await assert.rejects(files.read("/tmp/result"), /Invalid guest file/);
  }
});

test("write frames honor typed-array ranges, offsets, empty payloads and partial writes", async () => {
  const chunks = [];
  const files = new Files(task => task({ rpc: async request => {
    const buf = Buffer.from(request.data, "base64");
    chunks.push([request.offset, buf.length, buf[0]]);
    return { written: buf.length };
  } }));
  await files.write("/tmp/test", new Uint8Array(4100).fill(42, 1).subarray(1, 4098));
  await files.write("/tmp/test", "");
  assert.deepEqual(chunks, [[0, 2048, 42], [2048, 2048, 42], [4096, 1, 42], [0, 0, undefined]]);
  const partial = new Files(task => task({ rpc: async () => ({ written: 0 }) }));
  await assert.rejects(partial.write("/tmp/test", "data"), /Incomplete/);
});

test("validates idle policy and rejects IDs that could address arbitrary host paths", async () => {
  for (const options of [
    { timeoutMs: -1 }, { timeoutMs: 100.25 }, { timeout: 2147483648 }, { timeout: "30" },
    { timeoutMs: 100, timeout: 200 }, { cleanupOnTimeout: "false" }, { cleanupOnTimeout: null },
  ]) await assert.rejects(Sandbox.start(options), /timeout|cleanup/);
  for (const id of ["", ".", "..", "/tmp", "../../home", "not-a-uuid", null]) {
    await assert.rejects(Sandbox.resume(id), /Invalid sandbox ID/);
    await assert.rejects(Sandbox.delete(id), /Invalid sandbox ID/);
  }
});

test("deleting an ID during startup cancels the pending boot", async () => {
  const vm = new Sandbox();
  const boot = assert.rejects(vm.start(), /stopped during startup/);
  await Sandbox.delete(vm.sandboxId);
  await boot;
  assert.equal(vm.state, "deleted");
  assert.equal(vm.pid, undefined);
  await assert.rejects(Sandbox.resume(vm.sandboxId), /not found/);
});

test("a changed local build invalidates the template key and malformed modes fail early", async t => {
  const { BootTemplate } = await import("../dist/template.js");
  const dir = await tempDir(t);
  const config = { api: join(dir, "tachyonvm-api"), kernel: join(dir, "Image"),
    initrd: join(dir, "guest.cpio"), vcpus: 1, memoryMiB: 512, bootTimeoutMs: 1000 };
  for (const file of [config.api, config.api + "-worker", config.kernel, config.initrd, join(dir, "rv-store-api")])
    await writeFile(file, "mock");
  const original = new BootTemplate(config);
  assert.equal(original.ready(), false);
  assert.notEqual(new BootTemplate({ ...config, vcpus: 2 }).path, original.path);
  assert.notEqual(new BootTemplate({ ...config, memoryMiB: 384 }).path, original.path);
  await writeFile(config.kernel, "different kernel");
  assert.notEqual(new BootTemplate(config).path, original.path);
  await assert.rejects(Sandbox.start({ bootMode: "invalid" }), /bootMode/);
});

test("failed parallel checkpoint writes wait for their sibling before returning", async () => {
  const { saveTogether } = await import("../dist/store.js");
  let finished = false;
  await assert.rejects(saveTogether(Promise.reject(new Error("save failed")), new Promise(resolve => {
    setTimeout(() => { finished = true; resolve(); }, 15);
  })), /save failed/);
  assert.equal(finished, true);
});
