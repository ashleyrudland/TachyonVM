import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { performance } from "node:perf_hooks";
import { Sandbox } from "@tachyonvm/sdk";

const trials = Number(process.argv[2] ?? 30);
if (process.argv.length > 3 || !Number.isSafeInteger(trials) || trials < 1) {
  throw new Error("Expected a positive integer trial count");
}

const methods = ["start", "files.write", "files.copy", "pause", "resume", "run", "memoryPause", "memoryResume", "delete"] as const;
type Method = typeof methods[number];
type Sample = Record<Method, number>;

async function trial(): Promise<Sample> {
  const sample = {} as Sample;
  async function time<T>(method: Method, operation: () => Promise<T>): Promise<T> {
    const before = performance.now();
    const value = await operation();
    sample[method] = performance.now() - before;
    return value;
  }

  const vm = await time("start", () => Sandbox.start({
    bootMode: "template", timeoutMs: 60_000, cleanupOnTimeout: false,
  }));
  try {
    if (vm.bootSource !== "template") throw new Error("Expected a prepared template");
    await time("files.write", () => vm.files.write("/tmp/answer.js", "console.log(6 * 7)"));
    await time("files.copy", () => vm.files.copy("/tmp/answer.js", "/tmp/run.js"));
    await time("pause", () => vm.pause());
    const resumed = await time("resume", () => Sandbox.resume(vm.sandboxId));
    const result = await time("run", () => resumed.run("node /tmp/run.js"));
    if (result.exitCode !== 0 || result.timedOut || result.truncated || result.stdout.trim() !== "42") {
      throw new Error("Restored VM failed the Node.js result check");
    }
    await time("memoryPause", () => resumed.pause({ mode: "memory" }));
    await time("memoryResume", () => resumed.resume());
  } finally {
    await time("delete", () => Sandbox.delete(vm.sandboxId));
  }
  return sample;
}

const home = await mkdtemp(join(tmpdir(), "tachyon-timing-"));
const previousHome = process.env.TACHYONVM_HOME;
process.env.TACHYONVM_HOME = home;
const samples: Sample[] = [];
let preparationMs: number;
try {
  // A default first start can return before its template is ready.
  // Wait for preparation separately so every measured start uses it.
  const before = performance.now();
  await Sandbox.prepare();
  preparationMs = performance.now() - before;
  for (let i = 0; i < trials; i++) samples.push(await trial());
} finally {
  if (previousHome === undefined) delete process.env.TACHYONVM_HOME;
  else process.env.TACHYONVM_HOME = previousHome;
  await rm(home, { recursive: true, force: true });
}

const summary = Object.fromEntries(methods.map(method => {
  const sorted = samples.map(sample => sample[method]).sort((a, b) => a - b);
  const percentile = (p: number) => sorted[Math.ceil(p * sorted.length) - 1];
  return [method, { p50: percentile(0.5), p95: percentile(0.95) }];
}));

console.log(JSON.stringify({
  trials,
  preparationMs,
  platform: process.platform,
  architecture: process.arch,
  unit: "ms",
  methodology: {
    clock: "performance.now() immediately before each SDK call through promise resolution",
    sequence: "One separately timed preparation. Each trial starts from that template, writes and copies a file, pauses to disk, resumes by ID, checks the Node.js reply, pauses and resumes in memory, then deletes.",
    configuration: "1 vCPU, 512 MiB RAM, stock SDK guest, 60-second idle timeout, cleanupOnTimeout false",
    percentiles: "Nearest rank across all trials, including the first. No warm-ups or discarded samples.",
  },
  summary,
  samples,
}, null, 2));
