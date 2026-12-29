import "./home.mjs";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import { existsSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { describe, test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { Sandbox } from "@tachyonvm/sdk";
import { GuestError, Transport } from "../dist/transport.js";

// A Unix socket and two pipes exercise the actual transport without a hypervisor.
// Use a short shebang path even when Node was installed under a path with spaces.
function fixture(t, mode = "", reportedPmem = undefined) {
  const dir = mkdtempSync("/tmp/tachyon-test-");
  const active = [];
  t.after(async () => {
    await Promise.all(active.map(vm => vm.stop()));
    rmSync(dir, { recursive: true, force: true });
  });
  const api = join(dir, "mock.mjs");
  symlinkSync(process.execPath, join(dir, "node"));
  writeFileSync(api, `#!${dir}/node
import { createServer } from "node:http";
import { createInterface } from "node:readline";
import { writeFileSync } from "node:fs";
const mode = ${JSON.stringify(mode)};
const reportedPmem = ${JSON.stringify(reportedPmem)};
const binary = mode.startsWith("binary");
const socket = process.argv[3];
const native = process.argv.includes("--sdk-boot");
if (native !== (process.env.TACHYON_SDK_BOOT !== undefined)) process.exit(2);
const config = {
  "machine-config": { vcpu_count: 1, mem_size_mib: 512 },
  drives: [], pmem: [], "device-passthrough": [], "network-interfaces": mode === "nic" ? [{}] : [],
  vsock: null, balloon: null, "memory-hotplug": null, "mmds-config": null, entropy: null,
};
writeFileSync(new URL("process", import.meta.url), JSON.stringify({ socket, pid: process.pid }));
function send(frame) { process.stdout.write("!" + JSON.stringify(frame) + "\\n"); }
createServer((req, res) => {
  const chunks = [];
  req.on("data", chunk => chunks.push(chunk));
  req.on("end", () => {
    if (req.url === "/boot-source") writeFileSync(new URL("boot", import.meta.url), Buffer.concat(chunks));
    if (req.url === "/drives/root") {
      const disk = JSON.parse(Buffer.concat(chunks));
      if (mode === "writable") disk.is_read_only = false;
      config.drives = [disk];
    }
    if (req.url === "/pmem/runtime" || req.url === "/snapshot/load") {
      const body = JSON.parse(Buffer.concat(chunks).toString());
      writeFileSync(new URL("setup", import.meta.url), JSON.stringify({ method: req.method, url: req.url, body }));
      if (req.url === "/pmem/runtime") config.pmem = [body];
    }
    if (req.url === "/vm/config" && reportedPmem !== undefined) config.pmem = reportedPmem;
    if (req.url === "/actions" || req.url === "/vm") writeFileSync(new URL("ran", import.meta.url), "");
    if (req.url === "/actions" && mode !== "silent") {
      process.stdout.write("booting\\n!linux\\n");
      if (mode === "mount-failed") process.stdout.write("!init runtime mount (19)\\x1b\\n");
      if (binary) send({ ready: "tachyon-sdk/2", uid: 65534, arch: process.arch, reseed: true });
      else send({ ready: "tachyon-sdk/1", uid: mode === "root" ? 0 : 65534, arch: process.arch, node: process.version });
    }
    if (req.url === "/vm" && mode === "broken") {
      res.writeHead(200, { "Content-Length": 42 });
      res.write("{");
      return setTimeout(() => res.destroy(), 5);
    }
    if (req.url === "/vm" && mode === "oversized-http") {
      res.writeHead(400);
      return res.end(Buffer.alloc(1024 * 1024 + 1, 32));
    }
    if (req.url === "/vm" && (mode.startsWith("stock-") || mode === "binary-stock")) {
      const state = JSON.parse(Buffer.concat(chunks)).state;
      if (req.method !== "PATCH" || !["Paused", "Resumed"].includes(state)) return req.socket.destroy();
      if (mode === "stock-extra") return req.socket.end("HTTP/1.1 204 No Content\\r\\n\\r\\nextra");
      req.socket.write("HTTP/1.1 204 No ");
      if (mode === "stock-short") return req.socket.end();
      return setTimeout(() => req.socket.write("Content\\r\\n\\r\\n"), 5);
    }
    if (req.url === "/vm" && mode === "denied") {
      res.writeHead(400);
      return res.end(JSON.stringify({ fault_message: "Cannot pause" }));
    }
    if (req.method === "GET") return res.end(JSON.stringify(config));
    res.writeHead(204);
    res.end();
  });
}).listen(socket, () => {
  if (!native) return;
  writeFileSync(new URL("setup", import.meta.url), process.env.TACHYON_SDK_BOOT);
  send({ ready: "tachyon-sdk/2", uid: mode === "binary-root" ? 0 : 65534, arch: process.arch, reseed: true });
});
if (binary) {
  let input = Buffer.alloc(0);
  process.stdin.on("data", bytes => {
    input = Buffer.concat([input, bytes]);
    if (input.length < 4 || input.length < input.readUInt16LE()) return;
    const id = input[2], op = input[3];
    input = Buffer.alloc(0);
    const reply = Buffer.from([6, 0, 0, 0, id, op === 83 ? 2 : 0]);
    if (mode === "binary-short") reply.writeUInt32LE(5);
    if (mode === "binary-huge") reply.writeUInt32LE(0xffffffff);
    process.stdout.write(reply.subarray(0, 2));
    setTimeout(() => process.stdout.write(reply.subarray(2)), 5);
  });
} else createInterface({ input: process.stdin }).on("line", line => {
  const { id, op } = JSON.parse(line);
  if (op === "hang") return;
  if (op === "exit") process.exit(1);
  if (op === "oversized") return process.stdout.write("!".repeat(1024 * 1024 + 1));
  if (op === "mismatch") return send({ id: id + 1, result: null });
  if (op === "error") return send({ id, error: { code: "ENOENT", message: "missing" } });
  send({ id, result: op === "ping" ? "pong" : "a".repeat(160000) });
});
`, { mode: 0o700 });
  const options = { api, kernel: "/kernel", initrd: "/initrd", vcpus: 1, memoryMiB: 512, bootTimeoutMs: 5000 };
  return {
    options,
    boot: () => JSON.parse(readFileSync(join(dir, "boot"), "utf8")),
    setup: () => JSON.parse(readFileSync(join(dir, "setup"), "utf8")),
    ran: () => existsSync(join(dir, "ran")),
    spawned: () => existsSync(join(dir, "process")),
    async start(overrides) {
      const vm = await Transport.start({ ...options, ...overrides });
      active.push(vm);
      return vm;
    },
    checkCleanup() {
      const { pid, socket } = JSON.parse(readFileSync(join(dir, "process"), "utf8"));
      assert.equal(existsSync(socket), false);
      assert.throws(() => process.kill(pid, 0), { code: "ESRCH" });
    },
  };
}

describe("local VM transport", { skip: process.platform === "win32" }, () => {
  const digest = "a".repeat(64);
  const runtime = { id: "runtime", digest, path: "/sdk/runtime-" + digest + ".ext4" };
  const medium = { id: "runtime", path_on_host: runtime.path, read_only: true, root_device: false };
  const stock = { bundledApi: true, sdkKernel: true, runtime };

  test("stock boot submits one native board and waits for an unprivileged agent", async t => {
    const mock = fixture(t, "binary");
    const vm = await mock.start({ ...stock, vcpus: 2, memoryMiB: 256 });
    const board = mock.setup();
    assert.deepEqual(board["machine-config"], { vcpu_count: 2, mem_size_mib: 256 });
    assert.deepEqual(board.pmem, [medium]);
    assert.equal(board["boot-source"].kernel_image_path, "/kernel");
    assert.equal(board["boot-source"].initrd_path, "/initrd");
    assert.match(board["boot-source"].boot_args, /console=null/);
    assert.doesNotMatch(board["boot-source"].boot_args, /noapic/);
    assert.equal(mock.ran(), false);
    assert.equal(await vm.rpc({ op: "ping" }, 3000), "pong");
    await vm.stop();
    mock.checkCleanup();

    const root = fixture(t, "binary-root");
    await assert.rejects(root.start(stock), /identity/);
    root.checkCleanup();
  });

  test("a native boot without optional media has an empty device list", async t => {
    const mock = fixture(t, "binary");
    const vm = await mock.start({ bundledApi: true, sdkKernel: true });
    assert.deepEqual(mock.setup().pmem, []);
    assert.equal(await vm.rpc({ op: "ping" }, 3000), "pong");
    await vm.stop();
    mock.checkCleanup();
  });

  test("direct boot accepts a silent guest and requires its exact read-only root disk", async t => {
    const direct = { bootArgs: "console=ttyS0", rootfs: "/root.ext4" };
    const mock = fixture(t, "silent");
    const vm = await mock.start({ direct, initrd: "" });
    assert.equal(mock.ran(), true);
    assert.deepEqual(mock.boot(), { kernel_image_path: "/kernel", boot_args: direct.bootArgs });
    await vm.stop();
    mock.checkCleanup();

    const unsafe = fixture(t, "writable");
    await assert.rejects(unsafe.start({ direct, initrd: "" }), /read-only root/);
    assert.equal(unsafe.ran(), false);
    unsafe.checkCleanup();
  });

  test("custom launches and restores retain HTTP configuration", async t => {
    for (const overrides of [{ bundledApi: false }, { sdkKernel: false }]) {
      const mock = fixture(t, "binary");
      const vm = await mock.start({ ...stock, ...overrides });
      assert.equal(mock.ran(), true);
      assert.equal(await vm.rpc({ op: "ping" }, 3000), "pong");
    }
    const restore = fixture(t, "binary-stock", [medium]);
    await restore.start({ ...stock, restore: "/snapshot", binary: true, reseed: true });
    assert.equal(restore.setup().url, "/snapshot/load");
  });

  test("attaches only the read-only runtime image and overrides its path before resuming", async t => {
    const boot = fixture(t, "binary");
    const vm = await boot.start({ runtime });
    assert.deepEqual(boot.setup(), { method: "PUT", url: "/pmem/runtime", body: medium });
    assert.equal(await vm.rpc({ op: "ping" }, 3000), "pong");
    const restore = fixture(t, "binary", [medium]);
    const clone = await restore.start({ runtime, restore: "/snapshot", binary: true, reseed: true });
    const setup = restore.setup();
    assert.equal(setup.method, "PUT");
    assert.equal(setup.url, "/snapshot/load");
    assert.equal(setup.body.resume_vm, false);
    assert.deepEqual(setup.body.pmem_overrides, [{ id: medium.id, path_on_host: runtime.path }]);
    assert.equal(await clone.rpc({ op: "ping" }, 3000), "pong");
  });

  test("invalid or unexpected PMEM fails before guest execution on boot and restore", async t => {
    for (const [reported, options] of [
      [[medium], {}],
      [[{ ...medium, path_on_host: "/other.ext4" }], { runtime }],
      [[{ ...medium, read_only: false }], { runtime }],
      [[{ ...medium, id: "other" }], { runtime, restore: "/snapshot" }],
      [[{ ...medium, root_device: true }], { runtime, restore: "/snapshot" }],
      [[medium, medium], { runtime, restore: "/snapshot" }],
      [[null], { runtime, restore: "/snapshot" }],
      [null, { runtime }],
      [[], { runtime, restore: "/snapshot" }],
    ]) {
      const mock = fixture(t, "binary", reported);
      await assert.rejects(mock.start(options), /pmem configuration|read-only SDK runtime image/);
      assert.equal(mock.ran(), false);
      mock.checkCleanup();
    }
  });

  test("negotiates binary framing and restores it before requesting a fresh seed", async t => {
    const mock = fixture(t, "binary");
    const vm = await mock.start();
    assert(vm.canReseed);
    await assert.rejects(vm.rpc({ op: "stat", path: "/absent" }, 3000), { code: "ENOENT" });
    assert.equal(await vm.rpc({ op: "ping" }, 3000), "pong");
    const clone = await mock.start({ restore: "/snapshot", binary: true, reseed: true });
    assert.equal(await clone.rpc({ op: "ping" }, 3000), "pong");
  });

  test("rejects impossible binary lengths before waiting for a payload", async t => {
    for (const mode of ["binary-short", "binary-huge"]) {
      const vm = await fixture(t, mode).start();
      await assert.rejects(vm.rpc({ op: "ping" }, 3000), /response length/);
      assert(!vm.alive);
    }
  });

  test("rejects a missing executable, unexpected hardware or privileged agent", async t => {
    const mock = fixture(t);
    await assert.rejects(mock.start({ api: mock.options.api + ".absent" }), { code: "ENOENT" });
    await assert.rejects(mock.start({ vcpus: 2 }), /configuration/);
    await assert.rejects(fixture(t, "nic").start({ restore: "/snapshot" }), /network-interfaces/);
    await assert.rejects(fixture(t, "root").start(), /identity/);
    mock.checkCleanup();
  });

  test("handles fragmented replies and stays synchronized after recoverable errors", async t => {
    const mock = fixture(t);
    const vm = await mock.start();
    const ask = op => vm.rpc({ op }, 3000);
    assert.equal((await ask("many")).length, 160000);
    await assert.rejects(ask("λ".repeat(2048)), RangeError);
    await assert.rejects(ask("error"), e => e instanceof GuestError && e.code === "ENOENT");
    assert.equal(await ask("ping"), "pong");
    await Promise.all([vm.stop(), vm.stop()]);
    mock.checkCleanup();
  });

  test("checks API status and stops if the server drops a mutation reply", async t => {
    const denied = await fixture(t, "denied").start();
    await assert.rejects(denied.pause(), /HTTP 400.*Cannot pause/);
    assert(denied.alive);
    const broken = await fixture(t, "broken").start();
    await assert.rejects(broken.pause());
    assert(!broken.alive);
    const huge = await fixture(t, "oversized-http").start();
    await assert.rejects(huge.pause(), /Oversized TachyonVM API response/);
    assert(!huge.alive);
  });

  test("stock state changes accept fragmented acknowledgements and stop on ambiguous replies", async t => {
    const options = { runtime, bundledApi: true };
    const vm = await fixture(t, "stock-split").start(options);
    await vm.pause();
    await vm.resume();
    const denied = await fixture(t, "denied").start(options);
    await assert.rejects(denied.pause(), /HTTP 400/);
    assert(denied.alive);
    for (const mode of ["stock-short", "stock-extra"]) {
      const broken = await fixture(t, mode).start(options);
      await assert.rejects(broken.pause(), /Lost PATCH/);
      assert(!broken.alive);
    }
  });

  test("stops on a missing boot greeting", async t => {
    await assert.rejects(fixture(t, "silent").start({ bootTimeoutMs: 300 }), /startup timed out/);
  });

  test("reports a bounded guest init failure without terminal control codes", async t => {
    const mock = fixture(t, "mount-failed");
    await assert.rejects(mock.start(), { message: "Guest init failed at runtime mount (19)?" });
    mock.checkCleanup();
  });

  test("stop interrupts an in-progress boot before the handshake deadline", { timeout: 6000 }, async t => {
    const mock = fixture(t, "silent");
    const vm = new Sandbox({ apiPath: mock.options.api, initrdPath: mock.options.api });
    t.after(() => vm.stop());
    const boot = assert.rejects(vm.start());
    for (let i = 0; i < 200 && !mock.spawned(); ++i) await delay(10);
    assert(mock.spawned());
    await vm.stop();
    await boot;
    assert.equal(vm.state, "stopped");
    mock.checkCleanup();
  });

  for (const [op, expected] of [
    ["mismatch", /ID mismatch/], ["oversized", /Oversized/], ["hang", /timed out/], ["exit", /closed/],
  ]) {
    test("stops and cleans up after " + op, async t => {
      const mock = fixture(t);
      const vm = await mock.start({ restore: "/snapshot" });
      await assert.rejects(vm.rpc({ op }, op === "hang" ? 50 : 3000), expected);
      assert(!vm.alive);
      mock.checkCleanup();
    });
  }

  test("cleans up on Ctrl+C and preserves the parent signal", async t => {
    const mock = fixture(t);
    const module = new URL("../dist/transport.js", import.meta.url);
    const parent = spawn(process.execPath, ["--input-type=module", "-e", `
      import { Transport } from ${JSON.stringify(module.href)};
      await Transport.start(${JSON.stringify(mock.options)});
      console.log("ready");
    `], { stdio: ["ignore", "pipe", "inherit"], env: {} });
    t.after(() => parent.kill("SIGTERM"));
    const exit = once(parent, "exit");
    await Promise.race([once(parent.stdout, "data"), exit.then(() => assert.fail("Startup failed"))]);
    parent.kill("SIGINT");
    assert.deepEqual(await exit, [null, "SIGINT"]);
    mock.checkCleanup();
  });
});
