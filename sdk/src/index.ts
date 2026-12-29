import { lstatSync, readFileSync, statSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { Files, guestPath } from "./files.js";
import { Store } from "./store.js";
import { BootTemplate } from "./template.js";
import { Transport, type LaunchOptions } from "./transport.js";

export { GuestError } from "./transport.js";
export type { Files, DirectoryEntry, FileInfo, FileType, HostFile } from "./files.js";

export interface IdleOptions {
  /** Milliseconds of inactivity after the last operation. Zero disables the timer. */
  timeoutMs?: number;
  /** Alias for timeoutMs, also in milliseconds. */
  timeout?: number;
  /** Delete saved state on idle shutdown. Defaults to false. */
  cleanupOnTimeout?: boolean;
}

export interface SandboxOptions extends IdleOptions {
  /** Path to a built TachyonVM checkout. Defaults to the checkout containing this SDK. */
  rootDir?: string;
  apiPath?: string;
  kernelPath?: string;
  initrdPath?: string;
  vcpus?: number;
  memoryMiB?: number;
  bootTimeoutMs?: number;
  /** Use a prepared local guest when available, require one, or force a fresh Linux boot. */
  bootMode?: "auto" | "template" | "cold";
}

export interface RunOptions {
  cwd?: string;
  env?: Record<string, string>;
  timeoutMs?: number;
}

export interface CommandResult {
  stdout: string;
  stderr: string;
  exitCode: number;
  signal: string | null;
  timedOut: boolean;
  truncated: boolean;
}

export type SandboxState = "new" | "starting" | "running" | "paused" | "stopping" | "stopped" | "deleted";

function integer(name: string, value: number, min: number, max: number): number {
  if (!Number.isSafeInteger(value) || value < min || value > max)
    throw new RangeError(name + " must be an integer from " + min + " to " + max);
  return value;
}

function imageDirectory(root: string): string {
  return join(root, "build", "sdk", process.arch === "arm64" ? "aarch64" : "x86_64");
}

// The image builder installs the checked Node filesystem under a content
// address. Only that directory is trusted. Checkpoints can select a digest,
// never a host path. A rebuild can publish a new digest without breaking VMs
// that still use an earlier read-only image.
function nodeImage(directory: string, digest: unknown) {
  if (typeof digest !== "string" || digest.length !== 64 || !/^[a-f0-9]+$/.test(digest))
    throw new Error("Invalid SDK Node image identifier");
  const path = join(directory, "node-" + digest + ".ext4");
  const file = lstatSync(path, { throwIfNoEntry: false });
  if (!file?.isFile() || file.size !== 128 * 1024 ** 2 || (file.mode & 0o222))
    throw new Error("Missing or unsafe read-only SDK Node image: " + digest);
  return { path, digest };
}

function selectStockImage(config: LaunchOptions, options: SandboxOptions): void {
  if (options.kernelPath || options.initrdPath || options.apiPath) return;
  const directory = dirname(config.initrd);
  const manifest = join(directory, "runtime.sha256");
  const file = lstatSync(manifest, { throwIfNoEntry: false });
  if (!file) return; // Existing builds contain only the self-contained cpio.
  if (!file.isFile() || file.size !== 65) throw new Error("Invalid SDK runtime manifest");
  const entry = readFileSync(manifest, "utf8");
  if (!entry.endsWith("\n")) throw new Error("Invalid SDK runtime manifest");
  config.runtime = nodeImage(directory, entry.slice(0, -1));
  config.initrd = join(directory, "boot.cpio");
  if (process.platform === "linux" && process.arch === "x64") {
    // Older builds provide only the SMP kernel. Never select a uniprocessor
    // image for a guest that was promised more than one vCPU.
    for (const name of config.vcpus === 1 ? ["vmlinux-1", "vmlinux"] : ["vmlinux"]) {
      const kernel = join(directory, name);
      const image = lstatSync(kernel, { throwIfNoEntry: false });
      if (!image) continue;
      if (!image.isFile() || !image.size) throw new Error("Invalid SDK kernel");
      config.kernel = kernel;
      config.sdkKernel = true;
      break;
    }
  }
}

function launchOptions(options: SandboxOptions): LaunchOptions {
  if (!["auto", "template", "cold"].includes(options.bootMode ?? "auto"))
    throw new TypeError("Invalid bootMode");
  const mac = process.platform === "darwin" && process.arch === "arm64";
  if (!mac && !(process.platform === "linux" && ["x64", "arm64"].includes(process.arch))) {
    throw new Error("TachyonVM requires Apple silicon or a Linux x86-64/ARM64 KVM host");
  }
  const arch = process.arch === "arm64" ? "aarch64" : "x86_64";
  const root = resolve(options.rootDir ?? fileURLToPath(new URL("../../", import.meta.url)));
  return {
    api: resolve(options.apiPath ?? join(root, mac ? "build" : "build/linux", "tachyonvm-api")),
    bundledApi: !options.apiPath,
    kernel: resolve(options.kernelPath ?? join(root, mac ? ".assets" : ".assets/linux/" + arch, "Image")),
    initrd: resolve(options.initrdPath ?? join(imageDirectory(root), "guest.cpio")),
    vcpus: integer("vcpus", options.vcpus ?? 1, 1, 8),
    memoryMiB: integer("memoryMiB", options.memoryMiB ?? 512, 64, 512),
    bootTimeoutMs: integer("bootTimeoutMs", options.bootTimeoutMs ?? 30_000, 1, 300_000),
  };
}

function idleOptions(options: IdleOptions, saved?: IdleOptions) {
  if (options.timeoutMs !== undefined && options.timeout !== undefined)
    throw new TypeError("Pass either timeoutMs or timeout");
  if (options.timeoutMs === null || options.timeout === null || options.cleanupOnTimeout === null)
    throw new TypeError("Idle timeout and cleanupOnTimeout cannot be null");
  const timeoutMs = integer("timeoutMs", options.timeoutMs ?? options.timeout ?? saved?.timeoutMs ?? 0, 0, 2147483647);
  const cleanupOnTimeout = options.cleanupOnTimeout ?? saved?.cleanupOnTimeout ?? false;
  if (typeof cleanupOnTimeout !== "boolean") throw new TypeError("cleanupOnTimeout must be a boolean");
  return { timeoutMs, cleanupOnTimeout };
}

function checkpoint(directory: string, options: SandboxOptions) {
  const meta = JSON.parse(readFileSync(join(directory, "sdk.json"), "utf8"));
  if (meta?.version !== 1 || meta.arch !== process.arch || meta.platform !== process.platform ||
      !Number.isSafeInteger(meta.vcpus) || !Number.isSafeInteger(meta.memoryMiB)) {
    throw new Error("Incompatible TachyonVM SDK snapshot");
  }
  if ((options.vcpus !== undefined && options.vcpus !== meta.vcpus) ||
      (options.memoryMiB !== undefined && options.memoryMiB !== meta.memoryMiB)) {
    throw new Error("Snapshot CPU or RAM configuration does not match");
  }
  const root = resolve(options.rootDir ?? fileURLToPath(new URL("../../", import.meta.url)));
  return {
    ...options, timeout: undefined, ...idleOptions(options, meta),
    runtime: meta.nodeImage === undefined ? undefined : nodeImage(imageDirectory(root), meta.nodeImage),
    reseed: meta.reseed === true, binary: meta.binary === true,
    vcpus: meta.vcpus as number, memoryMiB: meta.memoryMiB as number,
  };
}

// Only running VMs are retained here. Paused sandboxes belong to the disk store.
const active = new Map<string, Sandbox>();

/** One local Linux sandbox. Its ID survives pause, idle shutdown and resume. */
export class Sandbox {
  readonly #requested: SandboxOptions;
  #options: LaunchOptions;
  #idle: ReturnType<typeof idleOptions>;
  #store = new Store();
  #vm?: Transport;
  #phase: SandboxState = "new";
  #tail: Promise<void> = Promise.resolve();
  #pending = 0;
  #timer?: NodeJS.Timeout;
  #abort?: Promise<void>;
  #timeoutError?: unknown;
  #bootSource?: "cold" | "template" | "snapshot";

  readonly commands = {
    run: (command: string, options?: RunOptions) => this.run(command, options),
  };
  readonly files = new Files(task => this.#enqueue(() => task(this.#requireRunning())));

  constructor(options: SandboxOptions = {}) {
    this.#requested = { ...options };
    this.#options = launchOptions(options);
    this.#idle = idleOptions(options);
  }

  get sandboxId(): string { return this.#store.id; }
  get id(): string { return this.sandboxId; }
  get state(): SandboxState { return this.#phase; }
  get bootSource() { return this.#bootSource; }
  get pid(): number | undefined { return this.#vm?.alive ? this.#vm.pid : undefined; }
  get lastTimeoutError(): unknown { return this.#timeoutError; }

  static async start(options?: SandboxOptions): Promise<Sandbox> {
    return new Sandbox(options).start();
  }

  static create(options?: SandboxOptions): Promise<Sandbox> {
    return Sandbox.start(options);
  }

  /** Prepare one clean boot checkpoint per host, build and VM size before serving requests. */
  static async prepare(options: SandboxOptions = {}): Promise<void> {
    const config = launchOptions(options);
    selectStockImage(config, options);
    await new BootTemplate(config).prepare();
  }

  /** Restore the same sandbox, potentially from a later Node.js process. */
  static async resume(sandboxId: string, options: SandboxOptions = {}): Promise<Sandbox> {
    const sandbox = new Sandbox(options);
    sandbox.#store = new Store(sandboxId);
    return sandbox.#begin(true);
  }

  /** Import an explicit checkpoint into a new, independently managed sandbox. */
  static async restore(directory: string, options: SandboxOptions = {}): Promise<Sandbox> {
    const dir = resolve(directory);
    const saved = checkpoint(dir, options);
    const sandbox = new Sandbox(saved);
    sandbox.#options.restore = dir;
    sandbox.#options.reseed = saved.reseed;
    sandbox.#options.binary = saved.binary;
    sandbox.#options.runtime = saved.runtime;
    return sandbox.start();
  }

  static async delete(sandboxId: string): Promise<void> {
    const store = new Store(sandboxId);
    const owner = active.get(store.path);
    if (owner) return owner.delete();
    store.acquire();
    try { await store.remove(); } finally { store.release(); }
  }

  #release(): void {
    if (active.get(this.#store.path) === this) active.delete(this.#store.path);
    this.#store.release();
  }

  #cancelTimer(): void {
    clearTimeout(this.#timer);
    this.#timer = undefined;
  }

  #armTimer(): void {
    this.#cancelTimer();
    if (!this.#vm || !this.#idle.timeoutMs || this.#pending || this.#abort) return;
    this.#timer = setTimeout(() => {
      this.#timer = undefined;
      const shutdown = this.#idle.cleanupOnTimeout ? this.delete() : this.stop();
      void shutdown.catch(error => {
        this.#timeoutError = error;
        // A failed checkpoint must not silently destroy the only live copy.
        this.#cancelTimer();
        process.emitWarning("TachyonVM idle shutdown failed. Inspect sandbox.lastTimeoutError.");
      });
    }, this.#idle.timeoutMs).unref();
  }

  // Count queued work as busy too. The idle clock starts after the last request,
  // including every chunk in a transfer, has completed or failed.
  #enqueue<T>(task: () => Promise<T>): Promise<T> {
    this.#cancelTimer();
    ++this.#pending;
    const result = this.#tail.then(task).finally(() => {
      --this.#pending;
      if (!this.#pending && !this.#abort) {
        if (this.#vm && !this.#vm.alive) this.#disconnected();
        this.#armTimer();
      }
    });
    this.#tail = result.then(() => {}, () => {});
    return result;
  }

  #disconnected(): void {
    this.#cancelTimer();
    this.#vm = undefined;
    this.#phase = "stopped";
    this.#release();
  }

  #requireRunning(): Transport {
    if (this.#phase !== "running" || !this.#vm || this.#abort)
      throw new Error("Sandbox is " + this.state + ", expected running");
    return this.#vm;
  }

  async start(options?: IdleOptions): Promise<this> {
    if (this.state !== "new") throw new Error("Sandbox has already been started or stopped");
    if (options) this.#idle = idleOptions(options, this.#idle);
    return this.#begin(false);
  }

  #claim(): void {
    this.#store.acquire();
    active.set(this.#store.path, this);
    this.#phase = "starting";
  }

  #begin(resume: boolean): Promise<this> {
    // Reserve the ID before the first await so delete(id) can cancel a pending boot.
    this.#claim();
    return this.#enqueue(async () => {
      await this.#boot(resume, this.#requested);
      return this;
    });
  }

  async #boot(resume: boolean, overrides: SandboxOptions): Promise<void> {
    try {
      if (this.#abort) throw new Error("Sandbox stopped during startup");
      this.#bootSource = "snapshot";
      let prepare: BootTemplate | undefined;
      if (!resume && !this.#options.restore) {
        selectStockImage(this.#options, overrides);
        const archive = statSync(this.#options.initrd);
        if (archive.size > this.#options.memoryMiB * 524288)
          throw new RangeError("Guest image exceeds half of memoryMiB. Increase guest RAM or use a smaller image.");
        this.#bootSource = "cold";
        const { bootMode = "auto", apiPath, kernelPath, initrdPath } = overrides;
        if (bootMode === "template" || (bootMode === "auto" && !apiPath && !kernelPath && !initrdPath)) {
          const template = new BootTemplate(this.#options);
          if (template.ready()) {
            this.#options.restore = template.path;
            this.#options.reseed = true;
            this.#options.binary = template.binary;
            this.#bootSource = "template";
          } else if (bootMode === "template") {
            throw new Error("No matching boot template. Run Sandbox.prepare() first.");
          } else prepare = template;
        }
      }
      if (this.#abort) throw new Error("Sandbox stopped during startup");
      if (resume) {
        const dir = this.#store.current();
        const options = checkpoint(dir, overrides);
        this.#options = { ...launchOptions(options), restore: dir, reseed: options.reseed,
          binary: options.binary, runtime: options.runtime };
        this.#idle = idleOptions(options);
      }
      const vm = await Transport.start(this.#options, child => { this.#vm = child; });
      if (this.#abort) {
        await vm.stop();
        throw new Error("Sandbox stopped during startup");
      }
      this.#timeoutError = undefined;
      this.#phase = "running";
      // A separate clean guest builds the template. The caller can already
      // run commands, pause or delete this VM without waiting for that save.
      if (prepare && vm.canReseed) prepare.inBackground();
      void vm.closed.then(() => {
        if (this.#vm === vm && !this.#pending && !this.#abort) this.#disconnected();
      });
    } catch (error) {
      await this.#vm?.stop();
      if (!this.#abort) this.#disconnected();
      if ((error as NodeJS.ErrnoException).code === "ENOENT" && !resume)
        throw new Error("Missing TachyonVM assets. Run make sdk in the checkout or set rootDir.", { cause: error });
      throw error;
    }
  }

  run(command: string, { cwd = "/tmp", env = {}, timeoutMs = 30_000 }: RunOptions = {}): Promise<CommandResult> {
    return this.#enqueue(async () => {
      const vm = this.#requireRunning();
      if (typeof command !== "string" || !command.trim() || command.includes("\0"))
        throw new TypeError("Expected a nonempty Bash command without NULs");
      integer("timeoutMs", timeoutMs, 1, 300_000);
      if (!env || typeof env !== "object" || Array.isArray(env)) throw new TypeError("Invalid env");
      const vars: Record<string, string> = Object.create(null);
      for (const [key, value] of Object.entries(env)) {
        if (!/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(key) || typeof value !== "string" || value.includes("\0"))
          throw new TypeError("Invalid environment variable");
        vars[key] = value;
      }
      return vm.rpc<CommandResult>({
        op: "run", command, cwd: guestPath(cwd), env: vars, timeoutMs,
      }, timeoutMs + 15_000);
    });
  }

  #metadata() {
    const { vcpus, memoryMiB } = this.#options;
    return { version: 1, platform: process.platform, arch: process.arch, vcpus, memoryMiB,
      reseed: this.#vm?.canReseed === true, ...this.#idle };
  }

  async #suspend(target: "paused" | "stopped"): Promise<void> {
    const held = this.#phase === "paused" && this.#vm?.alive;
    const vm = held ? this.#vm! : this.#requireRunning();
    this.#phase = "stopping";
    let paused = false;
    try {
      if (!held) await vm.pause();
      paused = true;
      await this.#store.save(dir => vm.save(dir, this.#metadata()));
    } catch (error) {
      if (!this.#abort && vm.alive) {
        if (paused && !held) await vm.resume();
        this.#phase = held ? "paused" : "running";
      }
      throw error;
    }
    await vm.stop();
    this.#vm = undefined;
    if (!this.#abort) {
      this.#release();
      this.#phase = target;
    }
  }

  /** Durable by default. Memory mode keeps the same paused VMM and its RAM. */
  pause({ mode = "disk" }: { mode?: "disk" | "memory" } = {}): Promise<void> {
    return this.#enqueue(async () => {
      if (mode === "disk") return this.#suspend("paused");
      if (mode !== "memory") throw new TypeError("Unknown pause mode");
      await this.#requireRunning().pause();
      this.#phase = "paused";
    });
  }

  resume(): Promise<void> {
    return this.#enqueue(async () => {
      if (this.#phase !== "paused" && this.#phase !== "stopped")
        throw new Error("Sandbox is " + this.state + ", expected paused or stopped");
      if (this.#vm?.alive) {
        await this.#vm.resume();
        this.#phase = "running";
        return;
      }
      this.#claim();
      // An instance must respect the policy saved by the latest owner.
      await this.#boot(true, { ...this.#requested, timeout: undefined, timeoutMs: undefined, cleanupOnTimeout: undefined });
    });
  }

  /** Save a separate checkpoint without changing this sandbox's lifecycle. */
  snapshot(directory: string): Promise<void> {
    return this.#enqueue(async () => {
      const dir = resolve(directory);
      if (this.#phase === "paused") {
        if (this.#vm?.alive) return this.#vm.save(dir, this.#metadata());
        this.#store.acquire();
        try { await this.#store.exportTo(dir); } finally { this.#store.release(); }
        return;
      }
      const vm = this.#requireRunning();
      await vm.pause();
      try {
        await vm.save(dir, this.#metadata());
      } finally {
        if (vm.alive) await vm.resume();
      }
    });
  }

  /** Drain pending work and retain a resumable checkpoint. Cancel an unfinished boot. */
  stop(): Promise<void> {
    if (this.#abort) return this.#abort;
    if (this.#phase === "starting") return this.kill();
    return this.#enqueue(async () => {
      if (this.#abort || this.#phase === "deleted") return;
      if (this.#phase === "running" || (this.#phase === "paused" && this.#vm)) await this.#suspend("stopped");
      else this.#phase = "stopped";
    });
  }

  /** Immediately interrupt work, retaining only the last completed checkpoint. */
  kill(): Promise<void> {
    if (this.#abort) return this.#abort;
    if (this.#phase === "deleted") return Promise.resolve();
    return this.#interrupt(false);
  }

  /** Permanently remove this ID and its managed state. Explicit exports are independent. */
  async delete(): Promise<void> {
    if (this.#abort) await this.#abort;
    if (this.#phase === "deleted") return;
    const owner = active.get(this.#store.path);
    if (owner && owner !== this) {
      await owner.delete();
      this.#phase = "deleted";
      return;
    }
    return this.#interrupt(true);
  }

  #interrupt(remove: boolean): Promise<void> {
    this.#cancelTimer();
    this.#phase = "stopping";
    this.#abort = this.#terminate(remove).finally(() => { this.#abort = undefined; });
    return this.#abort;
  }

  async #terminate(remove: boolean): Promise<void> {
    try {
      await this.#vm?.stop();
      await this.#tail;
      this.#vm = undefined;
      if (remove) {
        if (active.get(this.#store.path) !== this) this.#store.acquire();
        await this.#store.remove();
      }
      this.#phase = remove ? "deleted" : "stopped";
    } finally {
      if (this.#phase === "stopping") this.#phase = "stopped";
      this.#release();
    }
  }

  [Symbol.asyncDispose](): Promise<void> { return this.stop(); }
}

export const start = Sandbox.start;
