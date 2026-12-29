// Binary SDK guest protocol v2. The transport admits only one outstanding RPC,
// so the low byte of the sequence number is sufficient on the wire.
type Message = Record<string, unknown>;

// Linux x86-64 and arm64 use the asm-generic errno numbers and signal ABI.
// Reading host libc constants here would mislabel failures on macOS.
const errnoNames = [
  "- EPERM ENOENT ESRCH EINTR EIO ENXIO E2BIG ENOEXEC EBADF",
  "ECHILD EAGAIN ENOMEM EACCES EFAULT ENOTBLK EBUSY EEXIST EXDEV ENODEV",
  "ENOTDIR EISDIR EINVAL ENFILE EMFILE ENOTTY ETXTBSY EFBIG ENOSPC ESPIPE",
  "EROFS EMLINK EPIPE EDOM ERANGE EDEADLK ENAMETOOLONG ENOLCK ENOSYS ENOTEMPTY",
  "ELOOP - ENOMSG EIDRM ECHRNG EL2NSYNC EL3HLT EL3RST ELNRNG EUNATCH",
  "ENOCSI EL2HLT EBADE EBADR EXFULL ENOANO EBADRQC EBADSLT - EBFONT",
  "ENOSTR ENODATA ETIME ENOSR ENONET ENOPKG EREMOTE ENOLINK EADV ESRMNT",
  "ECOMM EPROTO EMULTIHOP EDOTDOT EBADMSG EOVERFLOW ENOTUNIQ EBADFD EREMCHG ELIBACC",
  "ELIBBAD ELIBSCN ELIBMAX ELIBEXEC EILSEQ ERESTART ESTRPIPE EUSERS ENOTSOCK EDESTADDRREQ",
  "EMSGSIZE EPROTOTYPE ENOPROTOOPT EPROTONOSUPPORT ESOCKTNOSUPPORT EOPNOTSUPP EPFNOSUPPORT EAFNOSUPPORT EADDRINUSE EADDRNOTAVAIL",
  "ENETDOWN ENETUNREACH ENETRESET ECONNABORTED ECONNRESET ENOBUFS EISCONN ENOTCONN ESHUTDOWN ETOOMANYREFS",
  "ETIMEDOUT ECONNREFUSED EHOSTDOWN EHOSTUNREACH EALREADY EINPROGRESS ESTALE EUCLEAN ENOTNAM ENAVAIL",
  "EISNAM EREMOTEIO EDQUOT ENOMEDIUM EMEDIUMTYPE ECANCELED ENOKEY EKEYEXPIRED EKEYREVOKED EKEYREJECTED",
  "EOWNERDEAD ENOTRECOVERABLE ERFKILL EHWPOISON EFTYPE",
].join(" ").split(" ");
const signals = [
  null, "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS",
  "SIGFPE", "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM",
  "SIGSTKFLT", "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN", "SIGTTOU", "SIGURG",
  "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH", "SIGIO", "SIGPWR", "SIGSYS",
  "SIG32", "SIG33", "SIGRTMIN",
];

function text(value: unknown): string {
  if (typeof value !== "string" || value.includes("\0")) throw new TypeError("Invalid guest string");
  return value;
}

function uint32(value: unknown): number {
  if (typeof value !== "number" || !Number.isInteger(value) || value < 0 || value > 0xffffffff)
    throw new RangeError("Invalid guest integer");
  return value;
}

function bytes(value: unknown): Buffer {
  const data = Buffer.from(text(value), "base64");
  if (data.toString("base64") !== value) throw new TypeError("Invalid guest base64");
  return data;
}

function packet(op: string, id: number, size: number): Buffer {
  if (size + 4 > 0xffff) throw new RangeError("Guest request exceeds the protocol size limit");
  const frame = Buffer.allocUnsafe(4 + size);
  frame.writeUInt16LE(frame.length);
  frame[2] = id & 255;
  frame[3] = op.charCodeAt(0);
  return frame;
}

