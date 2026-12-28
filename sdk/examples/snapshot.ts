import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Sandbox } from "@tachyonvm/sdk";

const temp = await mkdtemp(join(tmpdir(), "tachyon-restore-"));
const checkpoint = join(temp, "ready");
try {
  const original = await Sandbox.start();
  try {
    await original.files.write("/tmp/state", "before snapshot");
    await original.snapshot(checkpoint);
    await original.files.write("/tmp/state", "after snapshot");
    console.log("Original", await original.files.read("/tmp/state"));
  } finally {
    await original.delete();
  }

  const restored = await Sandbox.restore(checkpoint);
  try {
    console.log("Restored", await restored.files.read("/tmp/state"));
  } finally {
    await restored.delete();
  }
} finally {
  await rm(temp, { recursive: true, force: true });
}
