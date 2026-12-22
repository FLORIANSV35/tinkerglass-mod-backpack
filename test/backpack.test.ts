// What the backpack mod hears and does, on the host: ESP-NOW frames, messages, the chip's buffers, the analog mod's files.
// Run: pnpm test (or tsx --test mods/backpack/test/backpack.test.ts)
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdirSync, readFileSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { ccSanitized, linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-backpack-");

before(() => {
  for (const name of ["autostart_test", "backpack_test", "radio_test", "run_test"])
    ccSanitized(join(BIN, name), join(DIR, `${name}.c`), [
      "-O1", "-Wall", "-Wextra", "-std=gnu11", "-pthread", "-I", join(DIR, "../gen"), "-I", join(DIR, "../../../device/sdk"),
    ]);
});
after(() => rmSync(BIN, { recursive: true, force: true }));

function passes(name: string): void {
  const data = join(BIN, `${name}.d`);
  mkdirSync(data);
  const r = spawnSync(join(BIN, name), [data], { encoding: "utf8", timeout: 60_000 });
  assert.equal(r.status, 0, `the C test failed (${r.signal ?? r.status}):\n${r.stdout ?? ""}${r.stderr ?? ""}`);
}

test("the radio's frames and messages, the chip's buffers, and what they ask of analog", () => passes("backpack_test"));
test("the Wi-Fi changes hands, also when the mod is killed at any step", () => passes("radio_test"));
test("the run does what the radio says, and its keeper what the run could not", () => passes("run_test"));
test("the UI's library asks the menu to start the mod, once the UI runs", () => passes("autostart_test"));
test("the entry that library names is the hidden autostart", () => {
  const entry = /#define ENTRY "backpack\.(\d+)"/.exec(readFileSync(join(DIR, "../preload/autostart.c"), "utf8"));
  const { menu } = JSON.parse(readFileSync(join(DIR, "../mod.json"), "utf8")) as { menu: { args?: string[]; kind?: string }[] };
  assert.deepEqual([menu[Number(entry?.[1])]?.args, menu[Number(entry?.[1])]?.kind], [["autostart"], "hidden"]);
});
