import { lstatSync, statSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { Transport, type LaunchOptions } from "./transport.js";

export interface MachineOptions {
  /** Built checkout, used to locate the monitor and default kernel. */
  rootDir?: string;
  apiPath?: string;
  kernelPath?: string;
  initrdPath?: string;
  vcpus?: number;
  memoryMiB?: number;
  bootTimeoutMs?: number;
}

export interface VirtualMachineOptions extends MachineOptions {
  /** Direct Linux boot uses an architecture-matched kernel. */
  kernelPath: string;
  /** Optional raw, unpartitioned filesystem exposed read-only as /dev/vda. */
  rootfsPath?: string;
  /** Kernel command line. The monitor supplies root=/dev/vda ro for a disk. */
  bootArgs?: string;
}

export function integer(name: string, value: number, min: number, max: number): number {
  if (!Number.isSafeInteger(value) || value < min || value > max)
    throw new RangeError(name + " must be an integer from " + min + " to " + max);
  return value;
}

export function checkout(options: MachineOptions): string {
  return resolve(options.rootDir ?? fileURLToPath(new URL("../../", import.meta.url)));
}

export function machineOptions(options: MachineOptions): LaunchOptions {
  const mac = process.platform === "darwin" && process.arch === "arm64";
  if (!mac && !(process.platform === "linux" && ["x64", "arm64"].includes(process.arch))) {
    throw new Error("TachyonVM requires Apple silicon or a Linux x86-64/ARM64 KVM host");
  }
  const arch = process.arch === "arm64" ? "aarch64" : "x86_64";
  const root = checkout(options);
  return {
    api: resolve(options.apiPath ?? join(root, mac ? "build" : "build/linux", "tachyonvm-api")),
    bundledApi: options.apiPath === undefined,
    kernel: resolve(options.kernelPath ?? join(root, mac ? ".assets" : ".assets/linux/" + arch, "Image")),
    initrd: options.initrdPath === undefined ? "" : resolve(options.initrdPath),
    vcpus: integer("vcpus", options.vcpus ?? 1, 1, 8),
    memoryMiB: integer("memoryMiB", options.memoryMiB ?? 512, 64, 512),
    bootTimeoutMs: integer("bootTimeoutMs", options.bootTimeoutMs ?? 30_000, 1, 300_000),
  };
}

/** Direct Linux boot with raw serial I/O. No SDK guest protocol or template required. */
export class VirtualMachine {
  private control = Promise.resolve();
  private constructor(private readonly monitor: Transport) {}

  /** Resolves when the monitor starts execution. Read the console for guest readiness. */
  static async start(options: VirtualMachineOptions): Promise<VirtualMachine> {
    if (!options?.kernelPath) throw new TypeError("Direct boot requires kernelPath");
    const config = machineOptions(options);
    for (const path of [config.kernel, config.initrd]) {
      if (!path) continue;
      const file = statSync(path);
      if (!file.isFile() || !file.size) throw new Error("Expected a nonempty Linux boot file");
    }
    const bootArgs = options.bootArgs ?? "console=ttyS0 reboot=k panic=1";
    if (typeof bootArgs !== "string" || bootArgs.includes("\0") || Buffer.byteLength(bootArgs) >= 2048)
      throw new TypeError("Invalid Linux bootArgs");
    const rootfs = options.rootfsPath === undefined ? undefined : resolve(options.rootfsPath);
    if (rootfs) {
      const file = lstatSync(rootfs);
      if (!file.isFile() || !file.size || file.size % 512)
        throw new Error("Expected a raw root filesystem in 512-byte sectors");
    }
    const monitor = await Transport.start({ ...config, direct: { bootArgs, rootfs } });
    return new VirtualMachine(monitor);
  }

  get pid() { return this.monitor.pid; }
  get stdin() { return this.monitor.stdin; }
  get stdout() { return this.monitor.stdout; }
  get closed() { return this.monitor.closed; }
  // The monitor has a single control stream. Await each acknowledgement
  // before sending another request, even if callers overlap transitions.
  private transition(state: "pause" | "resume"): Promise<void> {
    const operation = this.control.then(() => this.monitor[state]());
    this.control = operation.catch(() => {});
    return operation;
  }
  pause(): Promise<void> { return this.transition("pause"); }
  resume(): Promise<void> { return this.transition("resume"); }
  stop(): Promise<void> { return this.monitor.stop(); }
  [Symbol.asyncDispose](): Promise<void> { return this.stop(); }
}
