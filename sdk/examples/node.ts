import { Sandbox } from "@tachyonvm/sdk";

// Build this optional guest with `make sdk-node-image` first.
const vm = await Sandbox.start({ image: "node" });
try {
  const result = await vm.run("node -p '6 * 7'");
  if (result.exitCode !== 0) throw new Error(result.stderr);
  console.log(result.stdout.trim()); // 42
} finally {
  await vm.delete();
}
