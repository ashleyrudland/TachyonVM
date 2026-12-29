import { spawn, type ChildProcessWithoutNullStreams } from "node:child_process";
import { randomBytes } from "node:crypto";
import { once } from "node:events";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { writeFile } from "node:fs/promises";
import { Agent, request, type IncomingMessage } from "node:http";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { encodeRequest, decodeReply } from "./protocol.js";
import { saveTogether } from "./store.js";

export type LaunchOptions = {
  api: string;
  kernel: string;
  initrd: string;
  vcpus: number;
  memoryMiB: number;
  bootTimeoutMs: number;
  restore?: string;
  reseed?: boolean;
  binary?: boolean;
};

type Message = Record<string, unknown>;
const MAX_REPLY = 1024 * 1024;
const MAX_REQUEST = 4096;
const CONTROL_TIMEOUT = 30_000;

// No guest-supplied terminal control characters in exception messages.
function printable(text: string): string {
  return text.slice(0, 1024).replace(/[\x00-\x1f\x7f-\x9f]/g, "?");
}

export class GuestError extends Error {
  readonly code: string;
  constructor(code: string, message: string) {
    super(printable(message));
    this.name = "GuestError";
    this.code = printable(code);
  }
}

function object(value: unknown): value is Message {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function parse(data: Uint8Array): Message {
  try {
    const value: unknown = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(data));
    if (object(value)) return value;
  } catch { /* Avoid exposing raw protocol data in parser exceptions. */ }
  throw new Error("Invalid TachyonVM JSON response");
}

function validate(config: Message, options: LaunchOptions): void {
  const machine = config["machine-config"];
  if (!object(machine) || machine.vcpu_count !== options.vcpus ||
      machine.mem_size_mib !== options.memoryMiB) {
    throw new Error("VM CPU or RAM configuration does not match the requested sandbox");
  }
  for (const key of ["drives", "pmem", "network-interfaces", "device-passthrough"]) {
    if (!Array.isArray(config[key]) || config[key].length !== 0) {
      throw new Error("Expected an empty " + key + " array");
    }
  }
  for (const key of ["vsock", "mmds-config", "balloon", "memory-hotplug", "entropy"]) {
    if (config[key] !== null) throw new Error("Unexpected guest device or metadata: " + key);
  }
}

// Keep partial frames bounded even when the UART delivers a byte at a time.
async function* frames(stream: NodeJS.ReadableStream, binary: () => boolean): AsyncGenerator<Buffer> {
  const buffer = Buffer.allocUnsafe(MAX_REPLY);
  let used = 0, target = 4;
  for await (const data of stream) {
    const chunk = Buffer.from(data);
    let pos = 0;
    while (pos < chunk.length) {
      // Boot diagnostics and v1 use lines. Once the guest advertises v2,
      // consume a bounded length prefix, including across UART read boundaries.
      if (binary()) {
        const n = chunk.copy(buffer, used, pos, pos + target - used);
        used += n;
        pos += n;
        if (used === 4) {
          target = buffer.readUInt32LE();
          if (target < 6 || target > MAX_REPLY) throw new Error("Invalid guest response length");
        }
        if (used === target) {
          yield buffer.subarray(0, used);
          used = 0;
          target = 4;
        }
        continue;
      }
      const newline = chunk.indexOf(10, pos);
      const end = newline < 0 ? chunk.length : newline;
      if (used + end - pos > MAX_REPLY) throw new Error("Oversized guest response");
      used += chunk.copy(buffer, used, pos, end);
      if (newline >= 0) {
        yield buffer.subarray(0, used);
        used = 0;
      }
      pos = end + 1;
    }
  }
  throw new Error("TachyonVM closed the guest console");
}

