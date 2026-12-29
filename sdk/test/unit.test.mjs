import "./home.mjs";
import assert from "node:assert/strict";
import { chmod, mkdir, mkdtemp, readdir, rm, symlink, truncate, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, dirname, join } from "node:path";
import { test } from "node:test";
import { Sandbox, VirtualMachine } from "@tachyonvm/sdk";
import { checkpointImage, imageMetadata } from "../dist/images.js";
import { Files, guestPath } from "../dist/files.js";
import { tryLock } from "../dist/store.js";
import { BootTemplate } from "../dist/template.js";
import { Transport } from "../dist/transport.js";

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

test("direct Linux boot validates its own files before spawning the monitor", async t => {
  const dir = await tempDir(t);
  const kernelPath = join(dir, "kernel");
  await writeFile(kernelPath, "fake");
  await assert.rejects(VirtualMachine.start({}), /kernelPath/);
  await assert.rejects(VirtualMachine.start({ kernelPath, rootfsPath: kernelPath }), /512-byte/);
  await assert.rejects(VirtualMachine.start({ kernelPath, bootArgs: "bad\0args" }), /bootArgs/);
  await assert.rejects(VirtualMachine.start({ kernelPath, initrdPath: dir }), /Linux boot file/);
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

test("a checkpoint can only select a local read-only runtime image by digest", async t => {
  const rootDir = await tempDir(t);
  const arch = process.arch === "arm64" ? "aarch64" : "x86_64";
  const images = join(rootDir, "build/sdk", arch);
  await mkdir(images, { recursive: true });
  const metadata = { version: 1, arch: process.arch, platform: process.platform, memoryMiB: 512, vcpus: 1 };
  async function reject(runtimeImage, message) {
    await writeFile(join(rootDir, "sdk.json"), JSON.stringify({ ...metadata, runtimeImage }));
    await assert.rejects(Sandbox.restore(rootDir, { rootDir }), message);
  }
  for (const id of [null, 42, "../node.ext4", "a".repeat(63) + "\n", "g".repeat(64)])
    await reject(id, /Invalid SDK runtime image identifier/);
  const digest = "a".repeat(64);
  const path = join(images, "runtime-" + digest + ".ext4");
  const invalid = /Missing or unsafe read-only SDK runtime image/;
  await reject(digest, invalid);
  await writeFile(path, "", { mode: 0o444 });
  await reject(digest, invalid);
  await chmod(path, 0o600);
  await truncate(path, 128 * 1024 ** 2);
  await reject(digest, invalid);
  await chmod(path, 0o444);
  await symlink(path, join(images, "runtime-" + "b".repeat(64) + ".ext4"));
  await reject("b".repeat(64), invalid);
});

test("older checkpoints keep their original device and metadata across another save", async t => {
  const root = await tempDir(t);
  const images = join(root, "build/sdk", process.arch === "arm64" ? "aarch64" : "x86_64");
  await mkdir(images, { recursive: true });
  const digest = "b".repeat(64);
  const path = join(images, "node-" + digest + ".ext4");
  const meta = { nodeImage: digest };
  await writeFile(path, "");
  await truncate(path, 128 * 1024 ** 2);
  await chmod(path, 0o444);
  const device = checkpointImage(root, meta);
  assert.deepEqual(device, { path, digest, id: "sdknode" });
  assert.deepEqual(imageMetadata(device), meta);
  assert.throws(() => checkpointImage(root, { ...meta, runtimeImage: digest }), /Conflicting/);
  assert.throws(() => checkpointImage(root, { nodeImage: "../file" }), /Invalid SDK/);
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

async function mockTemplateBuild(t, capture) {
  const rootDir = await tempDir(t);
  const arch = process.arch === "arm64" ? "aarch64" : "x86_64";
  const mac = process.platform === "darwin";
  const files = [
    join(rootDir, mac ? "build" : "build/linux", "tachyonvm-api"),
    join(rootDir, mac ? ".assets" : ".assets/linux/" + arch, "Image"),
    join(rootDir, "build/sdk", arch, "images", "base", "guest.cpio"),
    join(rootDir, "build", "rv-store-api"),
  ];
  for (const file of [...files, files[0] + "-worker"]) {
    await mkdir(dirname(file), { recursive: true });
    await writeFile(file, "mock");
  }
  const guests = [];
  t.mock.method(Transport, "start", async (opts, onSpawn) => {
    const vm = {
      launch: opts,
      alive: true, canReseed: true, closed: new Promise(() => {}), paused: false,
      async rpc(request) { assert.equal(this.paused, false); return request.command; },
      async pause() { this.paused = true; },
      async stop() { this.alive = false; },
      async save(dir, metadata) {
        assert.equal(opts.restore, undefined);
        assert.equal(this.paused, true);
        await mkdir(dir, { mode: 0o700 });
        await writeFile(join(dir, "memory"), "memory", { mode: 0o600 });
        await capture(this);
        await writeFile(join(dir, "state"), "state", { mode: 0o600 });
        await writeFile(join(dir, "sdk.json"), JSON.stringify(metadata), { mode: 0o600 });
      },
    };
    guests.push(vm);
    onSpawn?.(vm);
    return vm;
  });
  const config = { api: files[0], kernel: files[1], initrd: files[2], vcpus: 1, memoryMiB: 512, bootTimeoutMs: 1000 };
  return { options: { rootDir }, config, guests };
}

test("an installed guest profile selects just its archive and optional read-only media", async t => {
  const { options, guests, config } = await mockTemplateBuild(t, async () => {});
  const dir = join(dirname(config.initrd), "../..");
  const imageDir = join(dir, "images", "custom-linux");
  const digest = "a".repeat(64);
  const path = join(dir, "runtime-" + digest + ".ext4");
  await mkdir(imageDir);
  await writeFile(join(imageDir, "guest.cpio"), "guest");
  const boot = async (image) => {
    const vm = await Sandbox.start({ ...options, image, bootMode: "cold" });
    await vm.delete();
    return guests.at(-1).launch;
  };
  assert.equal((await boot("custom-linux")).initrd, join(imageDir, "guest.cpio"));
  await assert.rejects(boot("missing"), /Missing guest image 'missing'/);
  await writeFile(join(imageDir, "runtime.sha256"), digest + "\n");
  await writeFile(join(imageDir, "boot.cpio"), "guest");
  await writeFile(path, "");
  await truncate(path, 6 * 1024 ** 2);
  await chmod(path, 0o444);
  const selected = await boot("custom-linux");
  assert.equal(selected.initrd, join(imageDir, "boot.cpio"));
  assert.deepEqual(selected.runtime, { path, digest, id: "runtime" });
  const base = await boot();
  assert.equal(base.initrd, config.initrd);
  assert.equal(base.runtime, undefined);
  assert.notEqual(new BootTemplate(base).path, new BootTemplate(selected).path);
  for (const image of ["", ".", "..", "../node", "/tmp/x", "a/b", "a\nb", null, 7])
    await assert.rejects(boot(image), /image name/);
  await assert.rejects(Sandbox.start({image:"base", initrdPath:config.initrd}), /either image or initrdPath/);
});

test("the x86 SDK kernel is paired only with its stock image", {
  skip: process.platform !== "linux" || process.arch !== "x64",
}, async t => {
  const { options, config, guests } = await mockTemplateBuild(t, async () => {});
  const dir = join(dirname(config.initrd), "../..");
  const kernel = join(dir, "vmlinux");
  const digest = "a".repeat(64);
  const medium = join(dir, "runtime-" + digest + ".ext4");
  await writeFile(medium, "");
  await truncate(medium, 128 * 1024 ** 2);
  await chmod(medium, 0o444);
  await writeFile(join(dirname(config.initrd), "runtime.sha256"), digest + "\n");
  await writeFile(join(dirname(config.initrd), "boot.cpio"), "mock");
  async function boot(overrides = {}) {
    const vm = await Sandbox.start({ ...options, bootMode: "cold", ...overrides });
    await vm.delete();
    return guests.at(-1).launch;
  }
  assert.equal((await boot()).kernel, config.kernel);
  await writeFile(kernel, "mock");
  const stock = await boot();
  assert.equal(stock.kernel, kernel);
  assert.equal(stock.sdkKernel, true);
  assert.equal(stock.initrd, join(dirname(config.initrd), "boot.cpio"));
  assert.equal(stock.runtime.path, medium);
  const single = join(dir, "vmlinux-1");
  await writeFile(single, "one");
  assert.equal((await boot()).kernel, single);
  for (const vcpus of [2, 8]) assert.equal((await boot({ vcpus })).kernel, kernel);
  for (const overrides of [{ initrdPath: config.initrd }, { kernelPath: config.kernel }, { apiPath: config.api }]) {
    const custom = await boot(overrides);
    assert.equal(custom.kernel, config.kernel);
    assert.equal(custom.initrd, config.initrd);
    assert.equal(custom.runtime, undefined);
    assert.equal(custom.sdkKernel, undefined);
  }
  await truncate(single, 0);
  await assert.rejects(boot(), /Invalid SDK kernel/);
  await truncate(kernel, 0);
  await assert.rejects(boot({ vcpus: 2 }), /Invalid SDK kernel/);
});

test("a new x86 store still prepares the right template while the first guest boots", {
  skip: process.platform !== "linux" || process.arch !== "x64",
}, async t => {
  const savedHome = process.env.TACHYONVM_HOME;
  process.env.TACHYONVM_HOME = await tempDir(t);
  t.after(() => { process.env.TACHYONVM_HOME = savedHome; });
  const { options, config, guests } = await mockTemplateBuild(t, async () => {});
  await writeFile(join(dirname(config.initrd), "../../vmlinux-1"), "kernel");
  assert.equal(BootTemplate.storeExists(), false);
  await assert.rejects(Sandbox.start({ ...options, bootMode: "template" }), /prepare/);
  assert.equal(guests.length, 0);
  const first = await Sandbox.start(options);
  assert.equal(first.bootSource, "cold");
  assert.equal(guests[0].launch.sdkKernel, true);
  await first.delete();
  await Sandbox.prepare(options);
  assert.equal(guests.length, 2);
  assert.equal(BootTemplate.storeExists(), true);
  const next = await Sandbox.start(options);
  assert.equal(next.bootSource, "template");
  await next.delete();
});

test("automatic starts share a separate builder without waiting for its save", { timeout: 5000 }, async t => {
  const writing = Promise.withResolvers(), finish = Promise.withResolvers();
  const { options, guests } = await mockTemplateBuild(t, async vm => {
    writing.resolve(vm);
    await finish.promise;
  });
  t.after(() => finish.resolve());
  const active = await Promise.all([Sandbox.start(options), Sandbox.start(options)]);
  t.after(() => Promise.all(active.map(vm => vm.delete())));
  const builder = await writing.promise;
  assert.equal(guests.length, 3);
  assert.equal(guests.filter(vm => vm.paused).length, 1);
  assert.equal(await active[0].run("foreground"), "foreground");
  await active[1].delete();
  assert.equal(builder.alive, true);
  await assert.rejects(Sandbox.start({ ...options, bootMode: "template" }), /prepare/);
  const preparing = Sandbox.prepare(options);
  finish.resolve();
  await preparing;
  assert.equal(builder.alive, false);
  assert.equal(guests.length, 3);
  const next = await Sandbox.start(options);
  t.after(() => next.delete());
  assert.equal(next.bootSource, "template");
});

test("failed background saves release the builder and permit retry", { timeout: 5000 }, async t => {
  let attempts = 0;
  const { options, guests } = await mockTemplateBuild(t, async () => {
    if (!attempts++) throw new Error("disk full");
  });
  const warning = t.mock.method(process, "emitWarning", () => {});
  const vm = await Sandbox.start(options);
  t.after(() => vm.delete());
  await assert.rejects(Sandbox.prepare(options), /disk full/);
  assert.equal(warning.mock.callCount(), 1);
  assert.equal(guests[1].alive, false);
  assert.equal(await vm.run("still running"), "still running");
  await assert.rejects(Sandbox.start({ ...options, bootMode: "template" }), /prepare/);
  await Promise.all([Sandbox.prepare(options), Sandbox.prepare(options)]);
  assert.equal(attempts, 2);
  assert.equal(guests[2].alive, false);
  const files = await readdir(join(process.env.TACHYONVM_HOME, "templates"));
  assert.deepEqual(files.filter(name => name.startsWith(".")), []);
});

test("template preparation respects another controller's lock", { timeout: 5000 }, async t => {
  const { options, config, guests } = await mockTemplateBuild(t, async () => {});
  const { path } = new BootTemplate(config);
  const unlock = tryLock(dirname(path), basename(path));
  assert.ok(unlock);
  const preparing = Sandbox.prepare(options);
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(guests.length, 0);
  unlock();
  await preparing;
  assert.equal(guests.length, 1);
  assert.equal(guests[0].alive, false);
});

test("queued preparation cannot recreate a discarded store", async t => {
  const { config, guests } = await mockTemplateBuild(t, async () => {});
  const original = process.env.TACHYONVM_HOME;
  const home = await tempDir(t);
  process.env.TACHYONVM_HOME = home;
  const template = new BootTemplate(config);
  process.env.TACHYONVM_HOME = original;
  await rm(home, { recursive: true });
  template.inBackground();
  await assert.rejects(template.prepare(), { code: "ENOENT" });
  assert.equal(guests.length, 0);
  await assert.rejects(readdir(home), { code: "ENOENT" });
});

test("failed parallel checkpoint writes wait for their sibling before returning", async () => {
  const { saveTogether } = await import("../dist/store.js");
  let finished = false;
  await assert.rejects(saveTogether(Promise.reject(new Error("save failed")), new Promise(resolve => {
    setTimeout(() => { finished = true; resolve(); }, 15);
  })), /save failed/);
  assert.equal(finished, true);
});
