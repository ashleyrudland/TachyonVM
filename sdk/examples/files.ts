import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Sandbox } from "@tachyonvm/sdk";

const temp = await mkdtemp(join(tmpdir(), "tachyon-files-"));
try {
  const input = join(temp, "input.txt");
  const output = join(temp, "output.txt");
  await writeFile(input, "pear\napple\npear\n");

  const vm = await Sandbox.create();
  try {
    await vm.files.mkdir("/tmp/work");
    await vm.files.copy({ host: input }, "/tmp/work/input.txt");
    const result = await vm.run("sort -u input.txt > output.txt", { cwd: "/tmp/work" });
    if (result.exitCode !== 0) throw new Error(result.stderr);
    await vm.files.copy("/tmp/work/output.txt", { host: output });
    console.log((await readFile(output, "utf8")).trim());
  } finally {
    await vm.delete();
  }
} finally {
  await rm(temp, { recursive: true, force: true });
}
