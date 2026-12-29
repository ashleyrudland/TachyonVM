// The tiny guest built by "make guest" has its own one-byte serial protocol.
// It has neither an SDK agent nor a shell.
import { VirtualMachine } from "@tachyonvm/sdk";
import { join } from "node:path";

const assets = process.platform === "darwin" ? "../.assets" :
  "../.assets/linux/" + (process.arch === "arm64" ? "aarch64" : "x86_64");
const vm = await VirtualMachine.start({
  kernelPath: join(assets, "Image"),
  initrdPath: join(assets, "restored.cpio"),
  bootArgs: "console=ttyS0 quiet reboot=k panic=1",
});
const deadline = setTimeout(() => void vm.stop(), 15_000);
try {
  let ready = false, answered = false;
  for await (const bytes of vm.stdout) {
    if (!bytes.includes(1)) continue;
    if (ready) {
      answered = true;
      console.log("Linux answered the serial ping.");
      break;
    }
    ready = true;
    await vm.pause();
    await vm.resume();
    vm.stdin.write("p");
  }
  if (!answered) throw new Error("Guest stopped before answering");
} finally {
  clearTimeout(deadline);
  await vm.stop();
}
