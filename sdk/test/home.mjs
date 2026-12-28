// Each node:test worker owns its entire checkpoint store. Never touch a user's IDs.
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after } from "node:test";

const home = await mkdtemp(join(tmpdir(), "tachyon-sdk-test-"));
process.env.TACHYONVM_HOME = home;
after(() => rm(home, { recursive: true, force: true }));
