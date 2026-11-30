// Browser wasm size budget, wired into `pnpm test` (ENC-1725, LIMITATIONS.md DC-L-1725).
//
// The budget is ONE constant, WASM_SIZE_BUDGET_BYTES in scripts/check-wasm-size.sh.
// This file runs that script, prints its size/headroom line on every run, and runs it
// once more with a budget below the current size to prove the check can still fail —
// a check never seen to fail is not a check (the tier-0 rule, DynaCharting CLAUDE.md).
import { spawnSync } from "node:child_process";
import { statSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { dirname, resolve } from "node:path";
import { describe, expect, it } from "vitest";

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(here, "..");
const guard = resolve(here, "check-wasm-size.sh");
const wasm = resolve(repoRoot, "packages/dc-wasm/wasm/dc_engine_host.wasm");

function run(...args: string[]) {
  const r = spawnSync("bash", [guard, ...args], { encoding: "utf8", cwd: repoRoot });
  return { status: r.status, out: `${r.stdout ?? ""}${r.stderr ?? ""}` };
}

describe("dc_engine_host.wasm size budget (ENC-1725)", () => {
  it("the committed wasm is within budget (size and headroom printed)", () => {
    const { status, out } = run();
    console.log(out.trim());
    // Exit 2 = could not run. That must fail the test, never pass quietly.
    expect(status, out).toBe(0);
    expect(out).toMatch(/^ok\s+wasm size \d+ B .* headroom \d+ B/m);
  });

  it("the script measured the real file", () => {
    const size = statSync(wasm).size;
    expect(run().out).toContain(`wasm size ${size} B`);
  });

  it("negative control: a budget one byte below the current size fails", () => {
    const size = statSync(wasm).size;
    const { status, out } = run("--budget", String(size - 1));
    expect(status, out).toBe(1);
    expect(out).toMatch(/^FAIL\s+wasm size \d+ B .* EXCEEDS budget .* by 1 B/m);
  });
});
