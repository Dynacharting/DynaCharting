// What the committed dc_engine_host.wasm lets you measure — ENC-1112 / LIMITATIONS.md §C7.
//
// The authoritative census needs emsdk (packages/dc-wasm/scripts/wasm-census.sh, and
// DC-L-1112 for the numbers). This file pins the one thing the census REST ON that
// costs no toolchain at all: the committed module has **no `name` custom section**,
// so it has no symbol table, so `strings | grep` can only ever see string literals.
//
// That is the premise of §C7, and it is the kind of premise that goes stale silently:
// the day someone links with `-g` or `--profiling-funcs`, `strings` starts finding
// C++ symbols, every `strings`-based claim in this repo changes meaning, and nothing
// would have said so. These assertions fail in that case.
//
// `pnpm test` needs no Dawn, no GPU and no build, which is why the guard lives here
// (the same reasoning as scripts/limitation-ids.test.ts).
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { dirname, resolve } from "node:path";
import { describe, expect, it } from "vitest";

const here = dirname(fileURLToPath(import.meta.url));
const wasmPath = resolve(here, "dc_engine_host.wasm");
const bytes = new Uint8Array(readFileSync(wasmPath));

/** Section id 0 is a custom section, whose payload begins with its own name. */
function sections(buf: Uint8Array): { id: number; name: string; size: number }[] {
  const out: { id: number; name: string; size: number }[] = [];
  let p = 8; // magic (4) + version (4)
  const leb = () => {
    let v = 0;
    let shift = 0;
    for (;;) {
      const b = buf[p++];
      v |= (b & 0x7f) << shift;
      if ((b & 0x80) === 0) return v;
      shift += 7;
    }
  };
  while (p < buf.length) {
    const id = buf[p++];
    const size = leb();
    const end = p + size;
    let name = "";
    if (id === 0) {
      const nameLen = leb();
      name = new TextDecoder().decode(buf.subarray(p, p + nameLen));
    }
    out.push({ id, name, size });
    p = end;
  }
  return out;
}

/** Every printable-ASCII run of >= 4 chars, i.e. what `strings` would report. */
function literals(buf: Uint8Array): string {
  let run = 0;
  const parts: string[] = [];
  for (let i = 0; i < buf.length; i++) {
    const c = buf[i];
    if (c >= 0x20 && c < 0x7f) {
      run++;
    } else {
      if (run >= 4) parts.push(new TextDecoder().decode(buf.subarray(i - run, i)));
      run = 0;
    }
  }
  if (run >= 4) parts.push(new TextDecoder().decode(buf.subarray(buf.length - run)));
  return parts.join("\n");
}

describe("the committed dc_engine_host.wasm — what is measurable from it (ENC-1112)", () => {
  const secs = sections(bytes);
  const text = literals(bytes);

  it("is a wasm module, parsed far enough for the assertions below to mean anything", () => {
    expect([...bytes.subarray(0, 4)]).toEqual([0x00, 0x61, 0x73, 0x6d]); // \0asm
    // Positive control for the parser itself: CODE (10) and DATA (11) must be there.
    const ids = secs.map((s) => s.id);
    expect(ids, "section walk did not reach CODE/DATA — the parser is wrong, not the file").toContain(10);
    expect(ids).toContain(11);
  });

  it("has NO `name` custom section, so it carries no symbol table", () => {
    // If this fails, a debug/profiling link shipped. That is not necessarily wrong —
    // but §C7, DC-L-1112 and DC-L08's `strings` re-check all change meaning, so
    // restamp them in the same PR.
    const custom = secs.filter((s) => s.id === 0).map((s) => s.name);
    expect(custom).not.toContain("name");
    // ENC-1756: the -O3 link (wasm-opt) also strips `target_features`, which the
    // -O0 module carried. So the module no longer DECLARES its features; that the
    // optimised build uses none beyond the -O0 set is checked by DC-L-1756's
    // re-check (validation under exactly those 8 features), not by this file.
    expect(custom, "unexpected custom sections — re-read §C7 before trusting any `strings` claim")
      .toEqual([]);
  });

  it("`strings` sees EMBIND NAMES, not code — and is wrong in both directions (§C7)", () => {
    // Bound method names ARE literals: this is all ENC-984's 0 -> 1 ever measured.
    expect(text).toMatch(/\bgetSceneDocument\b/);
    expect(text).toMatch(/\bapplyControl\b/);
    // …while the C++ function getSceneDocument actually calls is in the module and
    // leaves no literal at all. FALSE NEGATIVE.
    expect(text).not.toMatch(/serializeSceneDocument/);
    expect(text).not.toMatch(/sceneToDocument/);
    // And "encode" USED to match 20+ WebGPU command-encoder import names — which,
    // when ENC-1112 measured it, was a FALSE POSITIVE (no encode pass in the
    // module). Since ENC-1756 the module is linked at -O3, which minifies import
    // names, so those `wgpu*CommandEncoder*` literals are gone and the remaining
    // "encode" hits are error-message strings. The encode pass IS in the module
    // (wasm-census.sh: PRESENT, since ENC-1693) and still leaves no `EncodePass`
    // literal: a FALSE NEGATIVE. Either way it is not a code-presence test.
    const encodeHits = text.split("\n").filter((l) => /encode/i.test(l)).length;
    expect(encodeHits).toBeGreaterThan(0);
    expect(text, "wgpu import names are literals again — was the -O3 link (ENC-1756) dropped?")
      .not.toMatch(/wgpuCommandEncoder/);
    expect(text).not.toMatch(/EncodePass/);
  });

  // ENC-1693: EncodePass and markSpecOf are now PRESENT as code (DC-L-1112
  // restamp) and still absent as literals — which is the point: this pins "no
  // literal", and only wasm-census.sh answers "is the code there".
  it("leaves no literal for these C++ names, whether or not their code is in the module", () => {
    for (const absent of ["EncodePass", "markSpecOf", "treemap", "DChartFileIO"]) {
      expect(text, `${absent} appeared as a literal — re-run wasm-census.sh and restamp DC-L-1112`)
        .not.toContain(absent);
    }
  });

  // ENC-1693 — a THIRD way `strings` misleads. dc::LinearScale is polymorphic
  // (it derives from dc::Scale), so once ENC-1693 linked it its RTTI type name
  // is a literal in the data section: `N2dc11LinearScaleE`, the Itanium mangling.
  // A `strings | grep LinearScale` hit therefore now means "a vtable/typeinfo for
  // it is linked", not "the name was bound", and it appears with no Embind
  // binding at all. Pin that it is ONLY the mangled typeinfo form.
  //
  // ENC-1697: fit.lifetime@1 keeps a std::make_shared<std::vector<LinearScale>>,
  // and the shared_ptr control block is polymorphic too, so its typeinfo name
  // (which embeds `N2dc11LinearScaleE`) is a second literal. Still only mangled
  // typeinfo: every hit is an Itanium `N…E` name, none a readable `dc::` one.
  it("names a linked polymorphic class only through its mangled RTTI name", () => {
    const hits = text.split("\n").filter((l) => l.includes("LinearScale"));
    expect(hits).toContain("N2dc11LinearScaleE");
    for (const h of hits) {
      expect(h, `a non-mangled LinearScale literal: ${h}`).toMatch(/^N\S*E$/);
      expect(h).not.toContain("dc::");
    }
  });
});
