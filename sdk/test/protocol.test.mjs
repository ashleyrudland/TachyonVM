import assert from "node:assert/strict";
import test from "node:test";
import { decodeReply, encodeRequest } from "../dist/protocol.js";

const id = 513; // The full ID survives wraparound of the on-wire byte.
const encode = request => encodeRequest(request, id);
function response(payload = [], errno = 0) {
  const frame = Buffer.concat([Buffer.from([0, 0, 0, 0, 1, errno]), Buffer.from(payload)]);
  frame.writeUInt32LE(frame.length);
  return frame;
}
function decode(request, payload) {
  const reply = decodeReply(request, id, response(payload));
  assert.equal(reply.id, id);
  return reply.result;
}
const malformed = (request, payload) =>
  assert.throws(() => decode(request, payload), /Malformed guest response/);

test("v2 ping and reseed use fixed-length binary frames", () => {
  assert.deepEqual(encode({ op: "ping" }), Buffer.from([4, 0, 1, 80]));
  const seed = Buffer.from(Array.from({ length: 32 }, (_, i) => i));
  const req = { op: "reseed", seed: seed.toString("base64") };
  assert.deepEqual(encode(req), Buffer.concat([Buffer.from([36, 0, 1, 90]), seed]));
  assert.equal(decode({ op: "ping" }), "pong");
  assert.equal(decode(req), "seeded");
  assert.throws(() => encode({ ...req, seed: "AA==" }), /32-byte/);
  assert.throws(() => encode({ ...req, seed: req.seed + "!" }), /base64/);
  malformed(req, [0]);
});

test("v2 run encodes exact bytes for default and custom cwd, command and environment", () => {
  const req = { op: "run", timeoutMs: 30000, command: "echo hi", cwd: "/tmp", env: {} };
  assert.deepEqual(encode(req), Buffer.concat([
    Buffer.from([17, 0, 1, 88, 0x30, 0x75, 0, 0]), Buffer.from("echo hi\0\0"),
  ]));
  const command = "echo $X\nprintf λ";
  const packet = encode({ ...req, command, cwd: "/", env: { X: "🤝=λ", Y: "" } });
  assert.equal(packet.readUInt16LE(), packet.length);
  assert.equal(packet.toString("utf8", 8), command + "\0/\0X=🤝=λ\0Y=\0");
  assert.throws(() => encode({ ...req, env: { "A=": "B" } }), /environment/);
  assert.throws(() => encode({ ...req, command: "A\0B" }), /guest string/);
  assert.throws(() => encode({ ...req, command: "a".repeat(65536) }), RangeError);
  assert.throws(() => encode({ ...req, timeoutMs: -1 }), RangeError);
});

test("v2 run splits streams by byte count and decodes Linux signals independently of the host", () => {
  const run = { op: "run" };
  const payload = Buffer.concat([Buffer.from([17, 0, 0, 4, 0, 0, 0]), Buffer.from("λ\0\nwarning")]);
  assert.deepEqual(decode(run, payload), {
    stdout: "λ\0\n", stderr: "warning", exitCode: 17, signal: null, timedOut: false, truncated: false,
  });
  assert.deepEqual(decode(run, [124, 9, 3, 0, 0, 0, 0]), {
    stdout: "", stderr: "", exitCode: 124, signal: "SIGKILL", timedOut: true, truncated: true,
  });
  assert.equal(decode(run, [138, 10, 0, 0, 0, 0, 0]).signal, "SIGUSR1");
  const full = Buffer.alloc(7 + 65536);
  full.writeUInt32LE(65536, 3);
  assert.equal(decode(run, full).stdout.length, 65536);
  malformed(run, Buffer.alloc(full.length + 1));
  malformed(run, [0, 0, 0, 0, 0, 0]);
  malformed(run, [0, 0, 0, 1, 0, 0, 0]);
  malformed(run, [0, 65, 0, 0, 0, 0, 0]);
  malformed(run, [0, 9, 0, 0, 0, 0, 0]);
  malformed(run, [0, 0, 4, 0, 0, 0, 0]);
  malformed(run, [0, 0, 1, 0, 0, 0, 0]);
});

