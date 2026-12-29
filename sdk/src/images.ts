import { lstatSync, readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import type { LaunchOptions } from "./transport.js";

export interface RuntimeImage {
  path: string;
  digest: string;
  id: string;
}

export function imageDirectory(root: string): string {
  return join(root, "build", "sdk", process.arch === "arm64" ? "aarch64" : "x86_64");
}

export function guestArchive(root: string, image: string): string {
  if (typeof image !== "string" || !/^[a-zA-Z0-9][a-zA-Z0-9_-]{0,63}$/.test(image))
    throw new TypeError("Invalid image name. Use initrdPath for a local initramfs.");
  return join(imageDirectory(root), "images", image, "guest.cpio");
}

// A checkpoint selects a digest in the trusted build directory, never a
// path or a device ID. Preserve the binding of pre-profile checkpoints.
function medium(directory: string, digest: unknown, legacy = false): RuntimeImage {
  if (typeof digest !== "string" || !/^[a-f0-9]{64}$/.test(digest))
    throw new Error("Invalid SDK runtime image identifier");
  const path = join(directory, (legacy ? "node-" : "runtime-") + digest + ".ext4");
  const file = lstatSync(path, { throwIfNoEntry: false });
  const alignment = 2 * 1024 ** 2;
  if (!file?.isFile() || !file.size || file.size % alignment || file.size > 2 * 1024 ** 3 ||
      (legacy && file.size !== 128 * 1024 ** 2) || (file.mode & 0o222))
    throw new Error("Missing or unsafe read-only SDK runtime image: " + digest);
  return { path, digest, id: legacy ? "sdknode" : "runtime" };
}

export function checkpointImage(root: string, meta: { runtimeImage?: unknown; nodeImage?: unknown }) {
  if (meta.nodeImage !== undefined) {
    if (meta.runtimeImage !== undefined) throw new Error("Conflicting SDK runtime images");
    return medium(imageDirectory(root), meta.nodeImage, true);
  }
  if (meta.runtimeImage !== undefined) return medium(imageDirectory(root), meta.runtimeImage);
}

export function imageMetadata(runtime?: RuntimeImage) {
  if (!runtime) return {};
  return runtime.id === "sdknode" ? { nodeImage: runtime.digest } : { runtimeImage: runtime.digest };
}

export function selectStockImage(config: LaunchOptions, options: {
  apiPath?: string; kernelPath?: string; initrdPath?: string;
}): void {
  if (options.kernelPath || options.initrdPath || options.apiPath) return;
  const profile = dirname(config.initrd);
  const directory = dirname(dirname(profile));
  const manifest = join(profile, "runtime.sha256");
  const file = lstatSync(manifest, { throwIfNoEntry: false });
  if (file) {
    if (!file.isFile() || file.size !== 65) throw new Error("Invalid SDK runtime manifest");
    const entry = readFileSync(manifest, "utf8");
    if (!entry.endsWith("\n")) throw new Error("Invalid SDK runtime manifest");
    config.runtime = medium(directory, entry.slice(0, -1));
    config.initrd = join(profile, "boot.cpio");
  }
  if (process.platform === "linux" && process.arch === "x64") {
    // Never select a uniprocessor image for a multi-vCPU guest.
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