async function deadline<T>(promise: Promise<T>, ms: number, task: string): Promise<T> {
  let timer: NodeJS.Timeout | undefined;
  try {
    return await Promise.race([promise, new Promise<never>((_, reject) => {
      timer = setTimeout(() => reject(new Error(task + " timed out")), ms);
    })]);
  } finally {
    clearTimeout(timer);
  }
}

// Each VMM leads its own process group, including the vCPU and storage workers.
// Share exit hooks across sandboxes and leave application signal handlers intact.
const live = new Map<number, { dir: string; vm: Transport }>();
const signals = ["SIGINT", "SIGTERM", "SIGHUP"] as const;
function cleanup(pid: number, dir: string): void {
  if (live.get(pid)?.dir !== dir) return;
  live.delete(pid);
  try { process.kill(-pid, "SIGKILL"); } catch { /* Already reaped. */ }
  try { rmSync(dir, { recursive: true, force: true }); } catch { /* Best effort on exit. */ }
  if (live.size === 0) {
    process.off("exit", cleanupAll);
    for (const signal of signals) process.off(signal, interrupted);
  }
}
function cleanupAll(): void {
  for (const [pid, { dir }] of live) cleanup(pid, dir);
}
function interrupted(signal: NodeJS.Signals): void {
  // Reap children before propagating the signal. A Linux container's PID 1
  // may not reap orphans if this controller exits first.
  const propagate = process.listenerCount(signal) === 1;
  void Promise.allSettled([...live.values()].map(({ vm }) => vm.stop())).then(() => {
    if (propagate && process.listenerCount(signal) === 0) process.kill(process.pid, signal);
  });
}
function track(vm: Transport, dir: string): void {
  if (live.size === 0) {
    process.on("exit", cleanupAll);
    for (const signal of signals) process.on(signal, interrupted);
  }
  live.set(vm.pid, { dir, vm });
}

export class Transport {
  readonly pid: number;
  canReseed = false;
  private binary = false;
  private readonly agent = new Agent({ keepAlive: true, maxSockets: 1, timeout: 10_000 });
  private readonly child: ChildProcessWithoutNullStreams;
  private readonly socket: string;
  private readonly serial: AsyncGenerator<Buffer>;
  private readonly exited: Promise<void>;
  private stopping?: Promise<void>;
  private sequence = 0;
  private pending = false;

  private constructor(child: ChildProcessWithoutNullStreams, pid: number, dir: string) {
    this.child = child;
    this.pid = pid;
    this.socket = join(dir, "api");
    this.serial = frames(child.stdout, () => this.binary);
    track(this, dir);
    this.exited = new Promise<void>((done) => {
      child.once("exit", () => { this.agent.destroy(); cleanup(pid, dir); done(); });
    });
    const fail = () => { void this.stop(); };
    child.on("error", fail);
    child.stdin.on("error", fail);
    child.stdout.on("error", fail);
    child.stderr.on("error", fail).resume();
  }

  static async start(opts: LaunchOptions, onSpawn?: (vm: Transport) => void): Promise<Transport> {
    // /tmp keeps AF_UNIX paths short even on macOS. mkdtemp creates mode 0700.
    const dir = mkdtempSync("/tmp/tachyon-sdk-");
    let vm: Transport | undefined;
    try {
      const child = spawn(resolve(opts.api), ["--api-sock", join(dir, "api"), "--log-path", "/dev/null"], {
        cwd: dir, shell: false, detached: true, stdio: "pipe",
        env: { PATH: "/usr/bin:/bin", HOME: dir, TMPDIR: dir },
      });
      if (child.pid === undefined) {
        // Errors such as ENOENT are emitted asynchronously by spawn.
        await once(child, "spawn");
        throw new Error("TachyonVM started without a process ID");
      }
      vm = new Transport(child, child.pid, dir);
      onSpawn?.(vm);
      await deadline(vm.boot(opts), opts.bootTimeoutMs, "TachyonVM startup");
      return vm;
    } catch (error) {
      if (vm) await vm.stop();
      else rmSync(dir, { recursive: true, force: true });
      throw error;
    }
  }

