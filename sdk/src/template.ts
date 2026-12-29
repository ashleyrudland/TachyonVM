import { createHash } from "node:crypto";
import { existsSync, lstatSync, mkdtempSync, readFileSync, renameSync, rmSync, statSync } from "node:fs";
import { constants, release, setPriority } from "node:os";
import { dirname, join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { checkPrivateDirectory, storageRoot, tryLock } from "./store.js";
import { Transport, type LaunchOptions } from "./transport.js";

// A burst of cache misses shares one builder per key. Limit automatic
// preparation to one extra VM per controller, even for different sizes.
const builders = new Map<string, Promise<void>>();
let background = Promise.resolve();

// Fingerprint local build inputs without reading hundreds of MiB on every
// start. A replacement or in-place change invalidates the prepared guest.
function fingerprint(options: LaunchOptions): string {
  const { api, kernel, initrd, vcpus, memoryMiB } = options;
  const inputs = [api, api + "-worker", kernel, initrd];
  if (options.runtime) inputs.push(options.runtime.path);
  if (process.platform === "darwin") inputs.push(join(dirname(api), "rv-store-api"));
  const hash = createHash("sha256");
  hash.update(JSON.stringify(["sdk-template-v3", process.platform, process.arch, release(), vcpus, memoryMiB]));
  for (const path of inputs) {
    const file = statSync(path, { bigint: true });
    if (!file.isFile()) throw new Error("Expected a regular SDK build input");
    hash.update(JSON.stringify([path, ...[file.dev, file.ino, file.size, file.mtimeNs, file.ctimeNs].map(String)]));
  }
  return hash.digest("hex");
}

/** A pristine, user-private boot checkpoint. No sandbox IDs or command data enter the template. */
export class BootTemplate {
  readonly path: string;
  binary = false;
  readonly #root: string;
  readonly #key: string;

  static storeExists(): boolean {
    return !!lstatSync(join(storageRoot(), "templates"), { throwIfNoEntry: false });
  }

  constructor(private readonly options: LaunchOptions) {
    this.#root = join(storageRoot(), "templates");
    this.#key = fingerprint(options);
    this.path = join(this.#root, this.#key);
  }

  ready(): boolean {
    const dir = lstatSync(this.path, { throwIfNoEntry: false });
    if (!dir) return false;
    checkPrivateDirectory(this.#root);
    if (!dir.isDirectory() || dir.uid !== process.getuid!() || (dir.mode & 0o077))
      throw new Error("Unsafe SDK template directory");
    for (const name of ["state", "memory", "sdk.json"]) {
      const file = lstatSync(join(this.path, name));
      if (!file.isFile() || !file.size || file.uid !== process.getuid!() || (file.mode & 0o077))
        throw new Error("Invalid SDK template file");
    }
    const meta = JSON.parse(readFileSync(join(this.path, "sdk.json"), "utf8"));
    if (meta.template !== this.#key || meta.reseed !== true || meta.version !== 1 ||
        meta.runtimeImage !== this.options.runtime?.digest || meta.nodeImage !== undefined)
      throw new Error("Incompatible SDK boot template");
    this.binary = meta.binary === true;
    return true;
  }

  prepare(): Promise<void> {
    return builders.get(this.path) ?? this.#schedule(false);
  }

  inBackground(): void {
    if (builders.has(this.path)) return;
    background = this.#schedule(true).catch(() => {
      // This is an optimization. Explicit prepare() still surfaces the
      // underlying error, and the next cache miss can retry the build.
      if (existsSync(dirname(this.#root)))
        process.emitWarning("TachyonVM template preparation failed. Run Sandbox.prepare() for details.");
    });
  }

  #schedule(automatic: boolean): Promise<void> {
    // Leave the first few requests free of process launch and disk work.
    const start = automatic ? background.then(() => delay(50)) : Promise.resolve();
    const job = start.then(() => this.#build(automatic)).finally(() => builders.delete(this.path));
    builders.set(this.path, job);
    return job;
  }

  async #build(automatic: boolean): Promise<void> {
    // A different controller can be publishing the same template. Wait
    // only in the builder, with a bounded budget for boot, pause and save.
    const deadline = performance.now() + this.options.bootTimeoutMs + 60_000;
    while (!this.ready()) {
      // Automatic builds may outlive a disposable SDK store. Never
      // recreate its parent directory after the caller removes it.
      const unlock = tryLock(this.#root, this.#key, !automatic);
      if (!unlock) {
        if (performance.now() > deadline) throw new Error("Timed out waiting for the SDK template");
        await delay(100);
        continue;
      }
      try {
        if (this.ready()) return;
        // Boot from the configured image only, never from a tenant's
        // checkpoint. This transport has no sandbox ID or user-facing API.
        const vm = await Transport.start(this.options, child => {
          if (!automatic) return;
          try { setPriority(child.pid, constants.priority.PRIORITY_BELOW_NORMAL); }
          catch { /* Priority hints are optional. */ }
        });
        try {
          await vm.pause();
          await this.#capture(vm);
        } finally {
          await vm.stop();
        }
        return;
      } finally {
        unlock();
      }
    }
  }

  async #capture(vm: Transport): Promise<void> {
    if (!vm.canReseed) throw new Error("Rebuild the SDK image with make sdk-image before preparing a template");
    const temp = mkdtempSync(join(this.#root, ".prepare-"));
    const dir = join(temp, "image");
    try {
      const { memoryMiB, vcpus } = this.options;
      await vm.save(dir, {
        version: 1, template: this.#key, platform: process.platform, arch: process.arch,
        memoryMiB, vcpus, reseed: true,
      });
      if (fingerprint(this.options) !== this.#key) throw new Error("SDK build changed during preparation");
      try {
        renameSync(dir, this.path);
      } catch (err) {
        // Another process may have atomically published the same pristine template.
        if (!["EEXIST", "ENOTEMPTY"].includes((err as NodeJS.ErrnoException).code ?? "") || !this.ready())
          throw err;
      }
    } finally {
      rmSync(temp, { recursive: true, force: true });
    }
  }
}