export function encodeRequest(request: Message, id: number): Buffer {
  switch (request.op) {
    case "ping": return packet("P", id, 0);
    case "reseed": {
      const seed = bytes(request.seed);
      try {
        if (seed.length !== 32) throw new RangeError("Expected a 32-byte guest seed");
        const frame = packet("Z", id, seed.length);
        seed.copy(frame, 4);
        return frame;
      } finally { seed.fill(0); }
    }
    case "run": {
      const cwd = request.cwd === undefined || request.cwd === "/tmp" ? "" : text(request.cwd);
      let strings = text(request.command) + "\0" + cwd + "\0";
      const env = request.env === undefined ? {} : request.env;
      if (!env || typeof env !== "object" || Array.isArray(env)) throw new TypeError("Invalid environment");
      for (const [key, value] of Object.entries(env)) {
        if (!/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(key)) throw new TypeError("Invalid environment key");
        strings += key + "=" + text(value) + "\0";
      }
      const frame = packet("X", id, 4 + Buffer.byteLength(strings));
      frame.writeUInt32LE(uint32(request.timeoutMs), 4);
      frame.write(strings, 8);
      return frame;
    }
    case "read": case "write": case "copy": case "mkdir": case "remove": case "list": case "stat": {
      const op = { read: "R", write: "W", copy: "C", mkdir: "M", remove: "D", list: "L", stat: "S" }[request.op];
      const paths = op === "C" ? text(request.from) + "\0" + text(request.to) + "\0" : text(request.path) + "\0";
      const data = op === "W" ? bytes(request.data) : undefined;
      const extra = op === "R" ? 8 : data ? 4 + data.length : 0;
      const frame = packet(op, id, Buffer.byteLength(paths) + extra);
      const at = 4 + frame.write(paths, 4);
      if (op === "R" || data) {
        frame.writeUInt32LE(uint32(request.offset), at);
        if (data) data.copy(frame, at + 4);
        else frame.writeUInt32LE(uint32(request.length), at + 4);
      }
      return frame;
    }
    default: throw new TypeError("Unknown guest operation");
  }
}

function check(valid: boolean): asserts valid {
  if (!valid) throw new Error("Malformed guest response");
}

function kind(value: number): string {
  check(value >= 1 && value <= 4);
  return ["", "file", "directory", "symlink", "other"][value];
}

function listing(data: Buffer) {
  const entries: { name: string; type: string }[] = [];
  let at = 0;
  while (at < data.length) {
    check(entries.length < 4096);
    const type = kind(data[at++]);
    const end = data.indexOf(0, at);
    check(end > at && end - at <= 255);
    // Linux filenames can contain non-UTF-8 bytes. Match Node's readdir
    // replacement decoding so one such entry cannot disconnect a live VM.
    const name = data.toString("utf8", at, end);
    check(name !== "." && name !== ".." && !name.includes("/"));
    entries.push({ name, type });
    at = end + 1;
  }
  return entries.sort((a, b) => a.name < b.name ? -1 : a.name > b.name ? 1 : 0);
}

function result(request: Message, data: Buffer): unknown {
  switch (request.op) {
    case "ping": case "reseed": case "mkdir": case "remove": case "copy":
      check(data.length === 0);
      return request.op === "ping" ? "pong" : request.op === "reseed" ? "seeded" : null;
    case "run": {
      check(data.length >= 7 && data.length <= 7 + 65536);
      const [exitCode, number, flags] = data;
      const split = 7 + data.readUInt32LE(3);
      check(split <= data.length && number <= 64 && flags <= 3);
      check(flags & 1 ? exitCode === 124 : number === 0 || exitCode === 128 + number);
      const signal = number < signals.length ? signals[number] : number === 64 ? "SIGRTMAX" : "SIGRTMIN+" + (number - 34);
      return {
        stdout: data.toString("utf8", 7, split), stderr: data.toString("utf8", split),
        exitCode, signal, timedOut: !!(flags & 1), truncated: !!(flags & 2),
      };
    }
    case "read":
      check(data.length >= 1 && data[0] <= 1 && (data.length > 1 || data[0] === 1) &&
        data.length - 1 <= uint32(request.length));
      return { eof: !!data[0], data: data.toString("base64", 1) };
    case "write": {
      check(data.length === 4);
      const written = data.readUInt32LE();
      check(written === Buffer.byteLength(text(request.data), "base64"));
      return { written };
    }
    case "stat": {
      check(data.length === 9);
      const size = Number(data.readBigUInt64LE(1));
      check(Number.isSafeInteger(size));
      return { type: kind(data[0]), size };
    }
    case "list": return listing(data);
    default: throw new TypeError("Unknown guest operation");
  }
}

export function decodeReply(request: Message, id: number, frame: Buffer): Message {
  check(frame.length >= 6 && frame.readUInt32LE() === frame.length);
  if (frame[4] !== (id & 255)) throw new Error("Guest response ID mismatch");
  const errno = frame[5];
  if (errno !== 0) {
    const code = errnoNames[errno];
    check(frame.length === 6 && !!code && code !== "-");
    return { id, error: { code, message: "Guest " + request.op + " failed (" + code + ")" } };
  }
  return { id, result: result(request, frame.subarray(6)) };
}