  get closed(): Promise<void> { return this.exited; }

  get alive(): boolean {
    return !this.stopping && this.child.exitCode === null && this.child.signalCode === null && live.has(this.pid);
  }

  private async http(method: string, path: string, body?: Message): Promise<Message> {
    if (!this.alive) throw new Error("TachyonVM is stopped");
    const payload = body ? JSON.stringify(body) : "";
    const req = request({
      socketPath: this.socket, method, path, agent: this.agent,
      headers: { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(payload) },
    });
    const timer = setTimeout(() => req.destroy(new Error("TachyonVM HTTP timeout")), CONTROL_TIMEOUT);
    let status: number | undefined;
    let data: Message;
    try {
      const res = await new Promise<IncomingMessage>((resolve, reject) => {
        // A timeout can still destroy the request after headers arrive.
        req.on("error", reject);
        req.once("response", resolve);
        req.end(payload);
      });
      status = res.statusCode;
      const chunks: Buffer[] = [];
      let length = 0;
      for await (const chunk of res) {
        length += chunk.length;
        if (length > MAX_REPLY) throw new Error("Oversized TachyonVM API response");
        chunks.push(chunk);
      }
      data = length ? parse(Buffer.concat(chunks)) : {};
    } catch (error) {
      req.destroy();
      // If a mutation lost its reply, we cannot safely infer the VM state.
      if (method !== "GET") await this.stop();
      throw error;
    } finally {
      clearTimeout(timer);
    }
    if (status !== (method === "GET" ? 200 : 204)) {
      const reason = typeof data.fault_message === "string" ? printable(data.fault_message) : "Request failed";
      throw new Error(method + " " + path + " (HTTP " + status + "): " + reason);
    }
    return data;
  }

  private async boot(opts: LaunchOptions): Promise<void> {
    while (true) {
      try {
        await this.http("GET", "/");
        break;
      } catch (error) {
        const code = (error as NodeJS.ErrnoException).code;
        if (!this.alive || (code !== "ENOENT" && code !== "ECONNREFUSED")) throw error;
        await delay(1);
      }
    }
    if (opts.restore) {
      const dir = resolve(opts.restore);
      await this.http("PUT", "/snapshot/load", {
        snapshot_path: join(dir, "state"), resume_vm: false,
        mem_backend: { backend_type: "File", backend_path: join(dir, "memory") },
      });
      validate(await this.http("GET", "/vm/config"), opts);
      // The VMM reads serial input only when running. Queue the handshake as
      // we resume, after validating the paused guest and its devices.
      this.canReseed = opts.reseed === true;
      this.binary = opts.binary === true;
      const hello = this.canReseed
        ? { op: "reseed", seed: randomBytes(32).toString("base64") }
        : { op: "ping" };
      const [reply] = await Promise.all([this.rpc(hello, opts.bootTimeoutMs), this.resume()]);
      if (reply !== (this.canReseed ? "seeded" : "pong"))
        throw new Error("Restored guest failed its readiness handshake");
      return;
    }
    await this.http("PUT", "/machine-config", { vcpu_count: opts.vcpus, mem_size_mib: opts.memoryMiB });
    await this.http("PUT", "/boot-source", {
      kernel_image_path: resolve(opts.kernel), initrd_path: resolve(opts.initrd),
      // The isolated SDK machine has neither PCI devices nor a keyboard.
      boot_args: "console=ttyS0 quiet reboot=k panic=1 rootfstype=ramfs" +
        (process.arch === "x64" ? " pci=off i8042.noaux i8042.nokbd" : ""),
    });
    validate(await this.http("GET", "/vm/config"), opts);
    await this.http("PUT", "/actions", { action_type: "InstanceStart" });
    // Linux may emit diagnostics before PID 1 configures the raw console.
    let bytes = 0;
    for (let i = 0; i < 128; i++) {
      const line = await this.nextLine();
      bytes += line.length;
      if (bytes > 65536) throw new Error("Excessive guest boot diagnostics");
      if (line[0] !== 33 || line[1] !== 123) continue;
      const greeting = parse(line.subarray(1));
      const binary = greeting.ready === "tachyon-sdk/2" && greeting.reseed === true;
      const legacy = greeting.ready === "tachyon-sdk/1" && typeof greeting.node === "string";
      if ((!binary && !legacy) || greeting.uid !== 65534 || greeting.arch !== process.arch) {
        throw new Error("Unexpected TachyonVM guest agent or identity");
      }
      this.binary = binary;
      this.canReseed = greeting.reseed === true;
      return;
    }
    throw new Error("Missing TachyonVM guest agent greeting");
  }

