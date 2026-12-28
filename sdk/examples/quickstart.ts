import { Sandbox } from "@tachyonvm/sdk";

const vm = await Sandbox.start({ timeoutMs: 60_000, cleanupOnTimeout: false });
const { sandboxId } = vm;
try {
  await vm.files.write("/tmp/answer.js", "console.log(6 * 7)");
  await vm.files.copy("/tmp/answer.js", "/tmp/run.js");
  await vm.pause();

  // You can also resume by ID from a later Node.js process.
  const resumed = await Sandbox.resume(sandboxId);
  const result = await resumed.run("node /tmp/run.js");
  if (result.exitCode !== 0) throw new Error(result.stderr);
  console.log(result.stdout.trim()); // 42
} finally {
  await Sandbox.delete(sandboxId);
}
