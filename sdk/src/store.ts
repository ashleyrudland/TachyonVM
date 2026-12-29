import { randomUUID } from "node:crypto";
import {
  constants, lstatSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, renameSync,
  rmSync, rmdirSync, unlinkSync, writeFileSync,
} from "node:fs";
import { copyFile, mkdir, rm, writeFile } from "node:fs/promises";
import { homedir } from "node:os";
import { join, resolve } from "node:path";

const UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;

function validId(id: string): string {
  if (typeof id !== "string" || !UUID.test(id)) throw new TypeError("Invalid sandbox ID");
  return id;
}

export function checkPrivateDirectory(path: string) {
  const info = lstatSync(path);
  if (!info.isDirectory() || info.uid !== process.getuid!() || (info.mode & 0o077) !== 0)
    throw new Error("Sandbox storage must be a private directory owned by the current user");
}

function privateDirectory(path: string, createParents = true) {
  try { mkdirSync(path, { recursive: createParents, mode: 0o700 }); }
  catch (error) { if (code(error) !== "EEXIST") throw error; }
  checkPrivateDirectory(path);
}

export function storageRoot(): string {
  return resolve(process.env.TACHYONVM_HOME || join(homedir(), ".tachyonvm"));
}

// Do not publish a checkpoint or clean its staging directory while an
// independent file write is still running, even when its sibling fails.
export async function saveTogether(...writes: Promise<unknown>[]): Promise<void> {
  for (const result of await Promise.allSettled(writes)) {
    if (result.status === "rejected") throw result.reason;
  }
}

function code(error: unknown): string | undefined {
  return (error as NodeJS.ErrnoException).code;
}

// Publish a nonempty directory atomically. A competing rename cannot replace
// it. Only remove a dead owner's unique marker, never a successor's marker.
export function tryLock(root: string, id: string, createParents = true): (() => void) | undefined {
  privateDirectory(root, createParents);
  const dest = join(root, "." + id + ".lock");
  const candidate = mkdtempSync(join(root, ".claim-"));
  const token = process.pid + "-" + randomUUID();
  try {
    writeFileSync(join(candidate, token), "", { mode: 0o600 });
    for (let i = 0; i < 4; ++i) {
      try {
        renameSync(candidate, dest);
        return () => {
          unlinkSync(join(dest, token));
          try { rmdirSync(dest); }
          catch (err) { if (!["ENOENT", "ENOTEMPTY", "EEXIST"].includes(code(err) ?? "")) throw err; }
        };
      } catch (err) {
        if (!["ENOTEMPTY", "EEXIST"].includes(code(err) ?? "")) throw err;
      }
      try {
        if (!lstatSync(dest).isDirectory()) throw new Error("Invalid sandbox lock");
        const [owner] = readdirSync(dest);
        if (!owner) continue;
        const dash = owner.indexOf("-");
        const pid = Number(owner.slice(0, dash));
        if (dash <= 0 || !Number.isSafeInteger(pid) || pid <= 0 || !UUID.test(owner.slice(dash + 1)))
          throw new Error("Invalid sandbox lock owner");
        try {
          process.kill(pid, 0);
          break;
        } catch (err) {
          if (code(err) !== "ESRCH") throw err;
        }
        unlinkSync(join(dest, owner));
      } catch (err) {
        if (code(err) !== "ENOENT") throw err;
      }
    }
    return undefined;
  } finally {
    rmSync(candidate, { recursive: true, force: true });
  }
}

export class Store {
  readonly path: string;
  readonly #root: string;
  #unlock?: () => void;

  constructor(readonly id: string = randomUUID()) {
    this.#root = join(storageRoot(), "sandboxes");
    this.path = join(this.#root, validId(id));
  }

  acquire(): void {
    if (this.#unlock) throw new Error("Sandbox is already running or in use");
    this.#unlock = tryLock(this.#root, this.id);
    if (!this.#unlock) throw new Error("Sandbox is already running or in use");
  }

  release(): void {
    this.#unlock?.();
    this.#unlock = undefined;
  }

  current(): string {
    try {
      if (!lstatSync(this.path).isDirectory()) throw new Error("Invalid sandbox directory");
      const gen = validId(readFileSync(join(this.path, "current"), "utf8"));
      const dir = join(this.path, gen);
      if (!lstatSync(dir).isDirectory()) throw new Error("Invalid sandbox checkpoint");
      return dir;
    } catch (error) {
      if (code(error) === "ENOENT") throw new Error("Sandbox not found or has no saved state");
      throw error;
    }
  }

  // The old generation remains usable if saving or publishing the next fails.
  async save(write: (directory: string) => Promise<void>): Promise<void> {
    privateDirectory(this.path);
    const generation = randomUUID();
    const dir = join(this.path, generation);
    const pointer = join(this.path, "." + generation);
    try {
      await saveTogether(write(dir),
        writeFile(pointer, generation, { mode: 0o600, flag: "wx", flush: true }));
      renameSync(pointer, join(this.path, "current"));
    } catch (error) {
      rmSync(pointer, { force: true });
      await rm(dir, { recursive: true, force: true });
      throw error;
    }
    for (const old of readdirSync(this.path)) {
      if (old !== generation && UUID.test(old)) await rm(join(this.path, old), { recursive: true, force: true });
    }
  }

  async exportTo(directory: string): Promise<void> {
    const source = this.current();
    await mkdir(directory, { mode: 0o700 });
    try {
      for (const file of ["state", "memory", "sdk.json"]) {
        await copyFile(join(source, file), join(directory, file), constants.COPYFILE_FICLONE | constants.COPYFILE_EXCL);
      }
    } catch (error) {
      await rm(directory, { recursive: true, force: true });
      throw error;
    }
  }

  async remove(): Promise<void> {
    if (!this.#unlock) throw new Error("Sandbox deletion requires exclusive ownership");
    await rm(this.path, { recursive: true, force: true });
  }
}