test("v2 file data is raw on the wire and base64 at the Files interface", () => {
  const data = Buffer.from([10, 0, 0xff]).toString("base64");
  const write = { op: "write", path: "/a", offset: 0x1234, data };
  const read = { op: "read", path: "/a", offset: 0x1234, length: 3 };
  assert.deepEqual(encode(write), Buffer.from([14, 0, 1, 87, 47, 97, 0, 52, 18, 0, 0, 10, 0, 255]));
  assert.deepEqual(encode(read), Buffer.from([15, 0, 1, 82, 47, 97, 0, 52, 18, 0, 0, 3, 0, 0, 0]));
  assert.deepEqual(decode(write, [3, 0, 0, 0]), { written: 3 });
  assert.deepEqual(decode(read, [0, 10, 0, 255]), { data, eof: false });
  assert.deepEqual(decode(read, [1]), { data: "", eof: true });
  malformed(write, [2, 0, 0, 0]);
  malformed(read, [1, 0, 0, 0, 0]);
  malformed(read, [2, 10]);
  malformed(read, [0]);
});

test("v2 mutations, stat and directory entries keep the public Files shape and JS sort order", () => {
  for (const [op, char] of Object.entries({ mkdir: "M", remove: "D", stat: "S", list: "L" })) {
    const request = { op, path: "/λ" };
    const packet = encode(request);
    assert.equal(packet.length, 8);
    assert.equal(packet.toString("utf8", 3), char + "/λ\0");
    if (op === "mkdir" || op === "remove") assert.equal(decode(request), null);
  }
  const copy = { op: "copy", from: "/a", to: "/b" };
  assert.equal(encode(copy).toString("utf8", 3), "C/a\0/b\0");
  assert.equal(decode(copy), null);
  const stat = Buffer.alloc(9);
  stat[0] = 3;
  stat.writeBigUInt64LE(2n ** 42n + 1n, 1);
  assert.deepEqual(decode({ op: "stat" }, stat), { type: "symlink", size: 2 ** 42 + 1 });
  stat.writeBigUInt64LE(2n ** 53n, 1);
  malformed({ op: "stat" }, stat);
  const list = { op: "list" };
  assert.deepEqual(decode(list, "\x01z\0\x02\ue000\0\x03🤝\0\x04a\0"), [
    { name: "a", type: "other" }, { name: "z", type: "file" },
    { name: "🤝", type: "symlink" }, { name: "\ue000", type: "directory" },
  ]);
  assert.deepEqual(decode(list), []);
  assert.deepEqual(decode(list, [1, 0xff, 0]), [{ name: "\ufffd", type: "file" }]);
  for (const invalid of ["\x01a", "\x02\0", "\x05b\0", "\x01..\0", "\x01a/b\0", "\x01x\0".repeat(4097)])
    malformed(list, invalid);
});

test("v2 Linux errnos, framing, IDs and empty error payloads are checked", () => {
  const req = { op: "stat" };
  for (const [errno, code] of [[2, "ENOENT"], [36, "ENAMETOOLONG"], [40, "ELOOP"], [116, "ESTALE"]]) {
    const reply = decodeReply(req, id, response([], errno));
    assert.equal(reply.id, id);
    assert.equal(reply.error.code, code);
    assert.match(reply.error.message, new RegExp(code));
    assert.ok(!("result" in reply));
  }
  for (const bad of [response([0], 2), response([], 41), response([], 255), Buffer.alloc(5), response().fill(1, 0, 1)])
    assert.throws(() => decodeReply(req, id, bad), /Malformed guest response/);
  assert.throws(() => decodeReply(req, id + 1, response()), /ID mismatch/);
});
