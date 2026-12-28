import { constants } from "node:fs";
import { open, writeFile } from "node:fs/promises";
import type { Transport } from "./transport.js";

export type HostFile = { host: string };
export type FileType = "file" | "directory" | "symlink" | "other";
export type FileInfo = { type: FileType; size: number };
export type DirectoryEntry = { type: FileType; name: string };
type Execute = <T>(task: (vm: Transport) => Promise<T>) => Promise<T>;
const MAX_BYTES = 8 * 1024 * 1024;
const FILE_TIMEOUT = 15_000;
// A base64-encoded write, path and JSON header must fit a 4096-byte UART request.
const WRITE_SIZE = 2048;
const READ_SIZE = 16384;

export function guestPath(path: string): string {
  if (typeof path !== "string" || !path.startsWith("/") || path.includes("\0") ||
      path.split("/").includes("..") || Buffer.byteLength(JSON.stringify(path)) > 1024) {
    throw new TypeError("Expected an absolute Linux guest path without '..' (1024 encoded bytes max)");
  }
  return path;
}

function hostPath(file: HostFile): string {
  if (!file || typeof file.host !== "string" || !file.host || file.host.includes("\0")) {
    throw new TypeError("Use { host: localPath } to select a host file");
  }
  return file.host;
}

function checkSize(size: number) {
  if (size > MAX_BYTES) throw new RangeError("File transfers are limited to 8 MiB");
}

async function loadLocal(path: string): Promise<Buffer> {
  const file = await open(path, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
  try {
    const stat = await file.stat();
    if (!stat.isFile()) throw new TypeError("Upload source must be a regular file");
    checkSize(stat.size);
    const data = Buffer.alloc(stat.size);
    let offset = 0;
    while (offset < data.length) {
      const { bytesRead } = await file.read(data, offset, data.length - offset, offset);
      if (!bytesRead) throw new Error("Host file changed during upload");
      offset += bytesRead;
    }
    return data;
  } finally {
    await file.close();
  }
}

async function put(vm: Transport, path: string, data: Uint8Array): Promise<void> {
  checkSize(data.length);
  const bytes = Buffer.from(data.buffer, data.byteOffset, data.byteLength);
  let offset = 0;
  // Even an empty write must create or truncate the destination.
  do {
    const chunk = bytes.subarray(offset, offset + WRITE_SIZE);
    const reply = await vm.rpc<{ written: number }>({
      op: "write", path, offset, data: chunk.toString("base64"),
    }, FILE_TIMEOUT);
    if (reply.written !== chunk.length) throw new Error("Incomplete guest file write");
    offset += chunk.length;
  } while (offset < bytes.length);
}

async function get(vm: Transport, path: string): Promise<Buffer> {
  const chunks: Buffer[] = [];
  let offset = 0;
  for (;;) {
    const { data, eof } = await vm.rpc<{ data: string; eof: boolean }>({
      op: "read", path, offset, length: READ_SIZE,
    }, FILE_TIMEOUT);
    if (typeof data !== "string") throw new Error("Invalid guest file data");
    const chunk = Buffer.from(data, "base64");
    if (typeof eof !== "boolean" || chunk.length > READ_SIZE || (!chunk.length && !eof) ||
        chunk.toString("base64") !== data) throw new Error("Invalid guest file chunk");
    chunks.push(chunk);
    offset += chunk.length;
    checkSize(offset);
    if (eof) return Buffer.concat(chunks, offset);
  }
}

export class Files {
  constructor(private readonly execute: Execute) {}

  read(path: string, options?: { format?: "text" }): Promise<string>;
  read(path: string, options: { format: "bytes" }): Promise<Uint8Array>;
  read(path: string, options: { format?: "text" | "bytes" } = {}): Promise<string | Uint8Array> {
    return this.execute(async vm => {
      const data = await get(vm, guestPath(path));
      return options.format === "bytes" ? data : data.toString("utf8");
    });
  }

  write(path: string, data: string | Uint8Array): Promise<void> {
    return this.execute(async vm => {
      if (typeof data !== "string" && !(data instanceof Uint8Array)) {
        throw new TypeError("Expected a string or Uint8Array");
      }
      checkSize(typeof data === "string" ? Buffer.byteLength(data) : data.byteLength);
      await put(vm, guestPath(path), typeof data === "string" ? Buffer.from(data) : data);
    });
  }

  /** Strings are always guest paths. Only an explicit { host } can cross the VM boundary. */
  copy(from: string, to: string | HostFile): Promise<void>;
  copy(from: HostFile, to: string): Promise<void>;
  copy(from: string | HostFile, to: string | HostFile): Promise<void> {
    return this.execute(async vm => {
      if (typeof from === "string" && typeof to === "string") {
        await vm.rpc({ op: "copy", from: guestPath(from), to: guestPath(to) }, FILE_TIMEOUT);
      } else if (typeof to === "string" && typeof from !== "string") {
        await put(vm, guestPath(to), await loadLocal(hostPath(from)));
      } else if (typeof from === "string" && typeof to !== "string") {
        await writeFile(hostPath(to), await get(vm, guestPath(from)), { flag: "wx", mode: 0o600 });
      } else {
        throw new TypeError("At least one copy endpoint must be a guest path");
      }
    });
  }

  list(path: string): Promise<DirectoryEntry[]> {
    return this.execute(vm => vm.rpc({ op: "list", path: guestPath(path) }, FILE_TIMEOUT));
  }

  stat(path: string): Promise<FileInfo> {
    return this.execute(vm => vm.rpc({ op: "stat", path: guestPath(path) }, FILE_TIMEOUT));
  }

  mkdir(path: string): Promise<void> {
    return this.execute(async vm => { await vm.rpc({ op: "mkdir", path: guestPath(path) }, FILE_TIMEOUT); });
  }

  remove(path: string): Promise<void> {
    return this.execute(async vm => { await vm.rpc({ op: "remove", path: guestPath(path) }, FILE_TIMEOUT); });
  }
}
