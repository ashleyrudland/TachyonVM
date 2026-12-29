import { Sandbox } from "@tachyonvm/sdk";

const vm = await Sandbox.start({ timeoutMs: 60_000, cleanupOnTimeout: false });
const { sandboxId } = vm;
try {
  await vm.files.write("/tmp/answer.sh", "echo $((6 * 7))\n");
  await vm.files.copy("/tmp/answer.sh", "/tmp/run.sh");
  await vm.pause();

  // You can also resume by ID from a later controller process.
  const resumed = await Sandbox.resume(sandboxId);
  const result = await resumed.run("bash /tmp/run.sh");
  if (result.exitCode !== 0) throw new Error(result.stderr);
  console.log(result.stdout.trim()); // 42
} finally {
  await Sandbox.delete(sandboxId);
}