  private async nextLine(): Promise<Buffer> {
    const frame = await this.serial.next();
    if (frame.done) throw new Error("Guest console closed");
    return frame.value;
  }

  async rpc<T>(request: Message, timeoutMs: number): Promise<T> {
    if (!this.alive) throw new Error("TachyonVM is stopped");
    if (this.pending) throw new Error("Another guest request is pending");
    const id = ++this.sequence;
    const packet = this.binary ? encodeRequest(request, id) : Buffer.from(JSON.stringify({ ...request, id }) + "\n");
    if (packet.length > MAX_REQUEST) throw new RangeError("Guest request exceeds 4096 bytes");
    this.pending = true;
    try {
      this.child.stdin.write(packet);
      const line = await deadline(this.nextLine(), timeoutMs, "Guest response");
      if (!this.binary && line[0] !== 33) throw new Error("Invalid guest frame");
      const reply = this.binary ? decodeReply(request, id, line) : parse(line.subarray(1));
      if (reply.id !== id) throw new Error("Guest response ID mismatch");
      if (object(reply.error) && typeof reply.error.code === "string" &&
          typeof reply.error.message === "string" && !("result" in reply)) {
        throw new GuestError(reply.error.code, reply.error.message);
      }
      if ("error" in reply || !("result" in reply)) throw new Error("Malformed guest response");
      return reply.result as T;
    } catch (error) {
      // A well-formed guest failure leaves the stream synchronized.
      if (!(error instanceof GuestError)) await this.stop();
      throw error;
    } finally {
      this.pending = false;
    }
  }

  async pause(): Promise<void> {
    await this.http("PATCH", "/vm", { state: "Paused" });
  }

  async resume(): Promise<void> {
    await this.http("PATCH", "/vm", { state: "Resumed" });
  }

  async save(directory: string, metadata: Message): Promise<void> {
    const dir = resolve(directory);
    mkdirSync(dir, { mode: 0o700 });
    try {
      await saveTogether(
        this.http("PUT", "/snapshot/create", {
          snapshot_type: "Full", mem_file_path: join(dir, "memory"), snapshot_path: join(dir, "state"),
        }),
        writeFile(join(dir, "sdk.json"), JSON.stringify({ ...metadata, binary: this.binary }), { mode: 0o600, flag: "wx", flush: true }),
      );
    } catch (error) {
      rmSync(dir, { recursive: true, force: true });
      throw error;
    }
  }

  async stop(): Promise<void> {
    if (!this.stopping) {
      this.stopping = this.shutdown();
    }
    return this.stopping;
  }

  private async shutdown(): Promise<void> {
    if (this.alive) {
      this.child.kill("SIGTERM");
      const timer = setTimeout(() => {
        try { if (live.has(this.pid)) process.kill(-this.pid, "SIGKILL"); }
        catch { /* The OS may have reaped the process before the exit event. */ }
      }, 2500);
      try { await this.exited; } finally { clearTimeout(timer); }
    }
    this.child.stdin.destroy();
    this.child.stdout.destroy();
    this.child.stderr.destroy();
  }
}
