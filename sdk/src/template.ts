import { createHash } from "node:crypto";
import { lstatSync, mkdtempSync, readFileSync, renameSync, rmSync, statSync } from "node:fs";
import { release } from "node:os";
import { dirname, join } from "node:path";
import { privateDirectory, storageRoot } from "./store.js";
import type { LaunchOptions, Transport } from "./transport.js";

// Fingerprint local build inputs without reading hundreds of MiB on every
// start. A replacement or in-place change invalidates the prepared guest.
function fingerprint(options: LaunchOptions): string {
  const { api, kernel, initrd, vcpus, memoryMiB } = options;
  const inputs = [api, api + "-worker", kernel, initrd];
  if (process.platform === "darwin") inputs.push(join(dirname(api), "rv-store-api"));
  const hash = createHash("sha256");
  hash.update(JSON.stringify(["sdk-template-v2", process.platform, process.arch, release(), vcpus, memoryMiB]));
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

  constructor(private readonly options: LaunchOptions) {
    this.#root = join(storageRoot(), "templates");
    this.#key = fingerprint(options);
    this.path = join(this.#root, this.#key);
  }

  ready(): boolean {
    const dir = lstatSync(this.path, { throwIfNoEntry: false });
    if (!dir) return false;
    privateDirectory(this.#root);
    if (!dir.isDirectory() || dir.uid !== process.getuid!() || (dir.mode & 0o077))
      throw new Error("Unsafe SDK template directory");
    for (const name of ["state", "memory", "sdk.json"]) {
      const file = lstatSync(join(this.path, name));
      if (!file.isFile() || !file.size || file.uid !== process.getuid!() || (file.mode & 0o077))
        throw new Error("Invalid SDK template file");
    }
    const meta = JSON.parse(readFileSync(join(this.path, "sdk.json"), "utf8"));
    if (meta.template !== this.#key || meta.reseed !== true || meta.version !== 1)
      throw new Error("Incompatible SDK boot template");
    this.binary = meta.binary === true;
    return true;
  }

  async capture(vm: Transport): Promise<void> {
    if (!vm.canReseed) throw new Error("Rebuild the SDK image with make sdk-image before preparing a template");
    privateDirectory(this.#root);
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
