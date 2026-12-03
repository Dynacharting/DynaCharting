# DynaCharting — Limitations

What this engine **cannot do**, what it does **differently than you expect**, and what is
**built but unreachable**. Read this before designing around a constraint, and before filing a
bug for behaviour that is listed here as deliberate.

- **Active** limitations are below, newest concern first.
- **Corrections** (§C) are beliefs that were confidently held and *wrong* — they cost someone
  time once, so they are recorded rather than quietly dropped.
- **Retired** (§R) are entries that stopped being true, kept with the commit that killed them.

Every active entry carries a `Verified at` commit and a **`Re-check`** command you can paste.
If a re-check disagrees with the entry, the entry is wrong — fix it in the same PR as whatever
you were doing. See [§H — How this file stays true](#h--how-this-file-stays-true); it exists
because the previous attempt at this document did not.

**Verified in full at `6684a00` on 2026-09-14**, except six entries ENC-984 had to re-verify
because it changed files their `Re-check` commands name: DC-L01, DC-L05, DC-L06, DC-L07 and
DC-L08 at `5ac198a`, and DC-L10 at `5ac198a`. Every command below was executed at the commit
**its own entry stamps**, and produced the output shown there. A stamp naming a commit where the
command does not yet hold is a bug in the entry, not a shortcut — ENC-984 shipped five of those
and corrected them.

---

## DC-L01 — A green default `ctest` says nothing about the renderer 🔴

**Claim.** `cmake -B build && ctest --test-dir build` runs **234** tests and builds **no
renderer at all**. `dc_gpu`, `dc_json_host`, all four headless demo servers and **57 render
tests** are excluded at *configure* time by `DC_FETCH_DAWN` (default `OFF`,
`core/CMakeLists.txt:165`). They are not "skipped" — they never enter `CTestTestfile.cmake`,
so nothing reports them as missing.

**Why it bites.** "234/234 passed" is the most reassuring possible output and it is compatible
with the renderer being completely broken. Every pixel-level guarantee in this engine lives in
the 57 tests that did not run — **including the tier-0 check that the chart depicts its data at
all** (ENC-1249, `scripts/tier0.sh`), and **every test that knows which way up the renderer
draws** (ENC-1432, `dc_parity_origin` + the three `dc_parity_*_flipped` negative controls).

**Re-check.**
```bash
grep -cE '^\s*add_test\(' core/CMakeLists.txt            # 291  — all tests that exist
grep -c '^add_test('  build/core/CTestTestfile.cmake     # 234  — all tests you just ran
grep -n 'DC_FETCH_DAWN:BOOL' build/CMakeCache.txt        # OFF
```
All **57** excluded tests sit in the single `if (DC_HAS_DAWN)` block at
`core/CMakeLists.txt:2347-3058` — verified by counting, not assumed: 57 `add_test(` inside that
one block, 234 outside, 291 total — restamped by ENC-1860 on 2026-12-02 at `ce90732`+ENC-1860,
which added the Dawn-only `dc_enc1860_triaa_texquad_redraw` and so moved the **gap** from 56 to
57 with the registered half unchanged. (ENC-1916 had added the two default-build
`dc_enc1916_region_req_id{,_unnamed}` cases, 234/290, without restamping this entry; it was
`2334-3033`, 232/288, at ENC-1815's stamp, which
added the Dawn-only `dc_enc1815_px_scale` (gap 55 → 56); `2334-3022`, 232/287, at ENC-1884's
stamp, which added the default-build `dc_enc1884_region_chunks` (the gap stayed 55); it was
`2326-3014`, 231/286, at ENC-1895's stamp, which added the default-build
`dc_enc1895_declared_base`; `2318-3006`, 230/285, at ENC-1891's stamp, which added the default-build
`dc_enc1891_keyed_state_export`; `2310-2998`, 229/284, at ENC-1890's stamp, which added the default-build `dc_enc1890_batch_extents`; `2302-2990`, 228/283, at ENC-1859's stamp, which added the Dawn-only `dc_enc1859_pick_footprint`
and so moved the **gap** from 54 to 55 with the registered half unchanged; `2302-2977`, 228/282, at ENC-1846's stamp, which added the
Dawn-only `dc_enc1846_pick_redraw` (gap 53 → 54) and corrected the Claim's "227", stale since
ENC-1838; `2302-2965`, 228/281, at ENC-1838's stamp, which added the default-build
`dc_enc1838_keyed_exact` (the gap stayed 53)); `2294-2957`,
227/280, at ENC-1830's stamp, which added the Dawn-only `dc_enc1830_points_redraw` and so moved the
**gap** from 52 to 53 with the registered half unchanged; `2294-2944`, 227/279, at ENC-1795's stamp; `2285-2935`, 226/278, at ENC-1786's stamp; `2226-2876`, 220/272, at ENC-1784's stamp, and stale by the time of ENC-1786; `2218-2868`, 219/271, at ENC-1783's stamp; `2194-2844`, 217/269, at ENC-1796's stamp; ENC-1796 found it reading 200/252 and `2021-2671`, stale since before ENC-1693. It was `2021-2671` at ENC-1709's stamp, `2007-2657` before ENC-1709, `1994-2644` before ENC-1691, `1986-2636` before ENC-1680, `1916-2489` at ENC-1249's stamp and `1899-…` before
that — **re-derive the range, do not quote it.** The four `if (DC_HAS_DAWN)` guards are at 274,
374, 391 and 2318, and the first three contain **no** `add_test` at all, so the "fourth hit"
is the one that matters.)

**Target-level gap: 51 executables**, and the breakdown matters because two of the things people
list here are not executables at all:
`dc_json_host` (1, guard at 374) + the four headless demo binaries `dc_showcase_server`,
`dc_live_server`, `dc_dashboard_server`, `dc_gallery` (guard at 391) + **46** test executables
(the 1986 block) = **51**, which is exactly the on-disk delta below. `dc_gpu` and
`dc_glfw_system` are **libraries**, so they are missing from the default build but were never in
an executable count; and `dc_dawn_window_demo` is behind a *second* gate
(`if (DC_HAS_DAWN AND DC_DAWN_WINDOWED)`, line 361), so it is absent from **both** builds here
and belongs in neither figure. Measured directly:
```bash
find build-dawn/core -maxdepth 1 -type f -executable | wc -l   # 246
find build/core      -maxdepth 1 -type f -executable | wc -l   # 195  -> 51 executables missing
```
*(ENC-1432 corrected this paragraph twice over: it previously claimed "51 targets (`dc_gpu`,
`dc_glfw_system`, `dc_json_host`, `dc_dawn_window_demo`, 4 servers, 43 test executables)" — a
breakdown that summed wrong and double-counted two libraries and a doubly-gated demo — directly
above a stale parenthetical still saying "50 executables, not 52 targets". Both are replaced by
the counted figures above.)*

**ENC-1249 corrected two stale details here**, both dating from before ENC-995's stamp: the
block was already at 1916, not 1899, and the "five guarded ranges" list named boundaries
(`361-366`) that no `if (DC_HAS_DAWN)` guard starts at. Re-derive them with
`grep -n 'if (DC_HAS_DAWN)' core/CMakeLists.txt` rather than trusting a transcribed range.

**ENC-1277 re-ran the first two Re-check lines on 2026-09-20 at `f907f93`** and restamped the
pair `192/239` → `193/240`; **ENC-1265 restamped it again the same day** to
**`196/243`** (three default-build tests: `dc_enc1265_render_timing` and its two
`WILL_FAIL` negative controls). The **47-test gap is unchanged** through both, which is the
point this entry makes and the reason the pair is not worth chasing on its own. Only those two lines were
re-measured — the executable counts below (`242`/`192`) need a `-DDC_FETCH_DAWN=ON` build and
still carry ENC-1249's stamp.

**Working around it.** Build Dawn once (~55-60 min, then incremental) and keep the build dir:
```bash
cmake -B build-dawn -G Ninja -DDC_BUILD_TESTS=ON -DDC_FETCH_DAWN=ON
cmake --build build-dawn -j$(nproc)
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json ctest --test-dir build-dawn -j$(nproc)   # 236/236
```
Three sessions did exactly this on 2026-09-14 (ENC-992, ENC-993, ENC-995), so it is feasible,
not theoretical. ENC-992/993 got 231/231 on lavapipe; ENC-995 added one always-built test and
got 233/233 on lavapipe and 231/233 on Vulkan/NVK hardware — the two hardware failures
being the `dc_enc619_dawn_fft` / `dc_enc619_dawn_marching_squares` pair the correction below
already pins to the *unmodified* tree. `-DDC_DAWN_WINDOWED=ON` is a *second*,
independent gate for `dc_dawn_window_demo` — `-DDC_FETCH_DAWN=ON` alone gets 50 of the 51.

**Ticket.** [ENC-994](https://linear.app/encultured/issue/ENC-994) (Backlog) covers two of the
43 (`d28_1_dawn_lineaa`, `d29_1_dawn_blend`). The other 41 have no owner.

**The absolute numbers move; the shape of the gap does not.** ENC-984 added one always-built
logic test, taking the pair from 188/231 to 189/232; ENC-995 added another, taking it to
190/233; **ENC-1249 added three Dawn-only tests, taking it to 190/236 and the gap from 43 to 46;
ENC-1257 added one default-build and two Dawn-only tests, taking it to 191/238 and the gap
to 47; ENC-1251 added one default-build test, taking it to 192/239 with the gap unchanged at
47** (measured, not predicted). The gap is still exactly the `DC_HAS_DAWN` block, every time. Read the *difference*, not
to 47; ENC-1253 added one default-build test, taking it to 192/239 with the gap UNCHANGED at
47; ENC-1432 added five Dawn-only tests (`dc_parity_origin` and four negative controls),
taking it to 197/249 and the gap from 47 to 52 — the first move in the gap since ENC-1257, and
the first restamp of the LEFT-hand number since ENC-1265 (it was already 197, not 196, before
this ticket: 244 declared minus 196 stated is 48, so the `declared - registered = gap`
identity that `specs/2026-09-14-dynacharting-render-correctness/recheck.sh` Q6 asserts was
**already red on `main`** at `d66e500`, by one)** (measured post-merge, not predicted). The gap is still exactly the `DC_HAS_DAWN` block, every time. Read the *difference*, not
the left-hand number: a change that grows the registered count tells you nothing about the
renderer either — which is the whole point, and is why three consecutive tickets moving this
number changed nothing about what the default build proves.

**And ENC-1249 is the case that shows why the gap matters rather than merely being untidy.** The
tier-0 check (`scripts/tier0.sh` -> `dc_enc1249_tier0_truthful`) is the one that asserts a chart
depicts its data — that a rising series rises. It is a claim about pixels, so it needs the
renderer, so it is inside the 56. A green default `ctest` therefore proves nothing about tier 0
either. The check exits **3** (never 0) when no adapter comes up, and `scripts/tier0.sh` turns
that into exit 2 "CANNOT RUN", precisely so it cannot join the class of things this entry is
about.

**Verified at** `ENC-1251 HEAD`, 2026-09-19 — counted statically from `core/CMakeLists.txt`
(239) and empirically from a real default configure in the ENC-1251 worktree (192), giving a gap
of **47**; executable counts measured from `build-dawn` (242) against `build-default` (192).
The `236/236` in the *Working around it* block above is ENC-1249's lavapipe figure and is left
as that session recorded it; this session measured **237 of 239 on hardware**, the two failures
being the `dc_enc619_dawn_*` pair the correction below pins to the unmodified tree.
**Verified at** `ENC-1253 HEAD`, 2026-09-20 — counted statically from `core/CMakeLists.txt`
(239) and empirically from a real default configure in the ENC-1253 worktree (192, all passing),
giving a gap of **47**. Executable counts are carried forward from the ENC-1249 measurement
(`build-dawn` 239 against `build` 190); no Dawn build was made in this worktree, which is itself
this entry's point — ENC-1253's renderer change (`DawnTextSdfBackend`, §C0) is inside the 47 and
was verified by a browser capture rather than by `ctest`.
**Verified at** `d66e500` + the ENC-1432 branch, 2026-10-03 — counted statically from
`core/CMakeLists.txt` (**249**) and empirically from a real default configure in the ENC-1432
worktree (**197**, all 197 passing), giving a gap of **52**; executable counts re-measured in
this worktree, `build-dawn` (**246**) against `build` (**195**). This is the first stamp in a
while made from a **real Dawn build**: `ctest --test-dir build-dawn` ran **249 of 249** green on
Dawn/Vulkan lavapipe, which is also the run that proved ENC-1432's five new tests (§C7) — and
every one of those five is inside the 52, so the default build proves none of them. Two
corrections carried by this stamp: the left-hand number was already **197**, not the 196 stated
since ENC-1265, so Q6's `declared - registered = gap` identity was red on `main` by one; and the
`if (DC_HAS_DAWN)` range moved from `1916-2489` to `1986-2636` — **re-derive it, never quote it**.
**Verified at** `6d03295` + the ENC-1680 branch, 2026-11-30 — ENC-1680 added one default-build
test (`dc_enc1680_buffer_delete`), taking the pair to **198/250** with the gap UNCHANGED at **52**
(`grep` counts above, measured in the ENC-1680 worktree; default `ctest` 198/198 green). The
`DC_HAS_DAWN` block moved to `1994-2644` and still holds exactly 52 `add_test(`. No Dawn build
was made, so the executable counts are carried forward from ENC-1432.
**Restamped** on the ENC-1691 branch (base `5bef275`), 2026-11-30 — ENC-1691 added one
default-build test (`dc_enc1691_instruction_registry`), taking the pair to **199/251** with the
gap UNCHANGED at **52**; default `ctest` 199/199 green. The `DC_HAS_DAWN` block moved to
`2007-2657` and still holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1709 branch (base `d113b65`), 2026-11-30 — ENC-1709 added one
default-build test (`dc_enc1709_validator_parity`), taking the pair to **200/252** with the
gap UNCHANGED at **52**; default `ctest` 200/200 green. The `DC_HAS_DAWN` block moved to
`2021-2671` and still holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1692 branch (base `b877ca5`), 2026-11-30 — ENC-1692 added three
default-build tests (`dc_enc1692_catalogue` and its two negative controls
`dc_enc1692_negctl_mutate_{doc,schema}`), taking the pair to **203/255** with the gap UNCHANGED
at **52**; default `ctest` 203/203 green. The `DC_HAS_DAWN` block moved to `2049-2699` and still
holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1693 branch (base `2316a52`), 2026-11-30 — ENC-1693 added one
default-build test (`dc_enc1693_manifest_scene`), taking the pair to **204/256** with the gap
UNCHANGED at **52**; default `ctest` 204/204 green. The `DC_HAS_DAWN` block moved to `2059-2709`
and still holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1711 branch (base `9ab52f3`), 2026-11-30 — ENC-1711 added one
default-build test (`dc_enc1711_layout_pane`), taking the pair to **205/257** with the gap
UNCHANGED at **52**; default `ctest` 205/205 green. The `DC_HAS_DAWN` block moved to `2071-2721`
and still holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1697 branch (merged with `cc5c2d6`), 2026-11-30 — ENC-1697 added two
default-build tests (`dc_enc1697_fit_policies`, `dc_enc1697_fit_precision`), taking the pair to
**207/259** with the gap UNCHANGED at **52**; default `ctest` 207/207 green. The `DC_HAS_DAWN`
block moved to `2087-2737` and still holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1710 branch (merged with `main` at `316c585`), 2026-11-30 — ENC-1710
added two default-build tests (`dc_enc1710_incremental_append`, `dc_enc1710_append_bench`),
taking the pair to **209/261** with the gap UNCHANGED at **52**; default `ctest` 209/209 green.
The `DC_HAS_DAWN` block holds exactly 52 `add_test(` (block at `2105-2755`). No Dawn build was made.
**Restamped** on the ENC-1695 branch (base `44bb322`), 2026-11-30 — ENC-1695 added one
default-build test (`dc_enc1695_source_stream`), taking the pair to **210/262** with the gap
UNCHANGED at **52**; default `ctest` 210/210 green. No Dawn build was made.
**Restamped** on the ENC-1698 branch (merged with `main` at `95b6213`), 2026-11-30 — ENC-1698
added one default-build test (`dc_enc1698_follow_viewport`), taking the pair to **211/263** with
the gap UNCHANGED at **52**; default `ctest` 211/211 green. The `DC_HAS_DAWN` block holds exactly
52 `add_test(` (block at `2127-2777`). No Dawn build was made.
**Restamped** on the ENC-1696 branch (merged with `main` at `c127091`), 2026-11-30 — ENC-1696
added one default-build test (`dc_enc1696_axes`), taking the pair to **212/264** with the gap
UNCHANGED at **52**; default `ctest` 212/212 green. The `DC_HAS_DAWN` block (guard at line 2141)
still holds exactly 52 `add_test(`. No Dawn build was made.
**Restamped** on the ENC-1721 branch (merged with `main` at `36ea9bd`), 2026-11-30 — ENC-1721
added one default-build test (`dc_enc1721_consume_rule`), taking the pair to **213/265** with
the gap UNCHANGED at **52**; default `ctest` 213/213 green. No Dawn build was made.
**Restamped** on the ENC-1717 branch (merged with `main` at `d0b1d4b`), 2026-11-30 — ENC-1717
added one default-build test (`dc_enc1717_discovered_space`), taking the pair to **214/266** with
the gap UNCHANGED at **52**; default `ctest` 214/214 green. No Dawn build was made.

---

## DC-L02 — `dc_json_host --png` captures can never contain text 🔴

**Claim.** A one-shot PNG is the chart **minus every title, axis label and legend**. This is by
design and is not an ordering bug: moving the `writeTextOverlay()` call above the `--png` early
return does not fix it.

**Two independent mechanisms**, either of which alone is sufficient:

1. **`writeTextOverlay` rasterizes nothing.** It serializes a `TEXT` protocol record to stdout
   for the *browser client* to composite as DOM (`core/src/host/JsonHost.cpp:64`, writing at
   `:92-95`). Zero pixels are produced, so there is nothing for a PNG to contain.
2. **`textSDF@1` is not registered in this host.** `JsonHost` builds its backend with no glyph
   atlas — `core/src/host/JsonHost.cpp:340` calls `std::make_unique<DawnHostBackend>()` against
   the `atlas = nullptr` default at `:146-147`. The text backend is only created when an atlas
   exists (`core/src/gpu/DawnSceneRenderer.cpp:96-97`) and only registered when it was created
   (`:154-155`, the one conditional among ten pipelines). A draw item whose pipeline has no
   registered backend is **silently skipped** — no warning, no error, no `else`
   (`core/src/gpu/DawnSceneRenderer.cpp:391-398`).

So even a chart that authored real `textSDF@1` geometry renders textless here.

**Re-check.**
```bash
sed -n '436,465p' core/src/host/JsonHost.cpp                  # --png returns before writeTextOverlay
sed -n '146,147p'  core/src/host/JsonHost.cpp                 # DawnHostBackend(atlas = nullptr, ...)
sed -n '154,155p'  core/src/gpu/DawnSceneRenderer.cpp         # textSDF@1 registered only if textSdf_
sed -n '391,398p'  core/src/gpu/DawnSceneRenderer.cpp         # unregistered pipeline => silently skipped
dc_json_host --help                                           # states it outright
```
The same design intent, stated where it originated:
`core/demos/live_server.cpp:579-580` — *"Text labels are suppressed below (drawn by the HTML
overlay), so no GlyphAtlas is wired into the renderer."*

**Do not read a textless capture as a rendering bug.** 76 of the 277 authoring-trial writeups
record it as one (`grep -rl 'Text labels invisible in PNG capture' docs/trials/*.md | wc -l`
→ `76`). That is the cost of this not having been written down.

**Status.** Deliberate. The ENC-992 session demonstrated it with pixels — charts with and
without their `textOverlay` came out byte-identical — but **that evidence is not reproducible
from the repo**: no test or script was committed, and the measurement was taken at a reduced
320×240 because of DC-L03. Treat the source mechanism above as the proof; treat the pixel
counts as a session observation recorded in `6684a00`'s commit message.

**Ticket.** [ENC-992](https://linear.app/encultured/issue/ENC-992) — documented, closed as
intended behaviour. See also `CHART_AUTHORING.md` §"Text and static captures (ENC-992)".

**Verified at** `6684a00`, 2026-09-14 — both mechanisms traced in source; `6684a00` itself is
documentation-only (`git show --stat 6684a00` → 4 files, all docs/comments), so nothing about
the behaviour changed when it was written down.
**Restamped** under ENC-1680, 2026-11-30 at `6d03295` + that branch, which edits `JsonHost.cpp`
(+5 lines, a buffer-delete hook after `cp.setIngestProcessor`). The first `sed` range was
**already stale before it** — at `6d03295` `402-430` landed on `syncAllGpuBuffers`, not the
`--png` return — and now reads `436-465`: the ENC-992 comment at 441, `writeTextOverlay` at 465.
`146-147` (`atlas = nullptr`) is above the insertion and unmoved. Re-derive, do not quote.

---

## DC-L03 — `--png` does one GPU round trip per pixel ✅ *(RETIRED — fixed by ENC-1093)*

**Retired 2026-09-14**, the day it was written, by ENC-1093 (`7169457`). Kept in place rather
than deleted, and kept here rather than moved to §R, because §R holds the *previous* document's
`L*` ids — this is the first `DC-L*` entry to fall, and the point of §H is that a falsification
is visible where the claim was.

**What the claim said.** `DawnHostBackend::render` read the framebuffer one pixel at a time, so
a 900×600 capture cost 540,000 blocking round trips and exceeded 300 seconds. That was true and
the mechanism was correctly traced: each `readPixel` copied the *entire* texture to extract four
bytes, as `DawnDevice.cpp:1653` admits in its own comment.

**What fixed it.** Exactly the remedy this entry named — `JsonHost.cpp` now calls
`DawnDevice::readFramebufferRGBA()` (ENC-503), one copy and one map, which every other readback
caller already used. `core/demos/dawn_server_util.hpp` carried the same loop and got the same
change. 56 insertions, 9 deletions.

**Measured, which this entry could not be.** 900×600, `charts/072-polar-rose.json`:

| adapter | before | after | speedup |
|---|---:|---:|---:|
| NVIDIA RTX 3070 Ti (Mesa NVK) | 302.0 s | 1.399 s | **216×** |
| llvmpipe / lavapipe | 516.8 s | 1.397 s | **370×** |

Output proven unchanged: five 900×600 charts sha256-identical as PNGs **and** as raw FRME
frames (2.16 MB of raw RGBA each, no encoder in between, so row order, alpha and 256-byte row
padding are proven directly). `dc_gallery`'s five PPM cards identical too, 207.9 s → 1.42 s.

**Two corrections this retirement carries** — both bear on entries that remain:

- **This box is not lavapipe.** Dawn's default adapter here is a real NVIDIA RTX 3070 Ti via
  Mesa NVK. The ">300 s" figure above was a lavapipe measurement presented as the general case;
  hardware was 302 s, so the conclusion held, but *this entry's* environment label was wrong.
  DC-L01 is not affected: it pins the adapter explicitly with
  `VK_ICD_FILENAMES=.../lvp_icd.x86_64.json` and says "on lavapipe" in words — it was right, and
  this correction is only about the figure in the paragraph above.
- **The Dawn suite is 229/231 on hardware, not 231/231.** `dc_enc619_dawn_fft` and
  `dc_enc619_dawn_marching_squares` fail identically on the *unmodified* tree
  (`maxRelErr=4.485e-03` against a `1e-3` tolerance) and pass under lavapipe. Pre-existing, in
  GPU *compute*, unrelated to readback. DC-L01 already scopes its 231/231 to lavapipe correctly;
  what is new here is that the *hardware* number was never measured until now, and it is 229.

**Re-check.**
```bash
grep -n 'readFramebufferRGBA(' core/src/host/JsonHost.cpp   # a real CALL (~:182) => fixed
grep -c 'for (int y' core/src/host/JsonHost.cpp             # the per-pixel loop survives only as fallback
```

**Ticket.** [ENC-1093](https://linear.app/encultured/issue/ENC-1093) — merged `7169457`.

**Verified at** `7169457`, 2026-09-14 — retirement confirmed by the managing session against
merged main, independently of the implementing agent.

---

## DC-L04 — `setDrawItemGradient` renders nothing 🟠

**Claim.** `setDrawItemGradient` (linear or radial) is **accepted with `ok:true`** and has **no
effect on any rendered pixel**. The item draws in its flat base colour. This is true of the
native Dawn renderer, not merely of the WASM build.

**Where it dies.** The command parses (`core/src/commands/CommandProcessor.cpp:199` →
`:1345`; they were `:171`/`:1275` before ENC-1680 inserted a buffer-delete hook above both) and the state is stored on the DrawItem (`core/include/dc/scene/Types.hpp:130-136`:
`gradientType`, `gradientAngle`, `gradientColor0/1`, `gradientCenter`, `gradientRadius`). It is
then faithfully round-tripped by the serializer, the reconciler and the scene document — and
read by **no renderer backend at all**. All 13 Dawn backends live under `core/src/gpu/`
(registered `core/src/gpu/DawnSceneRenderer.cpp:143-156`) and not one of them touches a
gradient field. `core/src/gl/` no longer exists; Dawn is the only renderer.

**Re-check.** This is the whole argument in one command:
```bash
grep -rl 'gradientType\|gradientAngle\|gradientColor\|gradientCenter\|gradientRadius' \
     core/src/gpu/ | wc -l        # 0   — no renderer backend reads gradient state
strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -ci gradientType   # 0
```
If the first command ever returns non-zero, a backend started consuming it — re-verify and
retire this entry.

**Workaround — use `triGradient@1`.** Per-vertex colour interpolation gives true linear and
radial gradients today. Beware the near-collision in names: `DawnTriGradientBackend` implements
the `triGradient@1` *pipeline* and is unrelated to `setDrawItemGradient`; its own WGSL comment
(`core/src/gpu/DawnTriGradientBackend.cpp:46`) notes the uniform colour is unused because
colour is per-vertex.

**One real consumer exists**, which is why the command was ever added:
`core/src/export/SvgExporter.cpp` (`buildGradientDef`, `:175,181,204,241,443`). Gradients are
genuine in SVG output and inert on the GPU.

**Ticket.** None. Either wire it in the Dawn backends or delete the command — but it should not
keep returning `ok:true` for a no-op.

**Verified at** `6684a00`, 2026-09-14 — command traced parse → storage → consumers; zero reads
under `core/src/gpu/`; zero `gradientType` strings in the committed wasm.
**Restamped** under ENC-1680, 2026-11-30 at `6d03295` + that branch — the `core/src/gpu/` grep
still returns **0**. Correction: `strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -c
gradientType` is **1**, not 0, and was already 1 in the artifact at `6d03295` — it is the JSON
key literal the command parser reads, which is §C7's point (`strings` is an Embind/literal test,
not a code-presence test). Nothing reads it in a renderer.

---

## DC-L05 — Raw `framebuffer()` bytes are bottom-up; every consumer must flip 🟠

**Claim.** The Dawn scene shaders negate clip-space Y in every backend, while
`DawnDevice::readFramebufferRGBA` is faithfully top-down. Net effect: an authored clip-Y-**up**
vertex lands in the **bottom** rows of `core.framebuffer()`. `putImageData` is also top-down, so
**a raw blit renders the scene upside down.**

**This is the residue of ENC-696, not a regression.** That ticket fixed the *symptom* at the one
place browser frames are painted — `EngineHost.blitFramebuffer` (**cited by symbol: its old
`:910-915` / `:894` pins now land on unrelated code**) — and its comment says plainly that the
real fix, normalizing the shader Y-negation and the C++ readback, was deferred because it needs
the Dawn golden PNGs re-baselined and the wasm rebuilt. So the convention is unchanged; each
consumer compensates on its own.

**Measured, not argued (ENC-717).** The direction claim above was re-demonstrated live against
the committed wasm, in headless Chrome on SwiftShader, using this repo's own
`packages/dc-wasm/examples/yaxis_orientation_verify.html` — a real WebGPU render
(`status=1 backend=WebGPU drawCalls=2`), a real `host.framebuffer()` readback, no mock and no
replay. An apex-**up** triangle authored directly in clip space (apex `y=+0.7`, base `y=-0.7`)
at 600x400 reads back as:

| | apex (clip `y=+0.7`) | base (clip `y=-0.7`) |
|---|---|---|
| **raw readback** — `row = (1+y)/2·H` | row **338** (predicted 340) | row **60** (predicted 60) |
| **after one row flip** — `row = (1-y)/2·H` | row **61** (predicted 60) | row **339** (predicted 340) |

Both hypotheses differ in **sign**, so this is decisive: the raw buffer is bottom-up and exactly
one flip puts it upright. It also settles a contradiction inside this repo —
`core/tests/parity_golden.hpp`'s `ORIGIN CONVENTION` block claims *"higher clip y ⇒ smaller row
index (toward the top)"*, i.e. an upright raw readback. **That is false**, and its goldens cannot
detect it because their probe pixel coordinates are baked from the same assumption.
**Corrected under ENC-1432**, which re-measured the convention on the *C++* path the goldens
actually use (`DawnSceneRenderer` + `DawnDevice::readPixel`, Dawn/Vulkan lavapipe) and got the
same rows this table gives for the browser — base **60**, apex **338** at 600x400 — then
re-derived all 63 probe coordinates and found that **none of them moves**: they were baked from
the real output all along. 22 probes in 8 scenes are convention-dependent and the other 41 pass
under either convention; `dc_parity_origin` and the `DC_GOLDEN_FLIP_READBACK` negative controls
are what keeps that true. See **§C7**.

**Consequence for new code.** **A third consumer that reads `core.framebuffer()` raw will render
inverted**, and the failure is silent on any vertically symmetric scene — which is how this
survived undetected until the only live demo stopped being an orientation-ambiguous line.

**This entry used to say "there are exactly two consumers today and both flip". Both halves were
wrong** — corrected under ENC-717, and the correction is the point of the re-check below.

- **The count is a floor, not a census.** The old re-check greps the literal string
  `core.framebuffer()` under `packages/dc-wasm/src --include='*.ts'`, so it cannot see the
  receiver spelled `host.` , the sibling `examples/` directory, the `HEAPU8` + `dcFramebufferPtr()`
  readers of the very same bytes, or anything outside this repo. Counting *raw readers of the
  engine framebuffer* rather than that one literal gives **seven** on the JS side, not two.
- **"Both flip" is false.** `packages/dc-wasm/examples/yaxis_orientation_verify.html` deliberately
  does not (that is what makes it the instrument above). `core/wasm/dc_webgpu.html`,
  `core/wasm/dc_webgpu_all.html`, `apps/live-viewer/server.mjs` and `apps/live-viewer/src/App.tsx`
  do not flip and have no comment saying why — four **latent inversions**, each masked by a
  vertically symmetric test scene, exactly as this entry warns. Untriaged and unticketed here.
- **"They share the single `flipRowsRGBA` helper" is false.** Only `captureThumbnail` →
  `thumbnail.ts` uses it. `blitFramebuffer` has its own inline loop, and so do
  `examples/engine_host_demo.html` and the authoring corpus's `runner/gallery.html`. There are
  **four independent copies** of the same direction constant, not one shared one — which is the
  real hazard when the deep fix lands, because they have to come out in lockstep.
- **The pick is a consumer too, of coordinates rather than bytes (ENC-1873).** `pickAsync` takes a
  pixel of the presented (flipped) canvas and picks readback row `h-1-y`; before ENC-1873 it
  picked row `y`, so a click hit the vertical mirror of what was under it. No `framebuffer()` grep
  finds it — search `h - 1 - Math.round(y)` in `EngineHost.ts`. It must come out with the deep fix
  along with the byte flips.
- **The corpus is one of them, and it is outside this repo.** `specs/2026-06-21-dynacharting-authoring-corpus/runner/gallery.html`
  constructs `Module.DcEngineHost` by embind, never `@repo/dc-wasm` (zero imports, zero
  `blitFramebuffer` references), reads the framebuffer raw and flips it itself. **It therefore
  does not double-flip with ENC-696 and its flip must not be removed** — deleting it would invert
  all 48 corpus outputs, silently for the symmetric ones. That design record is
  `specs/2026-06-21-dynacharting-authoring-corpus/SPEC.md` §2 **D4** / §5 **Q1** (ENC-717).

**Re-check.** The old one-liner is retained as the *narrow* check; the wide one is what this
entry now claims.
```bash
# wide — every raw reader of the engine framebuffer, whatever the receiver is called
grep -rnI -E 'framebuffer\(\)|dcFramebufferPtr' . \
  --exclude-dir=node_modules --exclude-dir=.git --exclude-dir=build
git grep -n 'readFramebufferRGBA('
# every hit must either flip (flipRowsRGBA, or an fbH-1-y loop) or say in a comment why not
```

**Ticket.** None for the deep fix. [ENC-696](https://linear.app/encultured/issue/ENC-696)
(`d6b5acd`) fixed the blit only. `parity_golden.hpp`'s wrong origin note **is fixed** — ENC-1432,
§C7. The four latent inversions are ENC-1431, which ENC-1432 does not touch; note that its
population of seven is the **JS side only**. Counted on the C++ side, and counted carefully,
because the obvious grep over-reports as badly as the narrow one under-reports:

```bash
git grep -l 'readPixel\|readFramebufferRGBA' -- core apps packages | wc -l   # 49 files
git grep -l 'readPixel\|readFramebufferRGBA' -- core/tests | wc -l           # 30 of them
```

**49 is not 49 consumers.** It includes the declarations (`DawnDevice.hpp`, `GpuDevice.hpp`,
`DawnSceneRenderer.hpp`, `DawnPostProcess.hpp`, `DawnWindowContext.hpp`, `ChartSnapshot.hpp`),
the definition (`DawnDevice.cpp`), one internal user (`DawnPickBackend.cpp`), a `CMakeLists.txt`
comment and a `README.md`. Subtract those and the **raw-consumer** population is:

- **30 under `core/tests`** — 29 `.cpp` test files plus the shared `parity_golden.hpp` harness;
- **9 elsewhere** — `core/src/host/JsonHost.cpp`, `core/demos/dawn_server_util.hpp`,
  `core/demos/dawn_window_demo.cpp`, `core/src/gpu/DawnWindowContext.cpp`, the three
  `core/wasm/` hosts (`dc_engine_host.cpp`, `dc_webgpu.cpp`, `dc_webgpu_all.cpp`), and on the JS
  side `packages/dc-wasm/src/{EngineHost,wasm}.ts`.

**39 raw consumers, then — not 7, and not 49.** ENC-1432 classified two of them:
`d79_dawn_json_host`'s four probes are convention-blind (*derived*, not measured — it does not
use this harness, so the knob cannot reach it), and the whole pick path is convention-blind
(*measured*, via the query-mirror instrument). The other 37 are unclassified.

**Verified at** `376d545`, 2026-09-23 (ENC-717) — direction re-measured live (table above);
consumer census re-derived across the whole worktree plus the corpus, not from the narrow grep.

---

## DC-L06 — `applyControl` rejections are visible but still ignorable 🟠

**Claim.** A rejected control no longer vanishes — but `applyControl` still **does not throw**,
so a caller that ignores the return value gets a chart that draws nothing plus a console
warning. Author bugs still present as "nothing rendered".

**What ENC-701 (`181c305`) fixed.** Rejections now route through
`recordControlRejection` (`packages/dc-wasm/src/EngineHost.ts:227-244`) at all three call sites
(`:296`, `:539-541`, `:869-870`): they fire `onControlRejected` if supplied, else `console.warn`,
and are always recorded on `getLastErrors()`. Regression test:
`packages/dc-wasm/src/EngineHost.rejections.test.ts` (4 cases).

**Four residuals that keep this an active limitation:**

1. **Nothing throws.** `applyControl` returns `{ ok: true } | { ok: false; error: string }`
   (`EngineHost.ts:513-515`). Ignoring it is still the path of least resistance — and the
   first-party authoring helper does exactly that: `packages/dc-wasm/src/chart/text.ts:252`
   calls `target.applyControl(step.command)` and discards the result.
2. **`console.warn` is the default**, which is invisible in a headless runner, in CI, and in the
   corpus runner unless console is explicitly captured.
3. **The raw Embind surface is unchanged.** `core/wasm/dc_engine_host.cpp:186` returns a plain
   `DcControlResult` (re-derived under ENC-1680; the `:565` that stood here had already drifted). Driving the module directly — as `validate-node.mjs` does — gets no
   warning at all.
4. **Before the module is ready, rejections are reported as success.** Buffered commands
   `return { ok: true }` unconditionally (`EngineHost.ts:533-536`) and only surface on drain. So
   `{ok:false}` is not a reliable signal *at call time*.

**Do this in product code.** Pass `onControlRejected` and fail loudly; count rejects and treat
`rejects > 0` as a failed render rather than a warning.

**Re-check.**
```bash
sed -n '227,244p' packages/dc-wasm/src/EngineHost.ts    # warn-by-default, no throw
sed -n '533,536p' packages/dc-wasm/src/EngineHost.ts    # pre-ready commands return {ok:true}
npx vitest run packages/dc-wasm/src/EngineHost.rejections.test.ts
```

**Ticket.** None for the residuals.

**Verified at** `5ac198a`, 2026-09-14 — all four residuals read in source and unmoved by
ENC-984 (its insertion is below both `sed` ranges); regression test run green as part of
`pnpm test` (18 files, 185 tests — ENC-984 adds `EngineHost.sceneDocument.test.ts`).

---

## DC-L07 — The raw Embind `pick` is not the pick API you want 🟡

**Claim.** On the raw `DcEngineHost` WASM object, `pick` takes **four** arguments in the order
**`(w, h, x, y)`** — width and height *first* — and returns a **`Promise`**, not an int, because
the module is built with `-sASYNCIFY=1`. Calling any other host method before that promise
settles hard-aborts the runtime with *"cannot have multiple async operations in flight at
once"*. `renderPick` is **not** exported.

**Use the TS wrapper instead.** `@repo/dc-wasm`'s `EngineHost` has had the ergonomic form since
ENC-506: `pick(x, y): PickResult` (`packages/dc-wasm/src/EngineHost.ts:641`) and
`async pickAsync(x, y)` (`:726`). Higher still, `attachInteraction()` (ENC-634/639/640) wires
pointer events straight to hover/selection/brush signals and is what you almost certainly want.

**The one gotcha that survives in the wrapper:** `pick(x, y)` returns the **last known** result
synchronously and kicks off an async refresh, so it returns `null` until the first pick
completes and is **one frame stale** thereafter. Fine for pointer-move polling; wrong for a
single authoritative hit test — use `pickAsync` there.

**Re-check.**
```bash
sed -n '553,559p' core/wasm/dc_engine_host.cpp                            # double pick(int w, int h, int x, int y)
grep -n 'function("pick"' core/wasm/dc_engine_host.cpp                    # the only pick export
strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -c renderPick    # 0
```

**Not reproducible under node**, and this matters: `pick` returns 0 there because there is no
WebGPU device (`ensureRenderer()` fails, `core/wasm/dc_engine_host.cpp:555`), not because the
pick path is unwired. `packages/dc-wasm/scripts/validate-node.mjs:6-7` says so; the browser
harness is `examples/engine_host_demo.html`. **A zero from node is not evidence about picking.**
See §C3 — this exact confusion produced a wrong diagnosis once already.

**Ticket.** None. Export `renderPick` / document the raw contract if the raw surface is ever
meant to be used directly.

**Verified at** `5ac198a`, 2026-09-14 — re-run in the ENC-984 worktree, which edits
`dc_engine_host.cpp` (+1 line above `pick`, bindings block now `584-624`) **and rebuilds the
committed wasm**. `renderPick` is still absent from the rebuilt artifact: adding an export does
not drag in neighbouring symbols.
**Restamped** under ENC-1680, 2026-11-30 at `6d03295` + that branch, which edits
`dc_engine_host.cpp` (+15 lines in the constructor) and rebuilds the committed wasm: `pick` is now
at `553`, its `ensureRenderer()` guard at `555` (both already past the old `429`/`431` before this
branch); the `function("pick"` grep still finds the one export; `renderPick` strings: **0**.

---

## DC-L08 — Layout and hierarchy algorithms exist, and you cannot reach them 🟡

**Claim.** The C++ core contains a real **squarified treemap** (Bruls et al.) plus `stratify`,
`partition`, `pack`, `dendrogram` and `sankey`
(`core/{include/dc,src}/transform/transforms/`, ENC-618a `fe0e4c7`), and a label
**`CollisionSolver`**, `LayoutGrid`, `Anchor` and `LayoutInteraction`
(`core/{include/dc,src}/layout/`). **None of them is reachable from the JSON command surface or
the browser**, so in practice layout is still entirely on the consumer — but for a different
reason than "the engine has no layout".

**Three independent proofs of unreachability:**

1. **No op-string dispatch.** The literal `"treemap"` occurs in no dispatch — only its own
   accessor (and an absence assertion in `dc_engine_host.sections.test.ts`). Since ENC-1709 the
   manifest's transform ops are registered instruction units (`core/src/manifest/instructions/Transform*.cpp`):
   `transform.{filter, formula, window, bin, aggregate, sort, stack, sample, join, lookup,
   customCompute}@1` and no hierarchy op. (Before ENC-1709 the same list lived in
   `ManifestValidator::buildNode`, which no longer exists.) Exposing one is now one new unit file
   plus one line in `Builtins.cpp`.
2. **`createTransform` is a different concept entirely** — affine 2D
   (`core/src/commands/CommandProcessor.cpp:619`, `:644`), with no `op` field. Passing
   `{"cmd":"createTransform","op":"treemap"}` returns `ok:true` and silently creates an identity
   transform.
3. **Not in the shipped wasm**, because nothing reaches it — confirmed at the archive level by
   **DC-L-1112**: every `transform/transforms/` (17 TUs) and `layout/` (5) member is among the
   132 of `libdc.a`'s 148 that wasm-ld never extracts. The `strings … | grep -ci treemap` row
   below agrees, but only because `Treemap::op()` returns `"treemap"` as a literal — `strings`
   is an Embind-name test, not a code-presence test (**§C7**).

Likewise four of the six layout headers have **zero** non-test callers — they are tested and
otherwise unused.

**Re-check.**
```bash
grep -rn '"treemap"' core packages --include='*.cpp' --include='*.hpp' --include='*.ts' \
  | grep -v node_modules            # 2 hits: its own op() + an absence assertion in a wasm test
ls core/src/manifest/instructions/ | grep '^Transform'   # the registered ops; no hierarchy op
strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -ci treemap       # 0
# non-test, non-self includers of each layout header:
for h in CollisionSolver LayoutGrid Anchor LayoutInteraction PaneLayout LayoutManager; do
  n=$(grep -rl "dc/layout/$h.hpp" --include='*.cpp' --include='*.hpp' core/ \
      | grep -v '^core/tests/' | grep -v "/layout/$h\." | wc -l)
  printf '%-20s %s\n' "$h" "$n"
done
# CollisionSolver 0 · LayoutGrid 0 · Anchor 0 · LayoutInteraction 0 · PaneLayout 8 · LayoutManager 2
```
(`PaneLayout.hpp` and `LayoutManager.hpp` *are* used — 8 and 2 non-test includers. It is the
other four that are stranded.)

**Genuinely absent — still on you.** Text wrapping: `layoutText`
(`core/include/dc/text/TextLayout.hpp:14`) is a single-line advance loop with no newline
handling, no `maxWidth` and no wrap, and the TS `TextDrawSpec`
(`packages/dc-wasm/src/chart/text.ts:66-78`) carries no width budget. ENC-715's `drawText`
helper did not change this. Force-directed layout does not exist in any form — the only mention
is aspirational, in a comment at `core/include/dc/transform/StreamingScheduler.hpp:15`.

Also: `packages/authoring-kit/src/packing.ts` is **not** a layout module despite the name — it
is vertex-buffer byte packing (ENC-714).

**Ticket.** None. Either expose the hierarchy transforms through the manifest op dispatch or
mark them explicitly as internal/unshipped.

**Verified at** `d66e500`, 2026-10-03 (ENC-1112; previously `5ac198a`, 2026-09-14) — the whole
`Re-check` block re-run unchanged: 1 hit for `"treemap"` (`Treemap.hpp:51`, its own `op()`),
`strings … | grep -ci treemap` = 0, and the six includer counts still
`0 0 0 0 8 2`. Additionally confirmed by the ENC-1112 census, which does not depend on `strings`:
all 17 `transform/transforms/` and all 5 `layout/` TUs are among the 132 `libdc.a` members
wasm-ld never extracts. A rebuild that adds one export does not resurrect unreachable code —
only a reference does.
**Restamped** on the ENC-1709 branch (base `d113b65`), 2026-11-30 — proof 1 rewritten: the op
dispatch it cited (`ManifestValidator::buildNode`) became registered transform units, still with
no hierarchy op. The `"treemap"` grep now finds **2** hits, the second
`packages/dc-wasm/wasm/dc_engine_host.sections.test.ts:108`, a test asserting `treemap` is
ABSENT from the wasm (it predates ENC-1709). The `strings` and includer rows were not re-run.

---

## DC-L09 — The authoring-trials corpus is frozen and predates the current renderer 🟡

**Claim.** `docs/trials/` — **277** writeups, 645 files — was last touched on **2026-04-28**,
which is **139 days** and **98 commits to `core/`** before this entry was written. It is the
de-facto record of what the engine can draw, and it describes an engine that no longer exists.

**Concretely mis-calibrating.** 76 of the 277 writeups record "Text labels invisible in PNG
capture" as a defect; that is DC-L02, deliberate and now documented. Trials also predate
`lineAA@1` becoming the default line pipeline (ENC-993, `6a6f3d4`, 2026-09-14) and the
per-instance-colour pipelines reaching the browser (ENC-713, `9f1d2c9`).

**Re-check.**
```bash
ls docs/trials/*.md | wc -l                                              # 277
git log -1 --date=short --pretty='%ad' -- docs/trials                    # 2026-04-28
git rev-list --count "$(git log -1 --format=%H -- docs/trials)"..HEAD -- core/   # 98
```

**Treat a trial writeup as a dated observation, not as current behaviour.** Where a trial
contradicts this file, this file is newer by construction.

**Ticket.** None for a regeneration.

**Verified at** `6684a00`, 2026-09-14 — counts produced by the commands above.

---

## DC-L10 — Exporting a Scene as a SceneDocument is lossy in four specific places 🟠

**Claim.** `getSceneDocument()` / `dc::sceneToDocument` (ENC-984) export a `SceneDocument` from
the live `Scene`. The extraction itself is faithful for every field the document schema has a
slot for — pinned field-by-field, and for **every** `blendMode` / `anchorPoint` / `gradientType`
/ vertex-format spelling, by `dc_enc984_scene_export`. But **save → restore is not the identity
function**, in four places, and one of them is invisible to the obvious test.

**1. `viewports`, `textOverlay`, `bindings` always come back empty.** They are *document-only*
declarations. `SceneReconciler::reconcile` never applies them to the `Scene` (grep: 0 hits) —
hosts read them straight off the parsed document instead (`JsonHost` emits `textOverlay` as a
`TEXT` protocol message; `BindingEvaluator` takes `DocBinding` values directly). Nothing in a
`Scene` can reconstruct them. **`DocViewport` is the one that bites**: it holds the
`xMin/xMax/yMin/yMax` data-space window and the pan/zoom/link flags, so a naive "export the
scene to save the view" **does not save the view**. The affine `DocTransform` the pan/zoom
currently drives *is* exported, so the visible framing survives; the declared data window and
the interaction policy do not.

**2. Geometry bounds have no field in the schema.** `boundsMin`/`boundsMax`/`boundsValid` are
live Scene state — `DawnSceneRenderer.cpp:359` frustum-culls on them — set by the real
`setGeometryBounds` command. `DocGeometry` has no slot, so they cannot be exported at all. Note
the *older* D45 `dc::serializeScene` (`core/src/session/SceneSerializer.cpp:156-166`) **does**
carry them: this dialect is less faithful here, which is the reason the ENC-984 helper is named
`serializeSceneAsDocument` rather than overloading `serializeScene`.

**3. A stale value behind a cleared flag is exported but not restored.** Two reachable cases,
both with `reconcile.ok == 1`:

  * `setDrawItemGradient type:"none"` clears the type and leaves `angle`/`center`/`radius` in
    the Scene. The export carries them; the reconciler only emits `setDrawItemGradient` when the
    type is non-empty → `gradientAngle 1.25 → 0`, `gradientCenter [0.25,0.75] → [0.5,0.5]`,
    `gradientRadius 0.875 → 0.5`.
  * `setPaneClearColor enabled:false` clears only `hasClearColor` and leaves the colour. The
    export carries it; `reconcilePanes` only emits `setPaneClearColor` when the document says
    `hasClearColor` → `clearColor [0.5,0.25,0.125,1] → [0,0,0,1]`.

  In both, **`sceneToDocument` is not the culprit** — it exports what the Scene holds. The loss
  is in `SceneReconciler`, so it predates ENC-984 and applies to any document restore.

**4. …and in `compact` mode that loss is SILENT.** Compact omits fields at their default on
*both* sides, so the same round trip reports byte-identical output while the values are gone. An
equality check cannot see a field that neither side serialized. This is why
`dc_enc984_scene_export`'s round-trip assertion is scoped to the states it builds and explicitly
does **not** claim general losslessness; `test_known_lossy_round_trips` pins all four cases,
including the compact-mode false positive.

**Re-check.**
```bash
# 1 — the three document-only sections, and the reconciler that never applies them
node -e 'const m=await import("./packages/dc-wasm/wasm/dc_engine_host.js");
const M=await m.default(), h=new M.DcEngineHost();
h.applyControl(JSON.stringify({cmd:"createPane",id:1,name:"p"}));
const d=JSON.parse(h.getSceneDocument(false));
console.log("viewports",JSON.stringify(d.viewports),"textOverlay",JSON.stringify(d.textOverlay),
            "bindings",JSON.stringify(d.bindings));' --input-type=module
# -> viewports {} textOverlay {"fontSize":12,"color":"#b2b5bc","labels":[]} bindings {}
#    present in the schema, empty of content; the textOverlay is the struct default.
grep -c 'viewports\|textOverlay\|bindings' core/src/document/SceneReconciler.cpp   # 0

# 2, 3 and 4 — all pinned as executable assertions
ctest --test-dir build -R dc_enc984_scene_export --output-on-failure
# -> [enc984] known-lossy cases are pinned, not papered over ... all tests passed
```

**Workaround.** Keep the document you applied. A host that got its scene from
`parseSceneDocument` already holds the `viewports` / `textOverlay` / `bindings` it parsed; merge
those sections back into the exported document before saving. A host that built its scene from
commands never had them and must track them itself. For case 3, re-issue the clearing command
after restore. For case 2, use the D45 `dc::serializeScene` if bounds are what you need.

**Ticket.** None for the deep fix (it needs the Scene to own the three declarations, or the host
to own a document alongside the Scene, plus reconciler changes for case 3). Relevant to
[ENC-949](https://linear.app/encultured/issue/ENC-949) (view-state persistence — this entry is
why "serialize the scene" is not sufficient for it) and
[ENC-986](https://linear.app/encultured/issue/ENC-986) (snapshot/restore).

**Not a limitation, by design:** buffer **bytes**. The document carries each buffer's
`byteLength` and you read the contents with `getBufferBytes(id)`. Structure and bytes are
separate calls on purpose.

**Verified at** `5ac198a`, 2026-09-14 — the node snippet and the grep run in the ENC-984
worktree against the rebuilt wasm; cases 2/3/4 reproduced standalone against `libdc.a` and then
pinned as test assertions. Stamped at `5ac198a` and not at its parent on purpose: the `ctest`
line above only produces the shown output once `test_known_lossy_round_trips` exists, and a
stamp naming a commit where the command does not yet hold is exactly the defect this entry's
own PR had to fix in five other entries.

---

## DC-L11 — A manifest `arc` mark is centred at the clip origin, and is an ellipse 🟠

**Claim.** `ArcOptions` — the polar centre and the chord count for `Mark::Arc` — is a
**defaulted parameter that no production caller ever passes**. Both call sites,
`Manifest::build` and `InteractionRuntime::compileAll`, stop at `lineStyle`. So every `arc`
mark the encode pass draws (`Mark::Arc`; no manifest instruction reaches it — see the ENC-1709 restamp) is pinned to
`polar.centerX/centerY = 0,0`, and there is no manifest key that moves it.

Worse, `polarToClip` maps `(theta, r)` to `cx + r*cos(theta), cy + r*sin(theta)` in **clip**
units on **both** axes, and clip units are not square. On any viewport that is not 1:1 a polar
"circle" comes out stretched to exactly the viewport's aspect ratio — measured below at 2.000
on a 1200x600 target. The two headless demo servers sidestep this by computing `pieRadiusX` and
`pieRadiusY` separately from `W` and `H` (`showcase_server.cpp:617`, `dashboard_server.cpp:718`)
and tessellating pie geometry by hand, never touching `Mark::Arc` — which is the tell.

**Why it bites.** The arc mark looks fully wired: the validator knows `"arc"`, the encode pass
compiles it, `dc_enc613_dawn_polar_arc` renders it green. What none of that exercises is the
manifest path — nor the browser, which does not carry the encode pass at all (check 5 below); because the corpus contains no `arc` chart at all (`grep -l '"arc"' charts/*.json`
-> nothing; `charts/072-polar-rose.json` is precomputed vertex data, not an arc mark). The first
person to author a pie in a manifest gets one centred on the middle of the viewport whether they
want that or not, and egg-shaped unless their pane happens to be square.

**Re-check.**
```bash
# 1 — neither production caller passes ArcOptions (both stop at lineStyle)
grep -n -A3 'encodePass_.compile' core/src/manifest/Manifest.cpp
grep -n -A3 'encode_.compile'     core/src/interaction/InteractionRuntime.cpp
# -> ..., nullptr, md.lineStyle);   /   ..., /*rowIds=*/nullptr, s.lineStyle);

# 2 — the polar map carries no aspect term
grep -n -A4 'inline void polarToClip' core/src/encode/EncodePass.cpp
# -> outX = p.centerX + r * cos(theta);  outY = p.centerY + r * sin(theta);

# 3 — no manifest key reaches either field
grep -rn 'segmentsPerArc\|segmentsPerTurn\|PolarParams' core/src/manifest/
# -> (no output)

# 4 — and no chart in the corpus uses the mark
grep -l '"arc"' charts/*.json | wc -l        # -> 0

# 5 — the browser module does not contain the encode pass AT ALL. dc_engine_host
#     compiles 18 objects (the Dawn backends + the embind host) and links libdc.a;
#     nothing in it references EncodePass, so the archive member is never pulled.
strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -c 'lockstep broken'   # -> 0
strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -c 'triGradient@1'     # -> 1
# i.e. the PIPELINE names are in there (catalog + backends) and the compiler that
# feeds them is not. Rebuilding the wasm after changing EncodePass.cpp is the
# other half of the proof: ENC-995 did, and got a byte-identical artifact
# (sha256 3bb50045...8ec9 before and after).
```
Rendered proof of the aspect half, on the real Dawn path: a full-turn wedge with equal inner and
outer clip radii, drawn to a 1200x600 offscreen target, occupies **1140 px wide x 570 px tall,
aspect 2.000** — the viewport's aspect, exactly. The same geometry on 900x900 is 855 x 855.

**Working around it.** Pre-scale the radius per axis yourself, as both demo servers do, and
accept the clip-origin centre — or drive `EncodePass::compile` directly with an explicit
`ArcOptions` instead of going through `Manifest::build`. ENC-995 fixed the *chord count* half of
the default (it is now derived from the wedge span rather than a fixed 24), which is why this
entry is about the centre and the aspect and not about smoothness.

**Ticket.** None yet — `ArcOptions` needs a manifest surface, and `PolarParams` needs either an
aspect term or a documented "clip units, pre-scale yourself" contract.

**Verified at** `ENC-995 HEAD`, 2026-09-14 — greps 1-4 run in the ENC-995 worktree; the render
measurement from a `dc_gpu` harness against `build-dawn` on Vulkan/NVK. **Restamped** on the
ENC-1691 branch (base `5bef275`), 2026-11-30 — greps 1-4 re-run after the instruction-registry
port: `Manifest::build` still ends its `compile` call at `nullptr, md.lineStyle);`, no
`core/src/manifest/` file names `segmentsPerArc`/`segmentsPerTurn`/`PolarParams`, `polarToClip`
is unchanged and no chart uses `"arc"`. The registry did not add an `arc` unit: v0's
`Manifest::load` never accepted `"type":"arc"` (only `ManifestValidator` does), so under the
registry a manifest arc is an unknown instruction (`mark.arc@1`) — still true that no manifest
key moves the centre. The render measurement is carried forward.
**Restamped** on the ENC-1709 branch (base `d113b65`), 2026-11-30 — greps 1, 3 and 4 re-run,
unchanged. ENC-1709 put `ManifestValidator` on the same registry, so it no longer knows
`"arc"` either: **neither** manifest front-end accepts an arc mark (`mark.arc@1` is an unknown
instruction in both). The claim survives at the `EncodePass` level, which is where both call
sites still pass no `ArcOptions`; a `mark.arc@1` unit would have to surface them.

## DC-L12 — A candle6 `halfWidth` is a request, not the rendered width 🟡

**Claim.** Since ENC-1257 `instancedCandle@1` treats the per-instance `halfWidth` (candle6 byte
offset 20) as the author's *nominal proportion* and resolves the width it actually draws from
the bar pitch in PIXELS: `dc::resolveBarWidth` (`core/include/dc/render/BarSizing.hpp`) enforces
a **1px minimum inter-bar gap** and a **24px maximum body**, and caps the fixed-pixel wick by the
same budget. So `halfWidth` no longer maps one-to-one onto pixels, and two draws of the same
records at different viewport widths or zoom levels can render different body widths.

**Why it bites.** Authoring code that computes a `halfWidth` to hit an exact pixel width will be
overruled at the extremes — and only at the extremes. Inside the band (pitch between roughly 5px
and 30px) the authored value is returned unchanged, which is why every pre-existing scene in this
repo renders identically; you will meet this only on a very dense or a very sparse chart, i.e.
exactly where a naive value was wrong anyway. The resolution is host-side and per-draw, so it is
invisible in the buffer bytes: `getBufferBytes()` and `getSceneDocument()` still report the
authored `halfWidth`, and so does `SvgExporter` (`core/src/export/SvgExporter.cpp:517`), which
does **not** apply the rule — an SVG export of a dense candle chart still fuses.

**Re-check.**
```bash
cmake -B build && cmake --build build --target dc_enc1257_bar_sizing -j$(nproc)
./build/core/dc_enc1257_bar_sizing | grep -E 'candles-aapl (pre|post)-fix|live 55px'
#   candles-aapl pre-fix: pitch 4.5333 body 3.6267 gap 0.9067
#   candles-aapl post-fix: body 3.5333 gap 1.0000 halfClip 0.004417
#   live 55px pitch: body 24.000 gap 31.000
```
The first line is the authored width; the second is what is drawn.

**Working around it.** Nothing to work around if you want legible bars — that is the point. If
you need an exact pixel width, widen the config rather than fighting it: `BarSizingConfig` is a
defaulted parameter on every entry point, and passing `maxBodyPx` / `minGapPx` of your choosing
restores whatever behaviour you need. The rule never applies at all when the draw has no pitch
(a single bar), no viewport, or a degenerate transform.

**Ticket.** None for the engine. `SvgExporter` not applying the rule is a real gap and is
unowned.

**Verified at** `ENC-1257 HEAD`, 2026-09-19 — the command above was run in the ENC-1257
worktree and produced exactly the three lines shown; the pixel-level counterpart
(`dc_enc1257_dawn_candle_gap`, Dawn-gated) renders 10, 500 and the 156-bar candles-aapl
configuration and asserts one lit run per bar.

---

## DC-L13 — The axis domain is now measured; nothing in the engine draws it, and nothing frames the plot to it 🟠

**Claim.** As of ENC-1252 a chart can *state* a real domain — `DomainTracker`
(`packages/dc-wasm/src/chart/domain.ts`) folds the live dataplane records and the showcase
publishes the result on the overlay root (`data-dc-axis-domain`) and `window.__dcAxisDomain`.
Two halves of "the chart has an axis" are still missing, and they are missing in ways that are
easy to mistake for the domain being wrong:

1. **The axis MARKS are still a DOM/SVG overlay.** `apps/showcase/src/chrome/AxisOverlay.tsx`
   emits `<svg><line>/<text>`; no showcase manifest creates axis geometry and no `AxisRecipe`
   is reachable from the browser path. So any capture taken below the DOM — every
   `dc_json_host --png`, every engine framebuffer readback — has **no axis at all**, not merely
   no text. This compounds **DC-L02** rather than being covered by it: DC-L02 is about labels,
   this is about the spine, ticks and gridlines too.

2. **The measured domain does not drive the framing.** The data→clip `transform` is still a
   baked literal in each `view.json`, so the domain the axis states and the window the plot
   shows are independent numbers. Measured on `candles-aapl`: the stated x domain is
   **3.6 … 270.4** (267 real records) while the x-anchored window spans **150** index units, so
   ~44% of the stated domain is off-frame. `AxisOverlay` filters ticks outside the box, so the
   *visible* tick count silently drops — 5 of the requested 7 x ticks at 16 s of replay,
   observed in the running app (nvidia/ampere adapter, 2026-09-19). Every label shown is true;
   there are just fewer of them than the view asked for, and the axis does not say so.

3. **Most views still state a literal.** 3 of the 14 showcase views with `chrome.axes` declare
   an `axisDomain` (`candles-aapl`, `ohlc-bars`, `candle-overlays`); the other 11 keep their
   hand-typed `min`/`max` and are captions in exactly the sense
   `specs/2026-09-19-chart-quality-bar/SPEC.md` §1.3 describes. The report labels which is
   which (`source: "derived" | "literal"`), so this is visible rather than assumed — but it is
   not yet fixed.

**Why it bites.** A reader who sees the derived domain land and concludes "the axis works now"
will be wrong twice: the engine still draws nothing, and the numbers do not describe the frame.
The failure mode of (2) in particular *looks* like a domain bug — sparser ticks after a change
that was supposed to improve the axis — when it is the absent framing rule.

**Re-check.**
```bash
# 1 — RETIRED by ENC-1253: the engine draws the marks. The SVG overlay still
#     exists and is still on by default, but it is now a duplicate — these two
#     commands say the axis is engine-drawn:
grep -c 'EngineAxis' apps/showcase/src/chrome/useEngineAxis.ts    # -> >= 1
grep -rl 'AxisRecipe' apps/showcase/ --include=*.ts --include=*.tsx | wc -l   # -> 0 (still: the
#     browser path authors textSDF@1/lineAA@1 directly; the C++ AxisRecipe is unbound, ENC-990)

# 2 — the framing is still a literal, per view
grep -h '"transform"' apps/showcase/views/candles-aapl/view.json
# -> "transform": { "sx": 0.011333333, "sy": 0.10625, "tx": -0.895333333, "ty": -43.88125 },

# 3 — measured vs. literal, across the catalogue
grep -l 'axisDomain' apps/showcase/views/*/manifest.ts | wc -l              # -> 3
grep -l '"min": .*"format"' apps/showcase/views/*/view.json | wc -l         # -> 11
grep -l '"axes"' apps/showcase/views/*/view.json | wc -l                    # -> 14

# 4 — the domain itself is real and tracks the data (folds the committed captures)
npx vitest run apps/showcase/src/chrome/deriveAxes.test.ts                  # -> 14 passed
```

**Working around it.** To read a chart's domain without a screenshot, read
`window.__dcAxisDomain[viewId]` or the overlay's `data-dc-axis-domain` attribute — both are
live and both name their provenance. Do not infer the visible window from the stated domain;
they are not the same number until (2) lands.

**Update, 2026-09-19 (ENC-1256) — part (2) now has a primitive, and still has no caller.**
`packages/dc-wasm/src/chart/plotbox.ts` supplies the missing output side: a clip-space plot box
derived from pixel gutters, `fitToPlotBox` / `frameSeries` to map a measured `ObservedDomain`
onto it, and `checkTier2Framing` to score the result against SPEC D1's tier-2 measures. So "the
measured domain does not drive the framing" is no longer a *missing capability*. It is now an
*unadopted* one: every `view.json` still bakes its `transform` literal, the numbers in (2) above
are unchanged on the app path, and the new module has zero callers on any render path. That
half is **DC-L14**, which is where the re-check for it now lives.

**Update, 2026-09-20 (ENC-1253) — PART (1) IS NO LONGER TRUE. The engine draws the marks.**
`packages/dc-wasm/src/chart/axis.ts` emits the gridlines, tick marks and spine as `lineAA@1`
clip-space geometry and the tick labels and axis titles as `textSDF@1` glyph runs, into the same
scene and the same canvas as the data. The showcase drives it from the SAME resolved axes and
the SAME ticks the SVG overlay uses (`useEngineAxis` / `engineAxis.ts`), so the overlay is now a
duplicate rather than the source — `?svgAxis=0` removes it and the axis stays.

Measured on a canvas-only capture (SPEC D10, `harness/shoot-live.mjs --mode canvas`, hardware
adapter `vendor: nvidia, architecture: ampere`, `info.isFallbackAdapter: false`,
`subgroupMinSize: 32`), scored with `harness/score.py --diagnose`, same view and same replay
with the engine axis off and on:

| tier-1 check | `?engineAxis=0` | engine axis on |
|---|---|---|
| T1.1 the engine draws an axis | **FAIL** — "declares no engine-drawn tick label, gridline or spine" | **PASS** — 3 x labels, 5 y labels, 8 gridlines, 2 spines |
| T1.3 text in the same raster | *did not run* (no text to check) | **PASS** — all 10 runs carry ink |
| T1.4 labels disjoint + in frame | *did not run* | **PASS** |
| T1.5 x renders time as time | *did not run* | **PASS** |
| T1.7 text contrast ≥ 4.5:1 | *did not run* | **PASS** |
| T1.8 gridline ceiling + visibility | *did not run* | **PASS** |

Parts **(2)** and **(3)** are unchanged and still true: every view still bakes a literal
`transform` (**DC-L14**), and 11 of 14 views still state a literal domain. The consequence you
can see in the raster is that the data is not fitted to the plot box the furniture is laid out
against, so the leftmost bars run under the price labels.

**Update, 2026-09-20 (ENC-1273) — PART (2) IS NO LONGER TRUE for the two single-pane views that
declare an `axisDomain`.** `useViewSwitch` calls `frameSeries(measuredDomain, canvas)` and
applies both halves it returns, and the chrome overlay maps its ticks through that same fitted
transform, so on `candles-aapl` and `ohlc-bars` the data and the furniture are now laid out
against ONE box. **DC-L14 is retired** (§R) and what remains of (2) is **DC-L-1273**: a stacked
multi-pane view (`candle-overlays`, which is what `/` renders) is refused rather than framed,
and `customer-layer` has adopted none of it.

Two corrections to the paragraph above, both measured on a canvas-only capture of
`#/view/candles-aapl` (hardware adapter `vendor: nvidia, architecture: ampere`,
`info.isFallbackAdapter: false`):

- **"~44% of the stated domain is off-frame" was right, and it was the RIGHT-hand failure**, not
  a left-hand one: the literal's X window is 150 record-indices against a 270-index tape, so the
  tail projected to clip x ≈ 2.17 — off the render target — and the pane scissor cut it at
  ±0.95 (raster column 877 of 900, which is exactly `(0.95+1)/2·900`). Fitted, the ink ends on
  the box edge.
- **"the leftmost bars run under the price labels" is canvas-width dependent**, which is why it
  is easy to see once and not reproduce. The literal puts the first bar at clip −0.8545 while
  the label gutter's inner edge is at `−1 + 128/width`; they cross at **width ≈ 880 px**.
  Measured: at 760×280 the candle ink starts at raster column **55**, inside the 64 px label
  band; at 900×497 it starts at column **65**, just outside it. After the fit it starts at
  column 67 and 68 respectively — inside the box at both sizes, because the fit is a function
  of the canvas rather than a constant.

**Ticket.** Part (1): **ENC-1253**, done. Part (2)'s primitive is **ENC-1256** (done); adopting
it on the showcase render path is **ENC-1273** (done, DC-L14 retired), and what is still
unadopted is **DC-L-1273**. Converting the remaining 11 views is unticketed.

**Verified at** `ENC-1273 HEAD`, 2026-09-20 — (3)'s greps re-run in the ENC-1273 worktree and
unchanged. (1) is retired by the ENC-1253 measurement above; (2) is retired for the single-pane
views by the ENC-1273 measurement above, and its remainder moved to DC-L-1273. (2)'s tick-count
and domain observations are carried forward from the ENC-1252 measurement over CDP.

**Note, ENC-1696 (2026-11-30).** On the **manifest** path the engine now draws the axis itself:
`axis.x@1` / `axis.y@1` emit `lineAA@1` spines + ticks and `textSDF@1` labels in the layout gutter,
in the C++ core and the shipped wasm (DC-L-1696). That does not touch this entry's subject — the
showcase views and their DOM `AxisOverlay` are recipe/control-path and unchanged (D7).

---

## DC-L17 — A candle body has a 2 px floor, so a doji is not zero-height on screen 🟡

**Claim.** Since ENC-1251 `instancedCandle@1` floors the height it draws a candle body at:
`dc::kMinBodyHeightPx` = **2 device pixels** (`core/include/dc/render/CandleBodyFloor.hpp`),
applied in CLIP space per draw. So the drawn body is no longer a pure function of the record's
`open`/`close` — a bar whose body is thinner than 2 px is drawn at 2 px, centred on the
open/close level and slid back inside `low..high` when the wick has the room. This is the
vertical counterpart of **DC-L12** (ENC-1257's horizontal rule) and the same caveat applies:
the resolution is host/shader-side and per-draw, so it is invisible in the bytes —
`getBufferBytes()` and `getSceneDocument()` still report the authored `open`/`close`.

**Why it exists.** Before it, `open == close` made both body triangles degenerate — zero area,
zero fragments — so an ordinary **doji drew no body at all** and the bar read as a bare wick
with its open/close level missing. That is not rare: ENC-1251 wiretapped the live dataplane for
100 s (customer-layer → embassy `candles-v1` → GMA_V3 → feed-simulator; NEXO/`lastPrice`, 3 s
tumbling windows) and decoded the candle6 records that drew the chart — **17 of 146 (11.6%)**
carried `open == close` exactly. It is the answer to
`specs/2026-09-19-chart-quality-bar/SPEC.md` §1.0's open question, and it was a tier-0 failure:
the record carried an open and a close and the mark depicted neither.

**Why it bites.** Two ways.

1. **You cannot read a body's exact height off a dense or a flat chart.** Under ~2 px the
   drawn height is the floor, not the data. Measure body height from the records, never from
   the raster — the same rule DC-L12 states for width.
2. **`SvgExporter` has its OWN floor and it is a different one.** `core/src/export/SvgExporter.cpp:548`
   (`if (bodyH < 1.0) bodyH = 1.0;`) clamps to **1** unit in the exporter's own scaled space,
   not to 2 device pixels, and it predates ENC-1251 — it is why the exporter always drew dojis
   the renderer did not. The two paths now agree that a doji is visible and still disagree on
   how tall it is. (`SvgExporter` also still does not apply DC-L12's bar-sizing rule.)

**Re-check.**
```bash
cmake -B build-dawn -G Ninja -DDC_BUILD_TESTS=ON -DDC_FETCH_DAWN=ON
cmake --build build-dawn -j$(nproc) --target dc_enc1249_tier0_truthful
./build-dawn/core/dc_enc1249_tier0_truthful | grep 'doji-on-high'
#   doji-on-high    cx=102 wick[153..225]  bodyX=108 body[153..154]  rows high=152.9 open=152.9 close=152.9 low=226.3
#   PASS  D1 [doji-on-high] full extent at cx is low..high      got [153..225] want [152.9..226.3]
#   PASS  D2 [doji-on-high] the body is drawn at all            x=108 lit=2 px  (open == close: a DOJI)
#   PASS  D3 [doji-on-high] the body sits at the open/close level   mid=153.5 want=152.9 (+-3 px)
#   PASS  D4b [doji-on-high] the floored doji body stays thin   span=2 px (need 1..4)

# one floor, two shaders — the pick footprint cannot drift from the drawn one
grep -n 'constexpr float kMinBodyHeightPx' core/include/dc/render/CandleBodyFloor.hpp
#   -> 54:constexpr float kMinBodyHeightPx = 2.0f;
grep -c 'dcCandleBodyFloor' core/src/gpu/DawnInstancedCandleBackend.cpp core/src/gpu/DawnPickBackend.cpp
#   -> 1 and 1
```
`body[153..154]` is the whole entry: two rows where the record's open and close are the same
number. Before ENC-1251 that column read `body[-1..-1]` — nothing lit.

**Working around it.** Nothing to work around if you want a readable doji — that is the point.
For an exact pixel height, read the records. `kMinBodyHeightPx` is a single constant in
`CandleBodyFloor.hpp` if a caller genuinely needs a different convention; unlike ENC-1257's
`BarSizingConfig` it is **not** yet a per-draw parameter, because nothing has asked for one.
The rule is off entirely when the draw has no viewport (`viewH <= 0`).

**Ticket.** ENC-1251. `SvgExporter`'s divergent floor is real and unowned.

**Verified at** `ENC-1251 HEAD`, 2026-09-19 — every command above was run in the ENC-1251
worktree and produced exactly the output shown, on a hardware adapter
(`backend=Vulkan name="NVIDIA GeForce RTX 3070 Ti (NVK GA104)"` — SPEC D8). The wire figures
come from the decoded dataplane capture the tier-0 D case quotes verbatim.

---

---

## DC-L18 — A pane's clear colour paints over every pane created before it 🟠

**Claim.** WebGPU has no scissored mid-pass clear, so `DawnSceneRenderer` implements a pane's
clear colour as a **full-pane quad drawn inside the render pass**, bounded by the pane scissor
(`core/src/gpu/DawnSceneRenderer.cpp` → `clearPane`, ENC-511). Panes are walked in **scene
order**. Therefore a pane created LATER does not merely render on top of earlier panes' draw
items — its clear quad **erases them**, everywhere its region overlaps theirs.

There is no warning, no rejection and nothing in the error list. Every command succeeds; the
pixels are simply gone.

**How it bit (ENC-1253).** The engine axis lives in its own pane at `FULL_CLIP_REGION`, because
the data pane's region is the plot box and furniture drawn there is scissored away (plotbox.ts
contract note 7). The showcase creates the axis once and **re-applies the view's manifest on
every replay loop** (`useViewSwitch` → `resetScene` + `applyManifest`, roughly every 20s), which
makes the view's pane newer than the axis pane. Its clear — `±0.95`, i.e. most of the canvas —
then covered the lot. Measured: 8 gridlines, 8 tick marks, 2 spines and 10 labels all issued,
`applyControl` rejections **zero**, the published plan reporting `tier1.pass`, and the canvas
containing nothing but candles.

Note the shape: this is the *same* failure mode as the pane-scissor trap one level down — the
correct commands, accepted, producing no pixels — and the two have opposite fixes (be inside the
region / be after the pane).

**Re-check.**
```bash
# 1 — the clear is a drawn quad inside the pass, walked in scene order
grep -n 'clearPane(\*pane' core/src/gpu/DawnSceneRenderer.cpp
# -> 342:      clearPane(*pane, pane->clearColor);
grep -n 'in scene order' core/src/gpu/DawnSceneRenderer.cpp
# -> 325:  // Walk all draw items: pane (scissor) -> layer -> drawItem, in scene order.

# 2 — and the showcase really does re-create its pane on every loop
sed -n '/^function applyView/,/^}/p' apps/showcase/src/views/useViewSwitch.ts
# -> resetScene(host, prev); applyManifest(host, view.manifest); bakeTransform(...)
grep -n 'resetAndReplay()' apps/showcase/src/views/useViewSwitch.ts   # -> the loop calls it
```

**Working around it.** Create your overlay pane AFTER every pane it must sit on top of, and
**re-create it whenever those panes are re-created**. `useEngineAxis` watches
`useViewSwitch`'s `sceneEpoch` and does exactly that: `dispose()`, `IdAllocator.reset()` (so the
ids are reused rather than walked), then re-sync. Do not reach for z-order — there is none; the
only ordering the renderer has is creation order.

**Ticket.** None. The workaround is cheap and correct, and the alternative — an explicit pane
z-order, or a clear that does not overwrite — is a renderer design change nobody has asked for.
Raise one if a second consumer hits it.

**Verified at** `ENC-1253 HEAD`, 2026-09-20 — both greps run in the ENC-1253 worktree; the
symptom was observed and then removed on a canvas-only capture of the showcase, hardware adapter
(`vendor: nvidia, architecture: ampere`, `info.isFallbackAdapter: false` — SPEC D8).

---

## DC-L-1390 — D1's tier-1 predicate cannot decide a bare `1234` or `14:32`, and no longer pretends to 🟡

**Claim.** `parsesAsTimestamp` (`packages/dc-wasm/src/chart/time.ts`) called with ONE argument
now returns `false` for two label shapes it used to accept: a bare 4-digit string and a bare
`HH:MM`. Neither is decidable from the string. `1234` is a year *and* exactly what
`formatTick(v,'index')` emits for record 1234 — and `footprint` / `depth-ladder` /
`volume-profile` ship 42720 / 10680 / 6408 records, so the `INDEX 4 → 160` axis the predicate
exists to FAIL passed it at every view over 999 records. `10:00` is a clock time *and* what
`formatTick(v,'time')` emits at 600 s elapsed. The caller settles it by handing over the instant
the tick was rendered from (`parsesAsTimestamp(label, { instantMs })`, `AxisTick.instantMs`),
which is proof rather than a flag: a record index carried in as an instant renders as
`1970-01-01`, not as `1234`.

**Why it bites.** Any one-argument call sited on a minute-resolution or year-resolution axis
flips from `true` to `false` without the axis changing — including the in-page snippet **DC-L16**
quotes as the primary evidence for its retirement, `parsesAsTimestamp` over
`["12:15","12:16","12:17","12:18","12:19"]` → `[true,true,true,true,true]`. Re-run today with one argument
it is `[false × 5]`, and that is not a regression in the axis: those labels are a minute ladder
with no instant attached, and the predicate now declines to guess rather than answering. The
in-page re-check has to pass the tick's own `ms` — `parsesAsTimestamp(t.label, { instantMs: t.ms
})` over `timeTicks(...)` — or read `window.__dcEngineAxis[viewId].tier1`, which carries the
instants through the plan. Neither form has been re-run against a live capture since the change;
what is executed here is the unit evidence below. The engine-side check is unaffected — `checkTier1Labels` reads
`AxisLabel.instantMs`, which `planAxis` carries from the tick.

**Re-check.**
```bash
# 1 — the two undecidable shapes, and the five decidable ones
grep -n 'ambiguous" : "instant"' packages/dc-wasm/src/chart/time.ts
# -> 579:      return /^\d{4}$/.test(s) ? "ambiguous" : "instant"; // bare 4 digits <-> a record index
# -> 589:    return m[3] === undefined ? "ambiguous" : "instant"; // bare HH:MM <-> elapsed m:ss

# 2 — asserted in both directions, with the controls run PAST the hole
pnpm test -- time.test
# -> 53 passed, incl. "names the two shapes it cannot decide, and decides the other five",
#    "REJECTS a record index PAST THREE DIGITS" (to 42720) and
#    "REJECTS elapsed m:ss AT AND ABOVE TEN MINUTES" (to 23:59)
pnpm test -- axisTicks
# -> 18 passed, incl. the INDEX control at min 1000 / max 6408 and the m:ss one at 600..1325 s
```

**Working around it.** Do not re-add a default. The honest single-argument answer for these two
shapes is "cannot tell", and anything that picks one interpretation re-creates the bug — carry
the instant instead. `classifyTimestampLabel(label)` is exported when you need to tell
*ambiguous* from *not a timestamp* (the fix for the first is on the tick, for the second on the
label).

**Knock-on.** `specs/2026-09-19-chart-quality-bar/harness/timestamp-grammar.json` pins all five
`corpus.known_holes.labels` and all five `known_self_contradictions.labels` as strings the
executed predicate still accepts/rejects; this change invalidates both lists, and
`harness/timestamp-conformance.py` is RED until that file follows. That red row is the mechanism
working — it is what stops the hole being closed on one side only.

**Ticket.** [ENC-1390](https://linear.app/encultured/issue/ENC-1390). The C++ `strftime` emitter
(`Jan 15`, `Jan 2024`) is a separate grammar and a separate ticket,
[ENC-1391](https://linear.app/encultured/issue/ENC-1391) — note `"%Y"` used to be accepted
*through this hole*, so it needs the instant or a different form now.

**Verified at** `ENC-1390 HEAD`, 2026-09-22 — both commands run in the ENC-1390 worktree, whole
suite `pnpm test` green at 28 files / 443 tests. No raster was captured and none is claimed:
this entry is about a pure predicate.

---



## DC-L-1273 — The stacked view is REFUSED by the plot box, and the product has not adopted it 🟡

> **Narrowed by ENC-1316, 2026-09-20.** This entry used to say *"only a single-pane view is
> framed"* and that the framing reached **2 of 22** views. It now reaches **13 of the 14 views
> that draw an axis** — see **DC-L-1316** for what the second fit does and does not promise.
> Two of the three original halves are gone; the two below are what is left.

**Claim.** ENC-1273 put `frameSeries` on a render path for the first time (that is what retired
**DC-L14**, §R). ENC-1316 put a second, weaker fit on the same path for every other view that
draws an axis. Neither reaches the two cases below, and they are stated here rather than implied
by a green test.

1. **A stacked multi-pane view is REFUSED, not framed.** `plotBox()` returns ONE rectangle and
   both fits put ONE thing inside it. `candle-overlays` — the showcase's flagship, the view the
   hero route renders — puts price in clip y `[-0.20, 0.95]` and a cumulative-volume sub-pane in
   `[-0.95, -0.30]`, with two transforms and two pane regions. Fitting either to the whole box
   would paint it straight over the other, so `apps/showcase/src/views/framing.ts` counts the
   manifest's `createPane` commands and declines, with the reason in the returned value. Its
   framing is still the `view.json` literal, and its axis furniture is still laid out against the
   full-canvas box while its price band occupies the top 58% of it — i.e. the y tick labels span
   height the price pane does not.

   What is missing is a **layout**: two boxes carved out of one, a transform per band, and
   furniture that knows which band it belongs to. `DomainTracker` is not even measuring the
   volume buffer's y (`manifest.ts` registers it `axes: 'x'` on purpose), so there is no second
   domain to fit yet. It is the one axis-drawing view still carrying a `T1.8` failure in
   `SCORECARD.md` Table B, and it fails it in a way neither fit addresses: its leftmost vertical
   gridline lands 3px from the y spine, so the spine is inside the scorer's own 3px neighbourhood
   sample (`ratio 1.09, delta 6` — the VISIBILITY floor, not the ceiling).

2. **`customer-layer` — the live product, and the surface SPEC §1.0 actually measured — has not
   adopted any of it.** It is a separate repo and a separate ticket. Every tier-2 number in
   SPEC §1.0 was taken there, so **none of them moves because of ENC-1273 or ENC-1316**. The
   numbers that moved are the showcase's.

**Why it bites.** This was DC-L14's shape at one-third scale and it is now DC-L14's shape at
one-fourteenth: "the showcase frames its charts now" is true of thirteen views out of twenty-two,
and the one a visitor sees first on `/` is still not one of them. A reader who greps `frameSeries`
will find a render path calling it and reasonably conclude the product is framed.

**Re-check.**
```bash
# 1 — a render path frames, and there are two fits (ENC-1273 + ENC-1316)
grep -rl 'frameSeries\|fitRegionToBox' apps/ --include=*.ts --include=*.tsx | grep -v '\.test\.'
# -> apps/showcase/src/views/useViewSwitch.ts   (the CALLS, on the render path)
# -> apps/showcase/src/views/framing.ts        (the DECISION: which views, and which fit)
grep -n "kind: 'series'\|kind: 'pane'" apps/showcase/src/views/framing.ts | head -4

# 2 — and exactly ONE axis-drawing view is refused, by its pane count
pnpm test -- framing
# -> "frames all 14 axis-drawing views except the stacked one" asserts
#    refused == [{ id: 'candle-overlays', reason: 'multi-pane' }]
grep -c 'createPane' apps/showcase/views/candle-overlays/manifest.ts   # -> 2

# 3 — and that refused view is what `/` renders (App.tsx FLAGSHIP_ID picks the
#     first 'native'-tier view by title)
node -e "const t=['Candles + Volume — AAPL','Candlestick — AAPL','OHLC Bars — AAPL']; \
         console.log(t.slice().sort((a,b)=>a.localeCompare(b))[0])"
# -> Candles + Volume — AAPL      (candle-overlays)

# 4 — customer-layer is untouched. `<workspace>` is the directory holding the six
#     repos: from a worktree that is ../../../customer-layer, from this checkout ../customer-layer
grep -rl 'frameSeries\|fitRegionToBox\|fitToPlotBox\|plotBox' <workspace>/customer-layer \
  --include=*.ts --include=*.tsx | wc -l
# -> 0
```

**Working around it.** For a single-pane view, nothing — it is framed. For a stacked layout you
must decide the band split and carry a second domain, which is the work this entry is about; hand
the engine both halves yourself (`setPaneRegion` AND `setTransform` from one `PlotBox`,
plotbox.ts note 7), per band.

**Ticket.** None yet for either half. The stacked-layout one is a plot-box *layout* feature, not
a showcase fix; customer-layer adoption was already called out as out-of-scope by ENC-1273.

**Verified at** `ENC-1316 HEAD`, 2026-09-20 — all four commands run in the ENC-1316 worktree.
The framing claim itself is measured, not asserted: on a canvas-only capture of
`#/view/candles-aapl` (hardware adapter `vendor: nvidia, architecture: ampere`,
`info.isFallbackAdapter: false` — SPEC D8), the candle ink covers **52.5% → 91.1%** of the
canvas height at 900×497, and `checkTier2Framing` over the same capture's measured domain goes
from `edge clearance -526.1px` (the tape running off the right of the render target and being
cut by the pane scissor) to `pass`.

---



## DC-L-1316 — The pane fit frames the view's RECTANGLE, not its ink; and a gridline is scored against whatever is within 3 px of it 🟡

**Claim.** ENC-1316 took the plot box from 2 of 22 showcase views to 13 of the 14 that draw an
axis, and the `'0.0'` tick label that used to sit on a cyan waveform at **1.57 : 1** now sits on
the pane at **9.28 : 1**. Three things that buys are weaker than they look, and the third is not
about this engine at all.

1. **A `pane`-fitted view has NO tier-2 framing metric, so its framing quality is unmeasured.**
   The two fits are not equals. `kind: 'series'` (ENC-1273) fits a **measured domain** into the
   box and `frameSeries` returns `metrics`, which `checkTier2Framing` scores. `kind: 'pane'`
   (this ticket) fits the view's own **clip rectangle** — its `setPaneRegion` — into the box and
   returns `metrics: null`, because there is no measured domain to compute ink extent from.
   Everything inside that rectangle is carried along unchanged, **including whatever dead margin
   the author left**: the data ends up inside the box, which is the property the ticket was
   about, but "framed" does not become "fills its frame" for those eleven views, and nothing
   measures the difference. Two views out of twenty-two have a domain measurement behind their
   framing; eleven have a rectangle.

2. **The gridline is drawn ON TOP of the data, and band 3 now rests entirely on one alpha.**
   Panes render in id order and the furniture pane is created last, so the grid crosses the marks
   rather than receding behind them. D11 band 3 is therefore measured against *what it crosses*,
   and an opaque line across a bright mark is a mark: 6.25 : 1 on `audio-waveform`. The fix was
   the theme's alpha (1.0 → 0.4, `Theme.hpp`), bounded above by the 2.0 : 1 ceiling over the
   brightest mark and below by the 10/255 visibility floor over the darkest pane — a window of
   roughly `[0.25, 0.45]`. **It is a window, not a rule**: a view whose marks are brighter than
   `(57,202,210)` re-opens the ceiling, and nothing measures that until a raster is scored.

   **Drawing the grid BEHIND the data was built, measured, and reverted** — the negative result
   is the useful part. `AxisSpec.gridTarget` put the grid layer in the data pane at a layer id
   below the manifest's (layers render in id order too), which removed every ceiling breach.
   It then failed band 3 the *other* way: an occluded gridline cannot be measured. `score.py`'s
   `line_sample` excludes positions where the line and its neighbourhood are **exactly** equal,
   and an antialiased gradient fill is never exactly equal, so the occluded stretch is included
   and the instrument reports the waveform's own gradient — `line (49,184,196)` vs
   `near (49,184,195)`, **Δ 1/255** against a 10/255 floor, on 3 of `audio-waveform`'s 10
   gridlines and 2 of `footprint`'s 15. Both configurations were captured at 900×497 on
   `vendor: nvidia, architecture: ampere`; only the translucent-on-top one scores 10/10 and
   15/15.

3. **Band 3 samples ±3 px, so a mark that lands near a gridline is scored AS the gridline's
   background.** `ecg` is the one axis-drawing view still failing T1.8 after this ticket, 3/3
   captures, the same 3 of 18 lines each time — and in two of the three the gridline is over the
   **pane** (`line (22,28,32)`, the correct blend) while its neighbourhood is a QRS spike
   `(25,127,58)` three pixels away, i.e. the instrument compares a gridline against a mark it is
   not touching. The third is the `0.0 mV` gridline, which coincides with the isoelectric
   baseline along the whole width. `candle-overlays` used to fail the same way with the **spine**
   in its neighbourhood (`Δ 6`); that one happens to be fixed now, by luck of the alpha rather
   than by design. This is a scorer property, not an engine one — the same family as
   `SCORECARD.md` §3's letterbox/antialiasing findings, which is **ENC-1315**.

**Why it bites.** (1) is the one that will mislead: `framingResolution.framed === true` reads as
"this chart is framed", and for eleven views it means "this chart's rectangle is in the right
place". (2) means the next theme edit, or the next view with a brighter palette, can put the
grid back over the ceiling with no test failing until someone captures a raster.

**Re-check.**
```bash
# 1 — eleven of the thirteen framed views carry NO tier-2 metric
grep -n "metrics: null" apps/showcase/src/views/useViewSwitch.ts     # -> the pane branch
pnpm test -- framing
# -> "frames all 14 axis-drawing views except the stacked one" (13 framed)
#    and only candles-aapl / ohlc-bars resolve `kind: 'series'`

# 2 — the alpha, and the two bounds that pin it
grep -n 'gridColor\[4\]' core/include/dc/style/Theme.hpp            # -> {..., 0.4f}
grep -n 'gridColor: \[0.2, 0.2, 0.25' packages/dc-wasm/src/chart/theme.ts   # -> the TS mirror
pnpm test -- theme
# -> "the default gridline clears band 3 over the BRIGHTEST mark it crosses" and
#    "…and clears band 3 over the DARKEST pane it sits on" — each asserts that
#    moving the alpha the other way breaks the OTHER bound.

# 3 — and the one view still failing T1.8, with the reason in the measurement
python3 <workspace>/specs/2026-09-19-chart-quality-bar/harness/score.py \
  --raster <shots>/ecg.png --scene <scenes>/showcase-ecg.scene.json --diagnose --no-colour \
  | grep -A1 'T1.8'
# -> FAIL  3 of 18 gridlines outside the band
#    (vertical 182 and 669: line (22,28,32) over the pane, near (25,127,58) — a
#     QRS spike 3px away; horizontal 321: the 0.0 mV line under the baseline)
```

**Working around it.** For (1): if you need a framed view's ink to fill its box, give it an
`axisDomain` (ENC-1252) and a single growth transform — `resolveFraming` then picks the `series`
fit and `checkTier2Framing` scores it. For (2): do not raise the grid alpha to "make the grid
visible"; the visibility floor is already satisfied and the ceiling is what breaks. For (3):
nothing from the engine side — read the per-gridline `line`/`near` pair before treating a band-3
failure as a rendering defect.

**Ticket.** [ENC-1316](https://linear.app/encultured/issue/ENC-1316) for (1) and (2). (3) is a
scorer finding and belongs with [ENC-1315](https://linear.app/encultured/issue/ENC-1315); no
ticket of its own yet.

**Verified at** `ENC-1316 HEAD`, 2026-09-20 — all three commands run in the ENC-1316 worktree.
The numbers come from a 22-view sweep of canvas-only rasters (`canvas.engine-canvas` →
`toDataURL`, never a committed still — DC-L15), 900×497, hardware adapter `vendor: nvidia,
architecture: ampere`, `info.isFallbackAdapter: false` (SPEC D8), scored with the `score.py` on
`main`. Table B moved **T1.7 FAIL→PASS** on `audio-waveform` and **T1.8 FAIL→PASS** on
`audio-waveform`, `candle-overlays`, `footprint` and `ohlc-bars`; **T1.8 PASS→FAIL** on `ecg`,
which is (3). No other check on any of the 22 views changed.

---



## DC-L-1265 — The HUD's `ms` is CPU encode time; this engine measures no GPU time at all 🟠

**Claim.** ENC-1265 turned `dc::Stats::frameMs` (declared 2026-05, **assigned by nothing**,
displayed as `1000 / fps`) into `dc::Stats::renderCpuMs`, a real wall-clock measurement. Be
precise about what survived: it is **CPU wall-clock from the top of
`DawnSceneRenderer::render` to `device_->endRenderPass()`** — the scene walk, the per-pipeline
draw encoding, and the queue submit. `DawnDevice::endRenderPass` is `pass_.End(); encoder_.Finish();
queue_.Submit(...)` and **nothing else**: no `onSubmittedWorkDone`, no fence, no wait. There is
no timestamp query anywhere in `core/`.

So a badge reading `1 fps · 3.2 ms cpu` says *the CPU-side encode took 3.2 ms*. It does **not**
say the GPU was idle, and it does not say where the other ~997 ms went. On the browser path
`readbackMs` (the full-target RGBA8 copy, `DcEngineStats::readbackMs`) accounts for one more
slice, and the rest — GPU execution, the `putImageData` blit, and every other main-thread job
between rAF ticks — is still **unmeasured**. `fps` remains the main-thread rAF callback rate,
not a render rate, exactly as PERF-CLAIMS **C3** describes.

Two smaller edges of the same instrument:

- **Browser-side resolution is the browser's.** Under Emscripten `std::chrono::steady_clock`
  resolves to WASI `clock_time_get` → `emscripten_get_now()` → **`performance.now()`**, which
  Chromium coarsens as a Spectre mitigation. A scene walk finishing below that clamp reads
  `0.0`, and the HUD then shows `–` rather than a number. That is deliberate — ENC-1265 removed
  the `1000 / fps` fallback, so "no measurement" now prints as no measurement — but `–` means
  *below the clock's resolution*, not *instant*.
- **The renderer-side assignment is inside DC-L01's 47.** `stats.renderCpuMs = …` lives in
  `dc_gpu`, and the only test that asserts it produced a plausible number
  (`d50_dawn_scene_renderer`, ENC-1265 block) needs `-DDC_FETCH_DAWN=ON`. What runs in the
  default build is `dc_enc1265_render_timing` **[5]**, a source gate: it fails if any `*Ms`
  field of `dc::Stats` / `DcEngineStats` is assigned nowhere under `core/src` or `core/wasm`.
  That gate catches *the original bug's shape* — a declared-but-never-written timing field — and
  it cannot see whether the value is sane.

**Re-check.**
```bash
# 1 — no GPU timing exists anywhere in the engine
grep -rniE 'writeTimestamp|timestampWrites|QuerySet|timestamp-query' core/src core/include \
     --include=*.cpp --include=*.hpp | wc -l
# -> 0

# 2 — the measured span ends at the submit, and the submit does not wait
grep -n 'renderCpuMs = renderClock' core/src/gpu/DawnSceneRenderer.cpp   # -> 450:
awk '/void DawnDevice::endRenderPass/,/^}/' core/src/gpu/DawnDevice.cpp
# -> pass_.End(); encoder_.Finish(); queue_.Submit(1, &cmd);   (no wait, no callback)

# 3 — the browser clock is performance.now()
node -e 'const fs=require("fs");const m=new WebAssembly.Module(fs.readFileSync(
  "packages/dc-wasm/wasm/dc_engine_host.wasm"));console.log(
  WebAssembly.Module.imports(m).map(i=>i.module+"."+i.name)
    .filter(n=>/now|time|clock/i.test(n)).join("\n"))'
# -> wasi_snapshot_preview1.clock_time_get
grep -n '_emscripten_get_now = () => performance.now()' packages/dc-wasm/wasm/dc_engine_host.js
# -> 3434:  var _emscripten_get_now = () => performance.now();

# 4 — the sane-value assertion is NOT in the build you ran (DC-L01)
cmake -B build -DDC_BUILD_TESTS=ON >/dev/null && cmake --build build -j$(nproc) >/dev/null
ctest --test-dir build -N | grep -c d50_dawn_scene_renderer   # -> 0
ctest --test-dir build -N | grep -c dc_enc1265                # -> 3  (test + 2 negative controls)
```

**Working around it.** If you need to know whether the GPU is the bottleneck, this engine
cannot tell you — use the browser's own profiler, or add a `timestamp-query` path (no ticket).
For the CPU/readback split that *is* available, read `EngineStats.renderCpuMs` and
`EngineStats.readbackMs` off `EngineHost.getStats()`; the HUD badge deliberately shows only
`renderCpuMs`, because three numbers in a 14 px badge is how the referent got lost the first
time.

**Ticket.** [ENC-1265](https://linear.app/encultured/issue/ENC-1265) is this change. GPU
timestamp queries have no ticket — raise one if a real bottleneck question needs them.

**Verified at** `ENC-1265 HEAD`, 2026-09-20 — commands 1-3 run in the ENC-1265 worktree;
command 4's counts are `196` registered of `243` declared (the **47-test gap is unchanged** —
ENC-1265 adds three tests to the default build and one assertion block to an existing Dawn test).

---

## DC-L-1313 — `plotBox()` throws, and a mounting canvas is 1 px: a caller handed a canvas must ask `tryPlotBox` 🟠

**Claim.** `plotBox()` is a **total** function with a **partial** domain: it refuses any canvas
its gutters do not fit, and it refuses by **throwing** (`PlotBoxError`). That is the right
contract for a caller that owns its canvas — a silently clamped box hands `fitAxis` a negative
or infinite scale, i.e. a chart that is mirrored or blank for a reason nobody can find, which is
why ENC-1256 wrote it that way. What it is **not** is a contract a React effect can hold, because
an effect is handed whatever size the DOM currently reports and **a mounting canvas is 1x1**:
`ShowcaseEngine.sizeCanvas` bootstraps the backing store at
`Math.max(1, Math.round(clientWidth * dpr))` and publishes that as `canvasSize` for one commit
before layout runs.

`64 + 16 >= 1`, so `plotBox()` throws. The throw escaped `useEngineAxis`'s passive effect, and
until ENC-1313 **nothing in the showcase was an error boundary** — so React unmounted `<App>`:
`#root` empty, no canvas, a white page. Measured by ENC-1262 at `1e125e3`: **a deep link to 11 of
the 22 showcase views took the whole app down, 3/3 cold loads each.**

**The sampling lesson, which is the part worth keeping.** The eleven were exactly the views whose
axes resolve on the **first** commit — a literal `min`/`max`, no `TimeBasis` to fit first. The
three `timestamp` views resolve later and the eight views with no `chrome.axes` never resolve at
all, so both survived. **The reference chart (`candles-aapl`) is a `timestamp` view**, i.e.
structurally in the surviving half. ENC-1253 and ENC-1273 were each verified on it, correctly and
carefully, and **neither verification could have found this** — the property that made the
reference a good reference (its axis is fitted from measured data) is the same property that put
it on the safe side of the bug it was shipping. That is the negative transfer
`specs/2026-09-19-chart-quality-bar/SPEC.md` §5 **Q4** exists to surface, and *"we validated it on
the reference"* is the exact reasoning that made it invisible. A guard sampled on the reference
chart is a guard sampled on one bit of a two-bit space.

**What now holds, and what still does not.**

* `plotBox()` **still throws**, unchanged, same messages. Its callers own their canvas.
* `tryPlotBox(canvas, insets)` is the same four checks returning
  `{ fits: true; box } | { fits: false; reason; detail }` — the `framing.ts` `FramingRefusal`
  idiom, not a bare null. `plotBox()` is now literally `tryPlotBox` + throw, so the two cannot
  drift.
* `engineAxisSpec` returns `{ spec, refusal }`. All four of its "nothing to draw" paths are
  **named**, and `useEngineAxis` publishes the refusal on `window.__dcEngineAxis[viewId].refusal`
  while `ChromeOverlay` puts it in the DOM as `data-dc-engine-axis-refusal`. Declining is a state
  the page can be **asked** about; it does not look like "no axis was wanted".
* Two error boundaries (`apps/showcase/src/components/ErrorBoundary.tsx`) bound the blast radius
  of the **next** throw: a chrome failure degrades to a chart with no furniture, and anything
  above it renders a named panel instead of a blank page. They record to
  `window.__dcBoundaryErrors`, so "it survived" and "nothing went wrong" are distinguishable.
  **Drillable from a URL** — `?chromeFault=effect` throws from a passive effect, the exact shape
  of this bug — because a boundary that has never been *seen* to catch anything is a hope rather
  than a guarantee, the same objection `plotbox.test.ts` raises about a never-failing check.
* **`frameSeries()` still throws**, and its one caller (`useViewSwitch`) still catches it with a
  `try`/`catch` + `console.warn` rather than a typed refusal. That asymmetry is deliberate for
  now — it works, and it predates this ticket — but it is the seam to convert next if a third
  caller appears.
* **The 1 px bootstrap publish was deliberately NOT removed.** It would make this instance
  impossible while leaving the class intact (a 60 px-wide container is legal and fails the same
  way), and it would make the guard unobservable by arriving late — the failure mode the fix is
  supposed to rule out. So the guard fires for real, on every cold load of those eleven views, and
  the axis is drawn one commit later when the `ResizeObserver` publishes the laid-out size.

**Re-check.**
```bash
# 1 — the seam does not throw on the size the app actually publishes at mount
pnpm test -- engineAxis            # 10 assertions; the first is `.not.toThrow()` on 1x1

# 2 — plotBox's own contract is unchanged: it STILL throws, same message
node -e 'process.exit(0)' && pnpm test -- plotbox

# 3 — the whole app, through the real path (needs a vite + a WebGPU chrome; see
#     specs/2026-09-19-chart-quality-bar/harness/README.md for the flags)
node specs/2026-09-19-chart-quality-bar/harness/deeplink-crash.mjs \
  --port <cdp> --vite-port <vite> --reps 3 --views "$(ls apps/showcase/views | tr '\n' ' ')"
# -> "0 of 22 deep-linked views take the app down", exit 0

# 4 — command 3 is a NEGATIVE test and cannot tell "the guard works" from "the
#     guard was never reached": a change that merely delayed publishing the 1px
#     size would pass it with the bug latent. This asks the positive questions —
#     the 1px canvas IS reached, a 40px canvas is handled while SUSTAINED, the
#     axis comes back when it widens, and the error boundary is seen to catch a
#     passive-effect throw while the canvas keeps rendering.
node apps/showcase/tools/check-chart-chrome-guards.mjs --port <cdp> --vite-port <vite>
# -> 15 checks, "ALL GUARDS VERIFIED", exit 0 (exit 2 = could not run, never a pass)
```

**Working around it.** Calling `plotBox()` from anywhere that does not control the canvas size —
a React effect, a `ResizeObserver` callback, a resize handler — is the bug. Use `tryPlotBox` and
handle `fits: false` visibly. If you need the throw (an authoring-time builder, a test), keep
`plotBox()`.

**Ticket.** [ENC-1313](https://linear.app/encultured/issue/ENC-1313). Found by
[ENC-1262](https://linear.app/encultured/issue/ENC-1262) while scoring the 22 views.

**Verified at** `ENC-1313 HEAD`, 2026-09-20 — commands 1, 2 and 4 run in the ENC-1313 worktree;
command 3 run over all 22 views, 3 cold loads each, headless Chrome 149,
`--enable-unsafe-webgpu --enable-features=Vulkan --ignore-gpu-blocklist --use-angle=vulkan`:
**11 crashing before the change, 0 after**.

---

## DC-L-1266 — The showcase records no frame rate anywhere: every fps figure it ever published was pixels 🟠

**Claim.** Nothing in the showcase's capture path has ever written an fps or a frame-time
number to a machine-readable artifact. The **47** committed JSON files under
`apps/showcase/stills/` — `render-tally.json`, 22 `*.png.capture.json`, 22 `*.png.probe.json`,
`capture-manifest.json` and `contact-sheet.png.capture.json` — record coverage, chroma,
distinct colours, adapter, replay progress, readiness rule and raster sha256. **No `fps` key
occurs in any of them**, and no capture tool ever asks the engine for one: `getStats` and
`renderCpuMs` appear **zero** times under `apps/showcase/tools/`.

The only frame-rate record this project ever produced was **a picture**. The FPS HUD is a DOM
overlay (`src/chrome/FpsHud.tsx`, mounted at `src/chrome/ChromeOverlay.tsx:273`) composited
over the WebGPU canvas, and the 2026-06 stills were *region* screenshots, so the badge landed
in the raster as a side effect. That is how
`specs/2026-06-11-dynacharting-capabilities-showcase/REPORT.md:36` came to assert *"it reads
~60 fps · 16.7 ms across the captures, the proof the renderer holds frame budget"* — a summary
of an instrument that did not exist. At contact-sheet thumbnail scale a 14 px badge is
illegible, which is how it stood for three months.

It was not even true of the pixels: `price-line-area` at `537c995` reads **`1 fps · 1000.7 ms`**
— read back out of git and verified for this entry. The ENC-1263 audit read all 22 badges and
found the sentence false of roughly nine of them
(`specs/2026-09-19-chart-quality-bar/PERF-CLAIMS.md` **C2**, workspace repo). That tally is
**cited here, not restated**: it measures pixels ENC-1288 has since overwritten, it can no
longer be re-taken by anyone, and it does not reconcile with itself — `12 at 60, 1 at 52, 2 at
2, 7 at 1` sums to 22 while C2's own list names ten views below 60. One is off by one and there
is no longer an artifact that could settle which. That is this entry, not a footnote to it.

**Two later tickets removed the pixels as well, so the claim is now unfalsifiable rather than
merely wrong.** ENC-1265 deleted the `1000 / fps` arithmetic that the `ms` half always was
(`dc::Stats::frameMs` was assigned nowhere in `core/`, so `1000.7 = 1000/0.9993` was rounding,
not information — **DC-L-1265**). ENC-1288 (`cb92615`) then recaptured all 22 stills
**canvas-only** through `canvas.toDataURL('image/png')`, and a DOM overlay cannot appear in a
canvas readback — so **no committed still contains a badge to read**. The showcase today holds
*less* frame-rate evidence than when the claim was made: not a wrong number, no number. ENC-1266
struck the sentence and deliberately put **no figure in its place**.

Be precise about the scope, because the adjacent entry is about the opposite half. This entry is
about the **showcase's artifacts**, not about what the engine can measure: `EngineHost.getStats()`
does report `fps`, `renderCpuMs`, `renderCpuMsP95` and `readbackMs` live in the browser, and what
those two figures do and do not mean — and that no GPU time is measured at all — is
**DC-L-1265**. The limitation here is that nothing writes them down, so no showcase claim about
frame budget can be re-checked by anyone, including its author.

**Re-check.**
```bash
# 1 — no committed artifact carries a frame-rate figure
ls apps/showcase/stills/*.json | wc -l                 # -> 47
grep -lci fps apps/showcase/stills/*.json | wc -l      # -> 0
git grep -lniE '"fps"' -- '*.json' | wc -l             # -> 0   (whole repo)

# 2 — what IS recorded, per view and per still
python3 -c "import json;print(sorted(json.load(open('apps/showcase/stills/render-tally.json'))['views'][0]))"
# -> ['chroma','coverage','distinctColors','id','referenceTool','tier','title','verdict']
python3 -c "import json;print(sorted(json.load(open('apps/showcase/stills/candles-aapl.png.capture.json'))))"
# -> ['adapter','backingStore','bytes','canvasIndex','canvasReady','canvasesOnPage','captureMode',
#     'capturedAt','cssSize','dwellMs','matched','selector','sha256','source','spec','tier1Scorable','url']

# 3 — no capture tool ever asks the engine for its stats
grep -rniE 'getStats|renderCpuMs' apps/showcase/tools | wc -l    # -> 0

# 4 — and the badge is not in the raster either: the HUD is DOM, the still is the canvas alone
grep -n '"source"' apps/showcase/stills/candles-aapl.png.capture.json
# -> 33:  "source": "canvas.toDataURL('image/png')",
grep -n 'FpsHud' apps/showcase/src/chrome/ChromeOverlay.tsx      # -> 53 (import), 273 (mounted)

# 5 — the POSITIVE CONTROL, so an empty result above is not read as a broken search: the one
#     fps record that ever existed is a picture, and it survives only in git. 800x600 region
#     screenshot; the badge is the top-left corner and reads `1 fps · 1000.7 ms`.
d=$(mktemp -d)   # never a fixed /tmp path: agents share this box
git show 537c995:apps/showcase/stills/price-line-area.png > "$d/old.png"
D="$d" python3 -c "import struct,os;d=open(os.environ['D']+'/old.png','rb').read();print(struct.unpack('>II',d[16:24]))"
# -> (800, 600)        …and today's, canvas-only, with no badge in it:
python3 -c "import struct;d=open('apps/showcase/stills/price-line-area.png','rb').read();print(struct.unpack('>II',d[16:24]))"
# -> (900, 497)
```

**Working around it.** Measure it yourself, live: run the showcase, press `F`, and read
`EngineHost.getStats()` — and read **DC-L-1265** first for what the two figures mean, because
`fps` is the main-thread rAF rate and the `ms` is CPU encode time only. Do **not** quote any
committed still, `render-tally.json`, or any `*.capture.json` for a frame rate: there is no such
number in them, and an absence here is genuinely an absence rather than a failed search (check 5
is the positive control that proves the search works). A frame-rate claim in a showcase document
with no artifact behind it should be **struck**, not re-estimated by eye.

**Ticket.** [ENC-1266](https://linear.app/encultured/issue/ENC-1266) struck the REPORT.md
sentence and filed this entry; it deliberately did not replace the number.
[ENC-1267](https://linear.app/encultured/issue/ENC-1267) is the ticket that would make
`apps/showcase/tools/snap-stills.mjs` record the adapter and the frame stats, which is what
would turn this entry's "no artifact" into an artifact — until it lands, there is nothing to
re-check. Registered as `specs/2026-09-19-chart-quality-bar/PERF-CLAIMS.md` **C2** (in the
workspace repo), whose 2026-09-22 re-stamp reached the same finding independently.

**Verified at** `6395df5`, 2026-09-22 — all five checks run in the ENC-1266 worktree at that
commit and produced exactly the output shown. Check 5's badge was read by cropping the top-left
260×60 of the 537c995 still and viewing it; the same crop of the current `price-line-area.png`
contains only the `Price` axis title.

---

## DC-L-1391 — The C++ x-axis speaks the same time grammar as `time.ts` now; its *style selection* still does not, and nothing scored draws it 🟡

**Claim.** DynaCharting has **two** x-axis time-label emitters, not one. The browser path uses
`formatTimeTick` (`packages/dc-wasm/src/chart/time.ts`), whose grammar ENC-1296 adopted as THE
rule for D1's tier-1 predicate. The engine path uses `strftime` via `chooseTimeFormat`
(`core/include/dc/math/TimeFormat.hpp`). Until ENC-1391 the second emitted `%b %d` / `%b %Y` —
`Nov 15`, `Nov 2023` — which `parsesAsTimestamp` **rejects**, because neither names an instant:
`Nov 15` has no year. ENC-1391 moved the day and month rungs onto `%Y-%m-%d` / `%Y-%m`, the forms
`formatTimeTick` already emits for the same rungs, and `dc_enc1391_time_grammar` asserts every
label the real `computeNiceTimeTicks → chooseTimeFormat → formatTimestamp` pipeline produces
satisfies a transcription of that predicate.

Three things that does **not** buy, and the third is why this entry exists rather than a closed
ticket.

1. **The two emitters agree on grammar, not on STYLE SELECTION.** `timeLabelStyle`
   (`time.ts`) promotes a sub-day step to `date-time` (`2026-09-19 14:32`) when the **domain**
   crosses a calendar day, so two ticks 24 h apart cannot both read `09:30`. `chooseTimeFormat`
   takes only `stepSeconds` — it never sees the domain — so it **cannot** make that call and will
   print the bare clock. Both forms parse, so this is an ambiguity, not a grammar break, and it is
   deliberately left open rather than half-fixed: closing it changes rendered label widths in a
   target that cannot be built in the default configuration (3).

2. **`AxisRecipe`'s time labels are computed and thrown away, in every configuration.**
   `AxisRecipe::computeAxisDataV2` is the site the ticket named, and its only non-test caller is
   `core/demos/live_server.cpp:224` — which sets the label geometry's vertex count to **0** at all
   four call sites (`"Suppress GL text — HTML overlay handles labels"`). The labels a human
   actually reads come from the demo's *own* `chooseTimeFormat` call at `live_server.cpp:123`,
   feeding an HTML text overlay. `AxisRecipe` is also not bound into the WASM module: the single
   occurrence of the string in `core/wasm/dc_engine_host.cpp` is a comment, and its
   `EMSCRIPTEN_BINDINGS` block exposes no axis type. So the browser can never reach this code.

3. **The day rung was already REACHED — the path is unscored, not unreached.** ENC-1391's ticket
   said "every scored tape is ~20 s, so `stepSeconds` never reaches a day". That is true of the
   scorer and false of this call site: `live_server` draws a hard-coded **100 × 1-hour** candle
   series (`live_server.cpp:390-392`), i.e. a 4.25-day domain, and `computeNiceTimeTicks(...,5)`
   selects **86400 s** on it — the `%b %d` rung, on every run, since the demo was written. What
   makes it latent is that `dc_live_server` is Dawn-gated (**DC-L01**) and its labels never enter
   `score.py`. The corollary: ENC-1391 **does** change human-visible output, the moment anyone
   configures `-DDC_FETCH_DAWN=ON`, and that output has not been looked at.

**Re-check** (from the repo root; `build/` from a default `cmake -B build`):

```bash
# 1 — the month-name forms are gone and the ISO rungs are in
grep -n 'return "%' core/include/dc/math/TimeFormat.hpp
# -> %H:%M:%S / %H:%M / %H:%M / %Y-%m-%d / %Y-%m / %Y   (no %b anywhere)
grep -c '%b' core/include/dc/math/TimeFormat.hpp
# -> 2   (both in the prose explaining what was removed, neither in a return)

# 2 — and the whole reachable tick ladder parses as a timestamp
ctest --test-dir build -R dc_enc1391_time_grammar --output-on-failure
# -> ENC-1391 time grammar: 77/77 PASS

# 3 — style selection still diverges: time.ts promotes on the DOMAIN, C++ sees only the step
grep -n 'crossesDay' packages/dc-wasm/src/chart/time.ts
# -> 277:  const crossesDay =   /   281:  if (crossesDay) return "date-time";
grep -n 'inline const char\* chooseTimeFormat' core/include/dc/math/TimeFormat.hpp
# -> 39:inline const char* chooseTimeFormat(float stepSeconds) {     (one argument)

# 4 — AxisRecipe's labels are suppressed by its only non-test caller
grep -n 'labelGeomId(), 0' core/demos/live_server.cpp
# -> 595, 603, 779, 788   (all four recompute sites)

# 5 — and AxisRecipe is not bound into the browser module
grep -n 'AxisRecipe' core/wasm/dc_engine_host.cpp
# -> 259:  // Steps mirror the d3_3 textSDF test + AxisRecipe/TooltipRecipe: ...   (a comment)

# 6 — the day rung IS selected by the demo's own data (4.25 d / 5 ticks -> 86400 s)
cmake -B build >/dev/null && cmake --build build --target dc_enc1391_time_grammar >/dev/null
ctest --test-dir build -R dc_enc1391_time_grammar -V | grep '4.25d'
# -> step is 86400s as expected  /  label='2023-11-15' parsesAsTimestamp  (was 'Nov 15')

# 7 — but that consumer is not built in the default configuration
cmake -B build 2>&1 | grep 'Skipping headless demo servers'
# -> -- Skipping headless demo servers (require DC_FETCH_DAWN=ON)
```

**Verified at** `ENC-1391 HEAD`, 2026-09-22 — every command above run in the ENC-1391 worktree at
that commit. `ctest --test-dir build` is **197/197** there (196 before this ticket). The
falsification is recorded in the PR: reverting the two rungs to `%b %d` / `%b %Y` turns
`dc_enc1391_time_grammar` red at `label='Nov 15'` produced by the real pipeline, not merely at the
format-string rows — the rung-string assertions were removed from a scratch copy of the test to
prove the ladder rows are not vacuous. **Nothing renderer-side was exercised**: `dc_gpu`,
`dc_json_host` and `dc_live_server` were never compiled (DC-L01).

**Note, ENC-1696 (2026-11-30): a third emitter, which DOES select by domain.** The manifest
`axis.x@1` labels a `scale.time@1` axis in `chooseTimeFormat`'s grammar and applies `time.ts`'s
promotion rule itself: a sub-day grid whose visible domain crosses a UTC day reads
`%Y-%m-%d %H:%M` (`%…:%S` under a minute), asserted by `dc_enc1696_axes` E2. It formats from f64
epoch-ms, not `formatTimestamp`'s f32 epoch-seconds. Point (1) above still holds for the
`chooseTimeFormat` / `AxisRecipe` path, which is unchanged.

**Workspace gate.** `specs/2026-09-19-chart-quality-bar/recheck.sh` pins the *old* behaviour on
purpose, and **two of its rows go RED** once this merges — which is the mechanism working, not a
regression. Both cite lines 1-20 of this header: `'chooseTimeFormat'` (the symbol is now at line
39, below the grammar comment) and `'%b %d|%b %Y'` (the month-name forms survive only as prose at
lines 26-27, deliberately placed **outside** the cited window so the row cannot pass on the
explanation of its own removal — DC-L01's sibling failure mode). Hole **H3** in
`harness/timestamp-grammar.json` / `harness/README.md` is closed on the emitter side and the spec
directory has to follow; it is not this repo's to edit (ENC-1384).

---


## DC-L-1709 — A manifest's `transforms` load and validate, and `Manifest::build` refuses to draw them 🟡

**Claim.** Since ENC-1709 the eleven transform ops (`transform.{filter, formula, window, bin,
aggregate, sort, stack, sample, join, lookup, customCompute}@1`) are registered instruction units,
so `Manifest::load` and `ManifestValidator` both ACCEPT a manifest whose marks draw `from` a
transform, or whose scale auto-domains over one (`domainFrom.data`). They are typed data-free —
each unit runs the real ENC-616 node's `inferSchema` (or the customCompute sandbox) — but
**nothing on the manifest path executes them**: `Manifest::build` never builds a `TransformDag`,
so a transform's output dataset has no bytes. `build()` therefore refuses, naming the mark or
scale and the transform (`TransformNotExecuted`), instead of drawing an empty frame.

**Why it bites.** "The validator says it is valid" is no longer "it renders" for exactly this one
case. Two of the three ContextKit few-shot anchors (candle + SMA, bin → aggregate → rect) are in
it. Before ENC-1709 those same manifests were refused at **load** (`UnknownTopLevelKey`
'transforms'), so nothing that used to render stopped rendering.

**Re-check.**
```bash
cmake --build build --target dc_enc1691_instruction_registry dc_uce_manifest_validate
./build/core/dc_enc1691_instruction_registry 2>&1 | grep 'refused at build'
# -> two PASS lines: the transform anchors load, and build() refuses them naming the transform
grep -n 'TransformNotExecuted' core/src/manifest/Manifest.cpp   # the two refusals in build()
grep -rn 'TransformDag' core/src/manifest/                      # -> (no output)
```

**Working around it.** Run the transform yourself (`TransformDag`, `StreamingScheduler`) and feed
its output into a manifest SOURCE, or point the mark at the transform's input source.

**Ticket.** None. Executing transforms in `Manifest::build` (a `TransformDag` per manifest, its
outputs ingested as the derived tables `finalizeTransforms` already defines) is new capability,
outside SPEC `specs/2026-11-30-manifest-view-plan` §6.

**Verified at** the ENC-1709 branch (base `d113b65`), 2026-11-30 — the re-check above run after
the port: both anchor PASS lines print, two `TransformNotExecuted` returns in `build()`, no
`TransformDag` under `core/src/manifest/`.

---

## DC-L-1710 — An append is O(Δ) to encode, but a widening auto-domain repacks the mark, and the device upload is still the whole buffer 🟡

**Claim.** ENC-1710 made a manifest append encode only the new rows: `Manifest::update` runs
`EncodePass::compileInto` from the last packed row, writing the tail into the render store at its
offset, and `ManifestSceneBinding` patches the scene in place. Before writing a byte the binding
checks its scene objects are intact and its store bytes unedited (store version); a control-path
delete, re-bind or write on one of them makes the next ingest repack, and a squatter on a
reserved id is refused before anything is written. Appending k rows touches exactly
k records per mark in the store's pending upload (dc_enc1710_incremental_append), the store is
byte-identical to one full `Manifest::build`, and a one-row append costs ~3–8 µs at N = 1e3…1e5
against ~0.37–25.6 ms for the full build it replaced (dc_enc1710_append_bench, this box). Two
things are still O(rows) per append:

1. **A mark is repacked whole whenever a scale it reads changes its mapping.** Bytes are baked
   through `scale->map()`, so a moved domain invalidates every packed row. `update()` compares
   each mark's `Scale::mappingKey` (domain, range, and whatever else `map()` reads) with the
   key it packed under, and repacks on any difference. Under an **auto-domained** scale
   (`domainFrom`) that is every append that widens the domain — for a time X, every append. A
   literal `domain` never repacks, and neither does a **fitted** Y scale (ENC-1697) between
   re-anchors: it encodes against a sticky reference domain and the fit is a transform, so it
   repacks only when the fit drifts past `kFitMaxRatio` (DC-L-1697 (3)). That is SPEC D10's
   intent; an auto-domained **X** is still the common repack today.
2. **The device upload is the whole buffer on every growing append.** `CpuBufferStore`
   records `gpuCapacity` as the exact CPU size after a full upload, and `needsFull()` forces a
   full re-upload whenever the CPU buffer is larger — which an append always makes it. So the
   CPU encode is O(Δ) and the dirty range is k records, but `uploadDirty()` pushes all N
   records (4,015,984 B at N = 1e5 in the bench). Fixing it means geometric device-capacity
   growth in the shared upload path, which the recipe path also uses (D7), so it is not done here.
3. **A control-path write into a manifest vertex buffer blocks that mark until a reload.** The
   binding cannot tell "our buffer, edited" from "the control path deleted ours and created its
   own on the id", and it will not destroy bytes it did not write. So once anyone else changes
   the bytes under a manifest vertex buffer (an `applyDataBatch` or `bufferKeepLast` aimed at a
   reserved id, a re-created buffer), every ingest that needs that mark is refused, naming the
   id, and nothing is written. Other marks stay on screen. `loadManifest` again recovers.

**Re-check.**
```bash
cmake --build build --target dc_enc1710_incremental_append dc_enc1710_append_bench
./build/core/dc_enc1710_incremental_append | tail -1          # ENC-1710 OK (incl. the auto-y repack cases)
./build/core/dc_enc1710_append_bench | sed -n 2,5p
#  -> bytes/append 40 at every N; device upload B = the whole buffer (55984 / 415984 / 4015984)
```

**Working around it.** (1): fit Y with a `fit.*` policy (no repack until a re-anchor) and
give X a literal `domain` wide enough for the session, until `follow.*`/pan (ENC-1698) moves X by
transform too. (2): none on this path. (3): do not
address the manifest's reserved id range (`0x70000000`+) from the control path; reload to recover.

**Ticket.** (1): ENC-1697 (Y, done), ENC-1698 (X). (2): None — a candidate for the render-path
owner, since `CpuBufferStore` is shared with the recipe path. (3): None.

**Verified at** the ENC-1710 branch (base `9ab52f3`), 2026-11-30 — the re-check above.

---

## DC-L-1695 — A stream source stores `x` as the raw bar ordinal, appends every record, and ignores the header offset 🟡

**Claim.** ENC-1695 added `source.stream@1`, `registerStreamSchema(json)` and `ingestFrame(bytes)`.
A manifest names a logical stream and the fields it uses. A treaty `StreamSchema` binds the stream's
`bufferId` to that name, and each record `[x][f0..fn-1]` is de-interleaved into the source's
columns. Frames on an unregistered bufferId are counted and dropped. The view equals the same data
ingested columnar (`dc_enc1695_source_stream`, and validate-node.mjs §3d on the shipped module).
The wasm grew 5,855,478 → 6,062,962 B (+207,484). It has four limits:

1. ~~**`x` is the f32 bar ordinal as sent, not a time.** The schema's `timeBasis` is parsed and
   kept (`streamSchema(id)->baseMs/periodMs`), but nothing turns `x` into epoch-ms. So a stream
   source's `x` column is `f32`, and a `scale.time@1` cannot bind it; use `scale.linear@1` over
   the ordinal. Applying the basis is for whichever ticket needs a time axis (ENC-1696).~~ —
   **struck 2026-12-01 (found by ENC-1784 running this entry's re-check): FIXED by ENC-1748**
   (`0d9e477`). `scale.time@1` binds a stream's ordinal `x` and maps it through the schema's
   time basis, t = baseMs + x * periodMs; the column itself is still the f32 ordinal. The
   re-check's "no hit" had been false since that merge (7 hits at `0ca5acb`).
2. ~~**Every record is appended.** A krn `Pack` tree can emit up to four records per bucket
   (SPEC D13), and each one becomes its own row, so a bucket can draw more than once. Op 2
   (`updateRange`) is refused by name. The consume rule (`latestPerBucket` / `append`) is
   ENC-1721.~~ — **struck 2026-11-30 (ENC-1721): FIXED by declaration.** Every
   `source.stream@1` now declares `consume` (no default). Under `latestPerBucket` a repeated
   bucket rewrites its row in place; only `append` still keeps every record. Op 2 is still
   refused. What the fix costs is **DC-L-1721**.
3. **The header's offset is not interpreted.** As with `applyDataBatch`'s APPEND, the record is
   appended at the end whatever offset it carries. A replay that overlaps records already
   ingested (for example after a reconnect) therefore duplicates them — **under `consume:
   "append"` only** since ENC-1721. Under `latestPerBucket` the overlapping records rewrite the
   buckets they name (keyed by `x`, not by the offset), so there is no duplicate, and an
   identical replay changes no byte (`dc_enc1721_consume_rule` D).
4. **A refused schema is not kept.** If the loaded manifest uses a field a schema lacks,
   `registerStreamSchema` fails and nothing is registered. A later manifest that would fit does
   not see the schema, so the producer must re-send it (the dataplane replays schemas to a joiner,
   SPEC D12 R4).

**Re-check.**
```bash
cmake --build build --target dc_enc1695_source_stream && ./build/core/dc_enc1695_source_stream | tail -1   # ALL PASS
grep -n "sch->baseMs" core/src/manifest/ManifestSceneBinding.cpp                  # (1) struck: the code applying the basis (ENC-1748)
grep -n "updateRange" core/src/manifest/ManifestSceneBinding.cpp                  # (2): the refusal
```

**Working around it.** (1): use a linear X over the ordinal. (2): request `onBucketClose` from
krn (ENC-1720) so there is one record per bucket. (3): reload the manifest before a full replay.
(4): re-send the schema after a manifest change.

**Ticket.** (1): fixed by ENC-1748. (2): fixed by ENC-1721 (consume rule); ENC-1720 (emit policy). (3)
under `append`, and (4): None.

**Verified at** the ENC-1695 branch (base `44bb322`), 2026-11-30, using the re-check above;
items (2) and (3) restamped on the ENC-1721 branch (base `c127091`), 2026-11-30, by
`dc_enc1721_consume_rule`; item (1) struck and the whole re-check run on the ENC-1784 branch
(base `0ca5acb`), 2026-12-01.

---

## DC-L-1721 — `latestPerBucket` rewrites a bucket at O(N), not O(Δ); and it keys by `x` 🟡

**Claim.** ENC-1721 added `source.stream@1`'s required `consume` param (SPEC D13). Under
`latestPerBucket` a record whose `x` equals a held row's `x` rewrites that row in place, last
write wins, including within one call. The picture equals a from-scratch ingest of the final
data, and the fits keep no trace of a superseded record (`dc_enc1721_consume_rule` A and C; with
the fold reset disabled, eight of its checks fail on the stale y fit). Five limits:

1. **A rewrite that changes a byte costs a full refold and repack, O(N).** The scales'
   auto-domains, the `fit.lifetime@1` fold and the discovered extent are running folds that only
   widen (ENC-1710), so a rewritten row cannot be folded out of them. The binding re-loads the
   same manifest and rebuilds from row 0, exactly as an ingest rollback already did. A **new**
   bucket stays O(Δ), and a rewrite that changes nothing (an identical replay) costs nothing
   extra. A krn `onUpdate` stream re-sends the newest bucket on every update, so under it
   most frames pay O(N). Request `onBucketClose` (ENC-1720) to make every record a new bucket.
2. **The key is the record's `x` lane, as f32 bits** (`-0` folded onto `+0`). Two buckets whose
   ordinals round to the same f32 (beyond 2^24) are one bucket. The header offset is still not
   read (DC-L-1695 (3)).
3. **A new bucket whose `x` is older than the newest row is appended at the end**, as `append`
   does; rows are not kept sorted by `x`. A line mark therefore joins it out of order.
4. **A constant candle `width` is shown at a history-dependent size, and a rewrite resets it.**
   Pre-existing (ENC-1698 view), seen here: a constant `width` is encoded as-is in the X
   reference's units, and the view transform scales it. Appends keep the sticky reference, so
   the shown half-width drifts down as discovered x grows (0.40 → 0.36 after one more bucket,
   with plain `append`). A byte-changing rewrite re-anchors from scratch and snaps it back to
   0.40, so under `onUpdate` the requested width alternates every bucket. The renderer resolves
   a candle's width from the bar pitch (DC-L12), which hides it whenever the request is at or
   over the pitch (the case in `dc_enc1721_consume_rule`, which compares lanes 0–4 and skips
   lane 5 for this reason). Below the pitch it can be visible. The engine's x encode of a
   constant size is the place to fix it, not the consume rule.
5. **`ingestColumns` into a `latestPerBucket` source is refused** by name: columnar rows would
   bypass the rule.

**Re-check.**
```bash
cmake --build build --target dc_enc1721_consume_rule && ./build/core/dc_enc1721_consume_rule | tail -1   # OK (0 failures)
grep -n "if (rewrote)" core/src/manifest/ManifestSceneBinding.cpp                                       # (1): the O(N) reload
grep -n "bucketKey" core/src/manifest/ManifestSceneBinding.cpp                                          # (2): the key
```

**Working around it.** (1): `onBucketClose` from krn (ENC-1720). (2): keep ordinals under 2^24.
(3): send buckets in order (embassy forwards krn's order).

**Ticket.** (1): ENC-1720 (emit policy) removes the cost for streams that use it. (2), (3), (5): None. (4): None yet; raised on ENC-1721 for Nick.

**Verified at** the ENC-1721 branch (base `c127091`), 2026-11-30, using the re-check above;
restamped on the ENC-1784 branch (base `0ca5acb`), 2026-12-01 (it touched `ManifestSceneBinding.cpp`;
the keyed sources' per-key merge, DC-L-1784, reuses this O(N) rewrite path and does not key by `x`).

---

## DC-L-1697 — A fit moves a whole mark through one transform, and f32 storage limits deep zoom 🟡

**Claim.** ENC-1697 added the `fit` section (SPEC `specs/2026-11-30-manifest-view-plan` D5,
D10, §5 Q8): `fit.visibleX@1`, `fit.lifetime@1`, `fit.fixed@1` and the modifier
`fit.includeZero@1`. Every continuous (`scale.linear`) scale a mark binds on a y channel must
name exactly one policy — there is no default, and the error names `fit.*`. Per D10 the fit
never re-encodes over discovered data: the scale encodes against a sticky **reference**
domain and the fit is a y scale+offset on a transform (`dc::FitState`,
`core/include/dc/manifest/Manifest.hpp`). What that design costs:

1. **Every y channel of a fitted mark must bind the fitted scale.** One transform moves the
   whole mark, so a constant (`"y2":{"value":0}`) or a second scale beside a fitted one would
   land in the wrong place; it is refused at load, by name, citing this entry. The common case
   is volume bars measured from zero.
2. **The transform is per fitted SCALE, not per pane.** `ManifestSceneBinding` creates one at
   `kIdBase + kTransformOffset + i` and attaches it to the scale's marks. A draw item carries ONE
   transform, so with a `layout.pane@1` (ENC-1711) a fitted mark carries the plot-box transform
   COMPOSED with its fit (L.x; L.sy·F.y), re-composed on every fit or surface-size change, and
   not the bare plot-box one. `follow.*`/pan (ENC-1698) must compose into the same transform,
   not replace it. *(ENC-1698 did: the view window is the x half of both the base and the
   fit transforms, L.sx·V — DC-L-1698.)*
3. **A re-anchor is a full re-encode.** When the fit and the reference differ by more than
   `kFitMaxRatio` (8) in span or position, the reference moves to the fit. Measured
   (`dc_enc1697_fit_precision`, H = 4096 px): the transform's worst f32 error grows as R²
   **and does not depend on the price's magnitude** — 0.016 px at R = 8, 0.25 px at R = 32. So
   a continuous zoom re-encodes once per 8x.
4. **f32 STORAGE, not the fit, limits deep zoom.** The column dtype is f32, so a price is
   quantized before any fit runs: above 131,072 a 0.01 tick is not representable (BTC at
   1.4e5: ulp 0.0156), and with only 0.01% of the price visible on a 4096 px plot the
   quantization alone is 1.5-2.3 px at every magnitude measured. At 0.1% (BTC: ~$98 tall) it is
   0.15-0.22 px. Encoding raw values instead of against a reference would be worse (3-4 px at
   0.01%), which is why the reference is anchored at the data.
5. **Size: +276,424 B of `.wasm`** (5,483,691 → 5,760,115, measured on the merge with ENC-1711,
   review fixes included; +268,342 B on ENC-1693's base before them); 71 of 183 `libdc.a` members are now extracted (66 of 178
   before) — the five new ones are the fit files.
6. `fit.visibleX@1` is **O(rows)** per refit (the window is not assumed sorted), and its window is
   the x scale's domain until a host calls `setVisibleXWindow`. ~~**No wasm export sets the window
   yet** — that is ENC-1698's `setViewportInput`.~~ *(Struck 2026-11-30, ENC-1698: the view
   window that `follow.*` and `setViewportInput` move is now the window `fit.visibleX@1` reads,
   in the browser too — DC-L-1698; `dc_enc1698_follow_viewport` section H.)*
7. A fitted scale may not also declare `domain`/`domainFrom` (the fit owns the domain), and a
   band/point/time scale on y takes no fit and needs none.

**Re-check.**
```bash
cmake --build build --target dc_enc1697_fit_policies dc_enc1697_fit_precision
./build/core/dc_enc1697_fit_policies | tail -1     # -> 58 passed, 0 failed
./build/core/dc_enc1697_fit_precision | grep -E 'R = |PASS|FAIL'
#  -> R = 8 worst 0.01563 px <- shipped; PASS
./build/core/dc_enc1697_fit_policies | grep 'DC-L-1697'   # (1): the constant-y refusal
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm       # 5760115 at ENC-1697; 5855478 after ENC-1710
```

**Working around it.** (1) bind the baseline to a column of zeros on the same scale, or draw
the volume in its own pane with `fit.fixed@1`/`fit.lifetime@1` + `fit.includeZero@1` and y on
the scale. (4) for a price above 2^17 whose cent matters, ingest it offset by a session
anchor (`price - anchor`); no instruction does this yet.

**Ticket.** ENC-1698 for (2) and (6) — both done (2026-11-30). None for (1), (3), (4), (5), (7).

**Verified at** the ENC-1697 branch merged with `cc5c2d6` (ENC-1711), 2026-11-30 — the
re-check above: 58/58, precision PASS at R = 8, 5,760,115 B.

---

## DC-L-1748 — A clock-time stream axis is labelled in wall-clock time, but everything else about the scale is still in bars 🟡

**Claim.** ENC-1748 lets `scale.time@1` map a `source.stream@1` source's ordinal `x` lane (its
bar number), through the stream schema's `timeBasis`: bar `x` is at `t = baseMs + x * periodMs`.
The x axis picks its ticks on the clock grid in that time, labels them in the ENC-1391 grammar
and places each at bar `(T - baseMs) / periodMs`; `viewportState()` adds
`time: {t0, t1}` (epoch-ms) for the window. A schema with no `timeBasis` is **refused by name**
(`BadParam`, path `scales['<id>']`), whichever of schema and manifest arrives second — never a
fallback to bar numbers. What it does not do:

1. **The scale's own units are bars, not epoch-ms.** Its domain, a literal `domain` (`[0, 60]` is
   60 bars), `setVisibleXWindow`, the viewport's `x0`/`x1`/`extent` and every region request stay
   in the x lane's units, exactly as on `scale.linear@1`: discovered space (DC-L-1717/1718) is
   measured in bars and the encode reads the f32 lane. Only the ticks and `viewportState().time`
   are wall-clock. Decided here because a literal `domain` must exist before any schema (it sizes
   the followed window), and the basis is known only once the schema arrives.
2. **One kind of time per scale.** A `scale.time@1` maps epoch-ms timestamp columns or ONE
   stream's bars; mixing them, or two streams, is refused by name at load (`DTypeMismatch`,
   "one kind of time value").
3. **Before the schema arrives the axis draws no ticks** (with a literal domain it has a window,
   but no basis to label it) and `guideWarnings()` says so; the next guide refresh after
   `registerStreamSchema` draws them. A non-stream f32 column, or a stream's non-`x` field, is
   still refused (`DTypeMismatch`, now naming what scale.time@1 maps). A schema registered
   inside a `beginFrame` transaction redraws the axis at the next `setSurfaceSize` (every
   render) instead, since guides are scene edits.
4. **Only a stream source's own `x`.** A transform's output over a stream source is a derived
   source with no stream, so `scale.time@1` on its `x` is refused (`DTypeMismatch`) even though
   the bars still carry the stream's basis. Transforms do not draw yet anyway (DC-L-1709).
5. **Size: +23,324 B of `.wasm`** (6,888,850 → 6,912,174). No new Embind method (40) and no new
   translation unit: `ScaleTime`, `AxisV1` and the binding were already linked.

**Re-check.**
```bash
cmake --build build --target dc_enc1748_stream_time && ./build/core/dc_enc1748_stream_time | tail -1   # -> OK (0 failures)
./build/core/dc_enc1748_stream_time | grep "bar 72"           # the 01:15 tick pinned at (01:15 - 00:03) / 1 min
node packages/dc-wasm/scripts/validate-node.mjs | sed -n '/(ENC-1748)/,/\[surface\]/p' | grep -c FAIL   # -> 0
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm          # 6912174 at ENC-1748
```

**Working around it.** (1) Convert at the edge: `t = baseMs + x * periodMs` (or read
`viewportState().time`). (2) One time scale per stream. (3) Register the schema first.

**Ticket.** None — (1)–(4) are the design (ENC-1748, Nick 2026-12-01: real clock time, no
bar-number stopgap); (5) is a measurement.

**Verified at** the ENC-1748 branch on `3a27923`, 2026-12-01 — the re-check above.

---

## DC-L-1718 — Rediscovery asks and nothing answers; a sliding window still repacks, once per quarter-bound 🟡

> **ENC-1785 (2026-12-01):** everything below now also holds for a KEYED source, along the key
> its marks place x by and in its compact steps; a keyed request adds `ranges` and is answered
> with `ingestRegionRanges` (DC-L-1785). Item (5)'s `timeBasis` requirement is the `[x][fields]`
> layout's; a keyed source needs that key's compact form instead. Items (1), (3), (4), (6) are
> unchanged. Re-checked at the ENC-1785 branch (base `cc9f8b2`): `dc_enc1718_discover` 0 failed,
> `validate-node` ENC-1718 section 0 FAIL, the census PRESENT x3; the size line is now
> DC-L-1785 (7)'s.

**Claim.** ENC-1718 added the `discover` section (SPEC `specs/2026-11-30-manifest-view-plan`
D10, §2.3): `discover.onEnter@1 {source}` lets the view enter a stream source's undiscovered space
and queues a region request `{id, source, stream, x0, x1}` per uncovered interval;
`discover.bound@1 {source, extent}` (which requires `onEnter` on the same source, so what it
evicts can come back) keeps `extent` bars around the view — centred on it, never past the newest
discovered bar, never smaller than it. The host polls `takeRegionRequests()` and answers with
`ingestRegion(stream, x0, x1, records)` — two new Embind methods. `follow.live@1` +
`discover.bound@1` is a sliding window; there is no window unit and no window code path. What it
does not do:

1. **Nothing answers a request yet.** No transport calls the exports (data-backed rediscovery
   waits on the krn data layer's chart fill, SPEC §2.3 / §5 Q10–Q11). A request stays IN FLIGHT
   (not asked again) until a reply overlapping it arrives — accepted or refused, whole or partial;
   the reply retires the request whole, and whatever it did not discover is asked again — or live
   data covers it, the bound clips it, or `loadManifest` / `clearManifest`. There is no timeout: a
   reply that never comes leaves its interval un-asked until one of those happens.
2. **With `discover.onEnter@1` the window is not clamped at all.** Unloaded space is
   discovered-and-empty, so a pan may go anywhere — past the oldest bar or past the live edge
   into the future — and every bar it uncovers is requested. A future region answered empty is
   still filled by live data when it arrives (a region is authoritative only for the x values it
   carries). Without the unit the ENC-1698 clamp to the held rows is unchanged. Under a follow
   policy the pin is the newest LIVE bar seen, so "back to live" after the newest bars were
   evicted goes there and requests them, rather than showing stale held bars.
3. **Nothing is asked before data — unless the manifest declares a starting range (ENC-1786:
   `discover.start@1`, DC-L-1786); then the view asks for its backfill.** Before a source holds
   anything, the X window is the scale's placeholder domain, so nothing is requested. The first
   live bar at `x` under `follow.live@1` then requests `[x - w, x)` — the history request D10
   wants, which nothing serves today ((1)).
4. **A bounded sliding window still repacks, once per `extent`/4 bars.** Eviction shrinks the
   table, and a shrink repacks the source's marks (DC-L-1717 (6)), O(rows held). Hysteresis makes
   it run only when the bound is overrun by `max(1, extent/4)` bars, so between `extent` and
   1.25 × `extent` bars stay discovered and the repack amortises to ~4 rows per new bar
   (measured: 7 evictions over 300 one-bar frames at `extent` 100). Without it the review
   measured 56 ms per bar at 20,000 bars held.
5. **x is a bar ordinal, and everything is whole bars.** A live record now discovers its whole
   bar `[x, x + 1)` (ENC-1717 recorded `[x, nextafter(x))`, which left a sliver between live data
   and a region starting at the next bar). This applies to every stream source, bucketed or not:
   the D9 schema defines x as the bar ordinal. Requests are snapped out to whole bars, and both
   units require the stream's schema to carry a `timeBasis` — refused by name, whichever of schema
   and manifest arrives second.
6. **A request carries no manifest hash** (SPEC §5.2 (3)). `loadManifest` drops the queue and the
   in-flight set, but a reply that arrives after a manifest change is ingested into the new view
   if its stream is still bound.
7. **`discover.*` is optional, also for a live stream** (SPEC §5 Q8's rev-2 sub-question): without
   it a pan moves only over the rows held, which is ENC-1698's behaviour, not a guessed policy.
8. **Size: +214,774 B of `.wasm`** (6,674,076 → 6,888,850): `ingestRegion` and `evictOutside`,
   dead-stripped under ENC-1717, are now linked, plus the three discover TUs. 40 Embind methods
   (`grep -c '      .function("' core/wasm/dc_engine_host.cpp`); 83 of 195 `libdc.a` members
   extracted.

**Re-check.**
```bash
cmake --build build --target dc_enc1718_discover
./build/core/dc_enc1718_discover | tail -1                          # -> PASS (0 failed)
./build/core/dc_enc1718_discover | grep hysteresis                  # (4) 7 evictions over 300 bars
node packages/dc-wasm/scripts/validate-node.mjs | grep -A50 'ENC-1718)' | grep -c FAIL   # -> 0
bash packages/dc-wasm/scripts/wasm-census.sh takeRegionRequests ingestRegion discoverStep   # PRESENT x3
git grep -nEi 'slidingWindow|window\.\*|"window\.' -- core/src/manifest core/include/dc/manifest   # -> nothing
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                # 6888850 at ENC-1718
```

**Working around it.** (1) reload, or let the bound clip a stale request. (4) choose `extent`
for memory; its repack cost is amortised, not per bar.

**Ticket.** The D10 transport tickets, filed when the chart fill is scheduled (SPEC §2.3), for (1)
and (6). None for (2)–(5), (7), (8).

**Verified at** the ENC-1718 branch on `7295f2c`, 2026-11-30 — the re-check above.

---

## DC-L-1717 — Discovered space is a mechanism with no caller: no policy, no wasm export, and the view still clamps to the rows 🟡

> **ENC-1718 (2026-11-30):** (1) and (2) are answered by the `discover.*` units — see
> **DC-L-1718**. `ingestRegion` and `evictOutside` are now in the module (the census below reads
> PRESENT / PRESENT), and under `discover.onEnter@1` the view is not clamped at all. A live
> append now discovers its whole bar, `[min(new x, live end), max(new x) + 1)` — (4)'s range
> below, closed one bar further.

**Claim.** ENC-1717 gave `ManifestSceneBinding` discovered space (SPEC
`specs/2026-11-30-manifest-view-plan` D10, §2.3): `discoveredExtents(source)` (the half-open X
intervals each `source.stream@1` source holds), `ingestRegion(stream, x0, x1, records)` (a region's
D9 records inserted wherever in X they fall, re-encoding only the rows from the insertion point
through `compileInto`) and `evictOutside(source, x0, x1)`. A region with no records is
discovered-and-EMPTY. What it does not do:

1. **Nothing calls it.** There is no `discover.*` unit deciding when to request or evict, no
   `takeRegionRequests()` and no Embind export: that is ENC-1718. No transport carries a region
   either; data-backed rediscovery waits on the krn data layer's chart fill (SPEC §2.3, Nick
   2026-11-30). The shipped wasm carries only the live half: the census finds
   `noteLiveAppend`, `mergeAppend`, `replaceRows` and `rowsChanged` PRESENT (a late live frame
   is merged by x, (5)) and `ingestRegion`, `evictOutside` ABSENT (dead-stripped, ENC-984).
   Size: **+143,715 B** (6,530,361 → 6,674,076, measured on the merge with `d0b1d4b`).
2. **The view window still clamps to the ROWS, not to the discovered intervals.** DC-L-1698 (3)'s
   clamp is `[min x, max x]` of the held rows: a gap between two held intervals can be panned
   over (it draws nothing), and discovered-and-empty space past the last row cannot. Deciding
   what a pan does at an extent's edge is the `discover.*` policy (ENC-1718).
3. **Only a stream source has extents.** X is the record's x lane, the column `x` of a
   `source.stream@1` source. A `source.columns@1` source has no declared x lane, so it reports no
   extents and `evictOutside` refuses it by name.
4. **A live append is assumed contiguous with the live data before it.** It discovers
   `[min(new x, previous live end), max(new x)]`, so a reconnect after an outage marks the outage
   discovered. The engine has no signal for an outage; a later region over it replaces nothing
   (the region is authoritative only for the x values it carries) and so cannot clear it.
5. **A late live append costs a merge, not a tail write.** A stream source's rows are always
   sorted by x, so a live frame behind the held tail (after a region past the head, or a late
   frame) is merged by x, re-encoding from the first moved row — and, like a region, it refolds
   the streaming state from row 0 (7). An in-order live frame is still a pure tail write.
   Under ENC-1721's `latestPerBucket` the frame's in-place rewrites are applied inside that
   merge, and any reorder drops the x → row bucket index so it is rebuilt from row 0 (test H).
6. **Eviction repacks; only an insert is incremental.** Dropping rows shrinks the table, and a
   tail write cannot truncate the store, so the source's marks repack (eviction is not the live
   hot path). An insert before the head re-encodes rows `[k, n)` — `[k-1, n)` for a line — unless
   it widens an auto-domain, which repacks as any widening append does (DC-L-1710).
7. **A non-append change refolds the streaming state from row 0.** The scales' auto-domains, the
   `fit.lifetime@1` folds and the view extent drop their O(Δ) high-water marks and rescan the
   table (a scan, not an encode). After an eviction the lifetime fit and the auto-domain forget
   the evicted extremes, as "lifetime is the discovered extent" (ENC-1697) requires.

**Re-check.**
```bash
cmake --build build --target dc_enc1717_discovered_space
./build/core/dc_enc1717_discovered_space | tail -1    # -> OK (0 failures)
./build/core/dc_enc1717_discovered_space | grep -c 'from byte'   # (6) tail-only re-encode: 8
bash packages/dc-wasm/scripts/wasm-census.sh ingestRegion mergeAppend      # (1) ABSENT / PRESENT (PRESENT / PRESENT since ENC-1718)
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                     # 6674076 at ENC-1717 (6888850 at ENC-1718)
```

**Working around it.** (2) none until ENC-1718. (4) evict the outage span and re-ingest it as a
region once there is a source for it.

**Ticket.** ENC-1718 for (1) and (2). None for (3)–(7).

**Verified at** the ENC-1717 branch merged with `main` at `d0b1d4b`, 2026-11-30 — the re-check above.
Restamped on the ENC-1718 branch (on `7295f2c`), 2026-11-30: OK (0 failures), 8 tail-only
re-encodes, census PRESENT / PRESENT, 6,888,850 B.

---

## DC-L-1698 — The view window pans only over discovered space, needs ONE X scale, and liveness is known only once a schema arrives 🟡

**Claim.** ENC-1698 added the `follow` section — `follow.live@1` and `follow.holdOnPan@1`
(SPEC `specs/2026-11-30-manifest-view-plan` D5, D10, §5 Q8) — and a view X window on
`dc::Manifest` (`ViewState`, `core/include/dc/manifest/Manifest.hpp`) that a follow policy pins
to the newest row and `setViewportInput` pans / zooms / resets. Over discovered space a view
change writes the x half of the manifest's transforms and no vertex byte (the marks encode against
a sticky X reference, as a fit does). What it does not do:

1. **Liveness is the stream SCHEMA's, so "a live stream needs follow.*" is checked when schema
   and manifest meet, not by `ManifestValidator`.** A `source.stream@1` source is live when the
   `StreamSchema` bound to its stream says `live` (ENC-1695). `ManifestSceneBinding` refuses the
   pair, naming `follow.*`, whichever arrives second (`loadManifest` or `registerStreamSchema`,
   test section M and validate-node §3e). A data-free validation cannot know it: a manifest that
   will draw a live stream validates without a follow policy until its schema is registered. The
   load-time rule over `ManifestModel::Source::live` (which a transform inherits from its input)
   is the seam for a source unit that knows liveness at load; no shipped unit sets it today, so it
   is proven with a test-only unit (sections B and L4). `source.columns@1` makes no liveness claim.
2. **Every mark must place x through ONE continuous X scale.** One transform moves a whole mark,
   so a constant x or a second X scale would be moved to the wrong place. With a follow policy
   that is a load error; without one, the manifest loads and `setViewportInput` is refused —
   both by name, citing this entry. A band/point X scale has no window to pan.
3. **No rediscovery.** The window is clamped to discovered space (the x range of the loaded
   rows); panning past it stops there. Requesting the space beyond is D10's `discover.*` units
   (ENC-1718). ENC-1717 built the engine side a request lands in (`ingestRegion`,
   DC-L-1717), and a region before the head does extend this clamp. **ENC-1718:** a manifest
   that declares `discover.onEnter@1` is not clamped and requests what it uncovers
   (DC-L-1718); without it this item stands.
4. **A re-anchor is a full re-encode,** exactly as for a fit (DC-L-1697 (3)): a zoom or pan that
   takes the window past `kFitMaxRatio` (8) of the X reference re-encodes once and the view
   transform returns to identity. Within it a pan, zoom or reset touches no byte, and an append
   under `follow.*` stays an O(Δ) tail write (ENC-1710), because the reference holds. The
   price: while the view is in force, the encoded x BYTES depend on the view's history (which
   reference is held), so they can differ from a fresh load + build over the same rows; only the
   SHOWN position (bytes through the transform) is identical. The same holds for a fit's y
   (DC-L-1697). A reset with no follow policy whose reference had moved re-encodes once, back
   onto the X scale's own domain.
5. **The pin is the newest row's x exactly,** so a bar centred on it has its right half past the
   plot box's right edge (scissored). There is no right padding instruction.
6. **The camera is not persisted** (D5: it stays client-side). It survives an ingest (including a
   rolled-back one) and is reset by `loadManifest`. Y is the fit's: `setViewportInput` moves X only.
7. **Size: +90,655 B of `.wasm`** (6,062,962 → 6,153,617, measured on the merge with ENC-1695), four
   new Embind methods (35 in all: `setViewportInput`, `viewportState`, and the render-store
   readers `getRenderBufferBytes` / `renderBufferVersion`, without which "a pan does not
   re-encode" could not be checked against the shipped module, since `getBufferBytes` reads the
   ingest store — validate-node §3d's stream-vs-columnar byte comparison had been comparing two
   empty arrays through it, and now reads the render store). 76 of 188 `libdc.a` members are
   extracted; the three new ones are the follow files.

**Re-check.**
```bash
cmake --build build --target dc_enc1698_follow_viewport
./build/core/dc_enc1698_follow_viewport | tail -1            # -> 69 passed, 0 failed
./build/core/dc_enc1698_follow_viewport | grep 'DC-L-1698'   # (2): both refusals
node packages/dc-wasm/scripts/validate-node.mjs | grep -A40 'ENC-1698' | grep -c PASS   # -> 37 (38 since ENC-1718: its section starts inside the 40-line window)
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm         # 6153617 at ENC-1698
```

**Working around it.** (1) register a stream's schema before validating a manifest that draws
it, or give every manifest that draws a `source.stream@1` a follow policy. (2) one X scale per
pane: split marks on another X scale into their own manifest. (5) declare the X domain a bar
wider than the window you want.

**Ticket.** ENC-1717/ENC-1718 for (3). None for (1), (2), (4), (5), (6), (7).

**Verified at** the ENC-1698 branch merged with `95b6213` (ENC-1695), 2026-11-30 — the re-check
above: 69/69, the Node section PASS, 6,153,617 B.

---

## DC-L-1693 — The browser manifest path takes numbers only and cost 2.40 MB (its per-ingest full rebuild is fixed by ENC-1710) 🟡

**Claim.** ENC-1693 put the manifest layer in the browser module: `manifestCatalogue()`,
`loadManifest(json)` and `ingestColumns(sourceId, { column: ArrayLike<number> })` on
`DcEngineHost`, all thin marshalling over `dc::ManifestSceneBinding`
(`core/include/dc/manifest/ManifestSceneBinding.hpp`). It works — a v0 candle + line manifest
loads, ingests and becomes draw items in the scene `render()` walks — with five limits:

1. ~~**Every ingest recompiles the whole view.** `ingestColumns` re-runs `Manifest::build` over all
   rows and deletes + recreates the manifest's draw items, geometries and vertex buffers. O(rows)
   per call, not O(Δ). The O(Δ) path (`EncodePass::compileInto`) is ENC-1710.~~ — **FIXED by
   ENC-1710 (2026-11-30).** `ingestColumns` now runs `Manifest::update`, which encodes only the
   appended rows through `compileInto` into the render store and patches the scene objects in
   place (same ids, nothing re-created). What is still O(rows) per append — a widening
   auto-domain, and the device upload — is **DC-L-1710**.
2. **Only `f32` and `timestamp` columns are usable.** A numbers-only call has no category
   dictionary and no offsets buffer, so a source with a `cat` or `list` column is refused at
   ingest by name (`DTypeMismatch … 'k' (cat) … DC-L-1693`) and nothing is appended; a band/point
   scale over a cat column therefore loads but cannot be fed. An **`i32`** column can be ingested,
   but `Encoding` reads a channel field only as f32/timestamp and `LinearScale` folds a domain only
   from f32, so a manifest binding an i32 column to a channel or an auto-domain is refused at
   **load**, by name, instead of loading and then never drawing. `timestamp` is an integral JS
   number, exact to 2^53 (a `BigInt64Array` is refused); `f32` must be finite and in float range
   (NaN would poison a running auto-domain for good).
   *Also:* `loadManifest`/`ingestColumns` refuse while a `beginFrame` transaction is open (they
   edit the active scene and must not join the caller's frame), and the manifest owns its draw
   items' style — a control-path edit to one is overwritten by the next ingest.
3. **A mark has no draw item until it has vertices.** `bindDrawItem` refuses a 0-vertex
   geometry, so right after `loadManifest` (no rows) `drawItemCount()` has not grown; a mark
   appears on the first ingest that gives it vertices (a line needs two rows).
4. **The manifest's scene objects live in a reserved id range**, `0x70000000` up (pane +1,
   layer +2, marks from +16). A control-path object holding one of those ids makes `loadManifest`
   fail by name rather than draw into it; an `applyDataBatch` aimed at one of the manifest's
   vertex buffer ids is not guarded.
5. **Size: +2,403,842 B of `.wasm`** (3,034,126 → 5,437,968, +79%; `.js` +5,954 B; ENC-1711 and ENC-1710 then
   added more: see the restamps below), not the
   +125,046 B EncodePass floor DC-L-1112 measured. The census says why: 48 more `libdc.a` members
   (16 → 64) and 8,037 more functions (8,935 → 16,972). `InstructionRegistry::global()` registers
   every built-in unit, and since ENC-1709 that includes the eleven `transform.*@1` units, which
   pull in the transform engine (`Expr`, `Join`, `Aggregate`, `Sort`, `Stack`, `Sample`, `Filter`,
   the `Transform*` units, `TransformV0`) — roughly 3,150 of the 8,037 new functions — although
   `Manifest::build` cannot execute a transform (DC-L-1709). They are there because D8 is one
   vocabulary: dropping them from the wasm registry would make `manifestCatalogue()` differ from
   the committed `catalogue.json`.

**Not verified by ENC-1693: pixels.** Node has no WebGPU, so `validate-node.mjs` proves the scene
objects (pipelines, formats, vertex counts, and natively the exact bytes) and not a rendered
frame. The manifest's scales map to the full clip range (`range: width|height`); there is no plot
box, axis or fit on this path yet (ENC-1711, ENC-1696, ENC-1697). *(ENC-1711: a manifest that
declares `layout.pane@1` now has a plot box — DC-L-1711. ENC-1697: the fit arrived —
DC-L-1697. The axis is still absent.)*

**Re-check.**
```bash
cmake --build build --target dc_enc1693_manifest_scene && ./build/core/dc_enc1693_manifest_scene
#  -> ENC-1693 PASS (scene == compile output byte for byte; every refusal named; D7 pane survives)
node packages/dc-wasm/scripts/validate-node.mjs | sed -n '/\[manifest\]/,/\[surface\]/p'
#  -> manifestCatalogue() === committed catalogue.json; +2 draw items; candle 20 -> 21 instances
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm   # 5855478 (5760115 before ENC-1710, 5437968 at ENC-1693)
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh \
  dc::Manifest::load dc::EncodePass::compile dc::catalogueJson dc::ManifestSceneBinding::ingestColumns
#  -> all PRESENT, exit 0
```

**Working around it.** (1) is fixed (ENC-1710). For (2), map categories
(or integers) to an `f32` code column and use a linear scale. For (5), nothing on this path; the budget is a
decision for SPEC `specs/2026-11-30-manifest-view-plan` (a wasm registry without the transform
units would be a second vocabulary, which D8 forbids).

**Ticket.** ENC-1710 for (1), done. None for (2)–(5); (2) is likely `source.stream@1`'s (ENC-1695).

**Verified at** the ENC-1693 branch (base `2316a52`), 2026-11-30 — the re-check above: native
test PASS, the node block PASS, 5,437,968 B, the four symbols PRESENT.
**Restamped** on the ENC-1711 branch (base `9ab52f3`), 2026-11-30 — native test PASS, the node
block PASS, the four symbols PRESENT; the module is now **5,483,691 B** (+45,723 B for
`layout.pane@1`, the layout box and `setSurfaceSize`, DC-L-1711). Limits (1)–(5) unchanged.
**Restamped** on the ENC-1697 branch (merged with `cc5c2d6`), 2026-11-30 — native test PASS,
the node block PASS, four symbols PRESENT; the module is now **5,760,115 B** (+276,424 B for the
four `fit.*` units, **DC-L-1697** (5)), so the `stat` line above reads 5760115.
**Restamped** on the ENC-1710 branch (merged with `main` at `316c585`), 2026-11-30 — native test
PASS, the node block PASS, the four symbols PRESENT; the module is now **5,855,478 B**
(+95,363 B over `main`'s 5,760,115 for `Manifest::update`, `compileInto` and the binding's reconcile). Limit (1) is fixed.
**Restamped** on the ENC-1696 branch (merged with `main` at `c127091`), 2026-11-30 — native test
PASS, the node block PASS, the four symbols PRESENT; the module is now **6,421,260 B** (+267,643 B
over `main`'s 6,153,617 for the axis units, the guide drawing, `computeNiceTicks64` and the three
new exports, **DC-L-1696**). Limits (2)–(5) unchanged.

---

## DC-L-1711 — A manifest's gutters are render-target pixels, and resolve only once `render()` gives a size 🟡

**Claim.** ENC-1711 added `layout.pane@1` (`core/src/manifest/instructions/LayoutPane.cpp`,
`core/include/dc/manifest/LayoutBox.hpp`): a pane rect, its plot box, and four gutters that other
instructions reserve with `ManifestModel::reserveGutter`. With no reservation the plot box is the
pane (identity transform, full pane region; every encoded byte equals the no-layout manifest's).
Three things about it will surprise the first instruction that reserves (ENC-1696):

1. **A reservation is in SURFACE pixels** — the `w`/`h` of `render(w,h)`, i.e. the canvas's
   backing store — **not CSS pixels.** A 40px gutter is 20 CSS px on a devicePixelRatio-2
   display. The TS `chart/plotbox.ts` gutters are CSS pixels; the two are not the same unit. An
   axis unit must size its reservation from the label size it actually renders at, in the same
   surface pixels.
2. **A gutter needs a size, and the browser host learns it only from `render()`.**
   `ManifestSceneBinding::setSurfaceSize` is called by `DcEngineHost::render` before each draw.
   Until the first `render()`, a manifest with a non-zero reservation has no plot box: its marks
   are not wired (`drawItemCount()` does not grow) and `layoutRefusal()` says the size is not
   known. Zero reservations need no size. The same refusal-and-no-marks applies when the gutters
   leave less than one pixel of plot area; the marks reappear on the first size that fits. Neither refusal is
   on the wasm surface yet — the native `layoutRefusal()` is not exported.
3. **One pane per manifest, and its scissor IS the plot box.** The binding sets the manifest
   pane's region to the plot box and attaches one transform (`kIdBase+3`, pane-local clip → plot
   box) to every mark. Anything drawn in a gutter (ticks, labels) must therefore go in ANOTHER
   pane created after it (DC-L18), or it is scissored away silently. A candle's fixed-pixel wick
   and any half-width past the scale's range end are clipped at the plot-box edge, not drawn
   into the gutter.

Nothing in the built-in registry reserves a gutter yet, so in today's module every layout plot box
equals its pane; the reservation path is exercised only by a test-only unit.

**Re-check.**
```bash
cmake --build build --target dc_enc1711_layout_pane && ./build/core/dc_enc1711_layout_pane
#  -> ENC-1711 PASS (40px left at 800x600 => plot xMin -0.9; at 400x300 => -0.8; 30px wide =>
#     no marks + "left 40" refusal; unknown size => "not known")
node packages/dc-wasm/scripts/validate-node.mjs | sed -n '/layout.pane@1 (ENC-1711)/,/\[surface\]/p'
#  -> catalogue lists layout.pane@1; identity transform; pane region [-1,1]^2
```

**Working around it.** (1) Multiply a CSS-pixel size by `devicePixelRatio` before reserving it.
(2) Call `render()` once before reading the scene of a manifest that reserves. (3) Create the
furniture pane after the manifest pane, at `FULL_CLIP_REGION`, as `useEngineAxis` does.

**Ticket.** ENC-1696 (the first reserving unit) owns (1) and (3); exporting `layoutRefusal()` is
None yet.

**Restamped by ENC-1696 (2026-11-30): (1) and (3) are FIXED; (2) is narrowed.**
(1) A reservation is now in **layout (CSS) px**: `computePlotBox` takes a pixel ratio
(`ManifestSceneBinding::setPixelRatio`, wasm `setPixelRatio(window.devicePixelRatio)`), and a
gutter of N layout px is N x ratio surface px. The ratio defaults to **1**, where the arithmetic is
byte-identical to ENC-1711's (`2.0 * 1.0 / W` == `2.0 / W`), so a caller that never sets it sees
no change. (3) `axis.x@1` / `axis.y@1` draw in their own guide pane (`kIdBase+4`, region = the
layout pane, no clear colour), created by the binding after the manifest pane (DC-L-1696).
(2) `DcEngineHost::render(w,h)` now records the size **before** it needs a WebGPU adapter, so the
layout resolves in node and on a box with no adapter too; a manifest that reserves still has no
plot box until the first `render()`.

**Verified at** the ENC-1711 branch (base `9ab52f3`), 2026-11-30 — both re-checks above PASS.
**Restamped** on the ENC-1696 branch (merged with `main` at `c127091`), 2026-11-30 — both
re-checks above PASS unchanged (ratio 1).

**Amended by ENC-1812 (2026-12-01): (1) was reachable from the raw module only.** The `EngineHost`
wrapper — what customer-layer holds — had no `setPixelRatio`, so the fix above was unreachable to
a browser app and a ratio-2 screen drew 13 px labels at 6.5 px. `EngineHost.setPixelRatio(ratio)`
now forwards to it on the manifest-path queue (never overtaking an earlier `loadManifest`; it holds
across manifests). Re-check: `pnpm exec vitest run packages/dc-wasm/src/EngineHost.pixelRatio.test.ts`
(ratio 2: 128 device-px gutter and label glyphs 2x as tall; ratio 1 byte-identical to never calling it).
**Still open:** the ratio reaches gutters, axis fonts and axis line widths only — a manifest
**data** mark gets no `lineWidth`, so at ratio 2 a data line is physically half as thick
(`grep -n lineWidth core/src/manifest/ManifestSceneBinding.cpp`: only `styleCmd` and the guide
site). Ticket ENC-1813.

---

## DC-L-1696 — A manifest axis's gutter is sized at load, its y title is horizontal, and its text is ASCII 🟡

**Claim.** ENC-1696 added `axis.x@1` / `axis.y@1` (`core/src/manifest/instructions/AxisV1.cpp`):
optional axes that reserve their gutter in `layout.pane@1`'s box and draw a spine, ticks and
labels (`lineAA@1` + `textSDF@1`) there, regenerated by `ManifestSceneBinding::refreshGuides` from
the current view (`dc/manifest/Guide.hpp`). What they do not do:

1. **The gutter is sized at load, not from the labels.** Loading is data-free, so a y axis's
   width is its `size` param (default **64** layout px), never the widest label. A label that does
   not fit is **not drawn** and `guideWarnings()` names it and `size`; it is never drawn over the
   plot or clipped half-way. An x axis's default band is tick + one label line (19 px at
   `fontPx` 11).
2. **No text is rotated.** `textSDF@1` draws axis-aligned glyph quads, so a y title is a
   horizontal run in its **own band of the TOP gutter** (one label line + 3 px), over the axis —
   not a vertical title beside it. Two titled y axes stack two top bands. Its anchor sits
   `titleInset` layout px (default **3**) in from its band's outer edge — the canvas edge for
   the outermost axis of a full-canvas pane; ENC-1811 made that a manifest param, which moves
   only the title and leaves the gutters and the plot box unchanged.
3. **Titles are printable ASCII.** `layoutText` walks bytes, so a UTF-8 title would draw as
   mojibake; `loadManifest` refuses one by name instead.
4. **Labels need a font, and no default one exists.** Until `loadFont`, an axis draws its spine
   and ticks only and `guideWarnings()` says so; the first `render()` after a font arrives draws
   the labels. *(ENC-1796: the manifest now DECLARES the font — `font.resource@1` — and
   `EngineHost` resolves and loads it; axes with no declared font are warned `NoFont` at load
   and in `guideWarnings()`. There is still no built-in default face. See DC-L-1796.)*
5. **Day-and-longer time steps are epoch-modular**, because the ticks come from
   `TimeScale::ticks`: a "week" is aligned to the epoch (a Thursday) and a "month" is 30 days, not
   a calendar month. Sub-day grids (the minute/hour bars this path is for) are exact.
6. **Guides are rebuilt, not appended.** Every ingest, fit change, resize or ratio change deletes
   and re-creates the axis draw items (O(ticks), a handful of objects) — unlike the marks, which
   ENC-1710 made O(Δ).
7. **No gridlines.** They would be a separate guide unit. (The x axis DOES follow ENC-1698's
   pan / zoom / follow window: `GuideContext::toPane` / `visibleDomain` apply the view's x
   transform, asserted by `dc_enc1696_axes` C5.)
8. **A column's `role` is not read (SPEC D14, decided here).** Time vs numeric ticks is decided
   by the bound scale's type (`scale.time@1` -> time); `role` stays a free label in the vocabulary.

> **Amended by ENC-1813 (2026-12-01): the pixel ratio now reaches the DATA marks too.** Until
> ENC-1813 `setPixelRatio` scaled only the gutters, the guide font and the guide line width, so a
> manifest data line drew at its compiled 1 px in DEVICE px — at ratio 2, half the physical width
> of the axis beside it. Now every wired mark's pixel-sized style (`lineWidth`, `dashLength`,
> `gapLength`, `cornerRadius`, `pointSize`) is its compiled layout-px value x the ratio, applied
> in `sync` and restyled in place on a ratio change (no re-encode; the render bytes do not move).
> Ratio 1 is byte-identical to before. *(Of those fields the Dawn backends honour `lineWidth`,
> the dash pattern and `cornerRadius`; `points@1` still ignores `pointSize` — ENC-490.)*
> ~~**Still NOT scaled — two pixel widths that are not draw-item fields** (found by ENC-1813's
> review, out of its scope): (a) a `candle` mark's **wick** is a fixed 2-device-px half-width
> inside `instancedCandle@1` (`DawnInstancedCandleBackend.cpp`, `2.0f / viewW`), so at ratio 2
> it is half its physical width; (b) `instancedPointColor@1`'s per-row **size** column is pixels
> packed into the vertex bytes (`EncodePass.cpp`) and is never multiplied by the ratio.
> Ticket: none yet.~~ — **struck 2026-12-02 (ENC-1815): both now scale.** `DrawItem::pxScale`
> (device px per layout px, default 1) is set by the binding with the other pixel styles; the
> candle wick (`dc::candleWickHalfClip`) and the per-row point size (`dc::pointViewportLayoutPx`,
> both `dc/render/PixelScale.hpp`) multiply by it in the visible AND the pick backend, so the
> pick footprint stays the drawn one. Ratio 1 is bit-identical (measured: same canvas SHA-256
> before and after in Chrome on the hardware adapter). **What is still true:** no manifest mark
> compiles to `instancedPointColor@1` (the mark units are point / line / rect / candle, and
> `mark.point@1` is `points@1`), so a per-row point size gets the ratio only from a draw item
> whose `pxScale` is set — and nothing on the control path sets it (a control-path draw item is
> device px, as its `lineWidth` is, F3). A manifest coloured-point mark would need no further
> plumbing. *(Also unchanged, all device px: `BarSizing`'s gap floor and 24 px body ceiling,
> and the doji body floor `kMinBodyHeightPx` = 2 (`CandleBodyFloor.hpp`) — so at ratio 2 a
> doji's body floor is 1 layout px under a 2-layout-px wick. And `pxScale` is runtime only: it
> is not in `getSceneDocument` / the scene serializers, so an exported ratio-2 scene carries
> its line widths in device px but re-imports with wicks and per-row point sizes at pxScale 1.)*
> Re-check: `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json ctest --test-dir
> build-dawn -R dc_enc1815_px_scale` (wick 2 -> 4 px, dot 6 -> 12 px, pick = drawn at 2).

**Re-check.**
```bash
cmake --build build --target dc_enc1696_axes && ./build/core/dc_enc1696_axes
#  -> PASSED: 64px left gutter => plot xMin -0.84 at 800x600; ticks + glyphs inside it; y title
#     top band 18px; ratio 2 => xMin -0.68, glyphs 2x; 12px gutter => labels dropped + warned;
#     F2 (ENC-1813): data line 1 px at ratio 1, 2 px at ratio 2, live change restyles w/o re-encode
pnpm exec vitest run packages/dc-wasm/src/EngineHost.pixelRatio.test.ts
#  -> 5 passed: the same against the shipped wasm (ENC-1812 gutter/glyphs, ENC-1813 data line)
node packages/dc-wasm/scripts/validate-node.mjs | sed -n '/axis.x@1 \/ axis.y@1 (ENC-1696)/,/\[surface\]/p'
#  -> the same acceptance against the shipped wasm (getRenderBufferBytes)
```

**Working around it.** (1) Give `size` from the widest label you expect, or read
`guideWarnings()`. (2) Put a short unit in the title. (3) Transliterate. (4) Declare
`"font":{"type":"resource","src":…}` in the manifest (ENC-1796), or `loadFont` yourself. (5) Use a sub-day grid, or accept epoch-aligned weeks.

**Ticket.** None for (1)–(6); (7) is an unticketed `guide.grid` unit.

**Verified at** the ENC-1696 branch (merged with `main` at `c127091`), 2026-11-30 — both
re-checks above PASS; default `ctest` 212/212. Restamped by ENC-1796 (touched `AxisV1.cpp`),
2026-12-01 on base `0d9e477`: both re-checks PASS; default `ctest` 217/217. Amended and restamped by ENC-1813
(touched `ManifestSceneBinding.cpp`), 2026-12-01 on base `8d008bd`: every re-check PASSES;
default `ctest` 225/225. Amended and restamped by ENC-1811 (touched `AxisV1.cpp`: axis.y@1
`titleInset`, asserted by `dc_enc1696_axes` D2 and the validate-node.mjs block), 2026-12-02 on
base `a46ebc9`: every re-check PASSES; default `ctest` 231/231.

---

## DC-L-1725 — The browser wasm has a 70 MB size budget, and `pnpm test` fails past it 🟡

**Claim.** The committed browser module `packages/dc-wasm/wasm/dc_engine_host.wasm` must not
exceed **70,000,000 bytes** (70 MB, decimal). The budget was set by Nick on 2026-11-30, when the
module was **5,483,691 B** (after ENC-1711; 7.8% of the budget). It is a deliberate ceiling, not
a target: this is heavy software and its current size is acceptable. Three things to know:

1. **The budget is one constant** — `WASM_SIZE_BUDGET_BYTES` in `scripts/check-wasm-size.sh`.
   Raising it is a deliberate decision on its own ticket (restamp this entry and CLAUDE.md's
   WASM section with it), never the way to turn a red test green.
2. **It measures the committed bytes, not a build.** The wasm is committed and rebuilt by hand
   (CLAUDE.md, *WASM / browser build*), so a source change that would grow it does not trip the
   budget until someone rebuilds and commits the artifact.
3. **It covers the `.wasm` only.** `dc_engine_host.js` (~275 KB at -O0; 119 KB since ENC-1756) and the transfer
   (compressed) size are not budgeted.

> **Restamped by ENC-1756 (2026-12-01):** the module is now linked at `-O3` and is
> **1,754,495 B** (2.5% of the budget; it was 6,932,613 B at -O0 just before). The figures below
> are the ENC-1725 stamp; the re-check now prints the new size. `dc_engine_host.js` is 119,381 B.

**Re-check.**
```bash
bash scripts/check-wasm-size.sh
#  -> ok   wasm size 5483691 B (5.48 MB) of budget 70000000 B (70.00 MB) — 7.8% used, headroom 64516309 B (64.52 MB)
#     (since ENC-1756: ok   wasm size 1754495 B (1.75 MB) … 2.5% used …;
#      since ENC-1783, KEYED schema parsing: 1784986 B (1.78 MB))
bash scripts/check-wasm-size.sh --budget 5483690; echo $?
#  -> FAIL … EXCEEDS budget 5483690 B … by 1 B … / 1   (the negative control; wasm-size.test.ts runs it too)
```

**Working around it.** Over budget: shrink the module (`wasm-census.sh` says what is in it,
DC-L-1112), or raise the constant as a decision on its own ticket.

**Ticket.** None — this records a decision, not a defect.

**Verified at** the ENC-1725 branch (base `cc5c2d6`), 2026-11-30 — both re-checks above as shown.

---

## DC-L-1796 — A manifest declares ONE trusted, single-face font in the host's one atlas, and a second font does not re-rasterise glyphs already packed 🟡

**Claim.** `font.resource@1` (ENC-1796) gives a manifest exactly one font, and that font goes into
the host's **single** `GlyphAtlas` — the same atlas the recipe/control path's `textSDF@1` text
uses. Three consequences:

1. **One font per host, not per manifest or per axis.** A manifest's font replaces whatever font
   the host had loaded, for every text on the host. There is no family/weight/size selection: the
   SDF atlas scales one face (rich typography is ENC-1797).
2. **Replacing the font does not re-rasterise glyphs already in the atlas.**
   `GlyphAtlas::loadFont` swaps the font bytes and keeps the packed glyph cache, so a glyph
   rasterised from the first font keeps being drawn after a second, *different* font is loaded;
   only glyphs not yet packed come from the new face. Loading the same font twice (the common
   case — EngineHost skips a `src` it already loaded) is unaffected.
3. **`src` is opaque to the engine.** The engine records it and never fetches it; what it means is
   the host's choice. `@repo/dc-wasm`'s `EngineHost` fetches it as a URL relative to the page
   unless the host passes `resolveFont`, so a manifest authored centrally (forum) must name a URL
   every browser host can reach, or every host must supply a resolver for its references.

4. **Single faces only, and trusted fonts only.** A collection (`.ttc`) is refused, because
   `ensureGlyphs` opens face 0 at offset 0. CFF2 variable fonts are refused (stb_truetype has
   no CFF2). And **stb_truetype is not a hardened parser**: `loadFont` bounds-checks the table
   directory and the fixed-size tables `stbtt_InitFont` and the metric/cmap lookups read (head,
   hhea, maxp, hmtx, loca, cmap encoding records), but per-glyph data (glyf outlines, CFF
   charstrings, cmap subtable bodies) is still read unchecked, so a deliberately malformed font
   can read out of bounds (in wasm: a trap). Since `src` comes from a manifest, serve fonts you
   control.

What is *not* a limitation any more: before ENC-1796 `loadFont` accepted any bytes and reported
success, so a bad font drew nothing silently. It now refuses bytes it cannot open and keeps the
previous font — and the wasm host keeps its own text path (`setTextGeometry`, `measureText`) on
that font too. Measured over this box's `/usr/share/fonts`: **207 of 208** `.ttf`/`.otf` load (the
one refusal is `Cantarell-VF.otf`, CFF2), 193 of them lay out `10:30`; the other 14 are script or
symbol faces with no Latin digits, which an axis reports as "no glyph", not silently.

**Re-check.**
```bash
grep -n -A8 'bool GlyphAtlas::loadFont' core/src/text/GlyphAtlas.cpp   # assigns fontData_; never clears glyphs_
ctest --test-dir build -R dc_enc1796_manifest_font --output-on-failure  # E: junk, TTC, short head refused; good font kept
```

**Working around it.** Use one font per host. To switch faces, construct a new host (or clear the
atlas with `setAtlasSize`, which drops every packed glyph and forces every text to re-lay out).

**Ticket.** None for (2) yet; per-face atlases belong to the typography project, ENC-1797.

**Verified at** the ENC-1796 branch (base `0d9e477`), 2026-12-01 — both re-checks above as shown.
**Restamped** on the ENC-1810 branch (base `240b372`), 2026-12-01 — both re-checks above as shown:
ENC-1810 rewrote `ensureGlyphs` (the SDF) and left `loadFont` byte-for-byte alone.

---

## DC-L-1810 — SDF text is one-pixel box-filtered coverage of a 48 px field: no hinting, no gamma, no subpixel, and a fixed spread 🟡

**Claim.** ENC-1810 fixed axis text that was effectively aliased at 11-13 px ("Price" drew as
"Pricc"). `textSDF@1` now turns the atlas sample into coverage with a ramp exactly **one screen
pixel** wide, its width from the screen-space derivative of the atlas UV times the field's fixed
slope per texel (`core/include/dc/text/SdfCoverage.hpp`, shared by the WGSL and the test), and the
atlas holds stb_truetype's exact Euclidean SDF with an 8-texel margin around every glyph. What
that still is not:

1. **Grayscale box-filter AA, nothing more.** No hinting (stems are not snapped to pixels, so a
   1 px stem at a half-pixel offset is two grey columns), no subpixel/LCD AA, no stem darkening,
   and coverage is blended in sRGB space, not linear. At 11 px DPR 1 engine text therefore reads
   softer and a touch lighter than the browser's own text in the same font. Matching a
   platform text renderer is the typography project, ENC-1797.
2. **The SDF spread is a constant, not a knob.** `GlyphAtlas::setSdfRange` is gone: the shader
   derives its AA width from the field's slope per texel, so the encoding
   (`dc::kSdfSpreadTexels` = 8, `127/255/8` per texel) is shared with it. Below about 3 layout px
   (minification over ~16 texels/px) the clamped far field is inside the one-pixel ramp and edges
   harden again; nothing renders text that small.
3. **Raw-alpha mode is drawn as if it were an SDF.** `setUseSdf(false)` stores rasterised
   coverage, and the same coverage rule reads it, which sharpens it (the old fixed band did too).
   No browser path uses that mode (`live_server` sets it and wires no atlas into its renderer).
4. **Ink box vs quad.** A glyph quad is the ink box grown by the margin. `TextLayoutResult`
   carries the ink union (`inkMinX..inkMaxY`); `measureText`, the manifest guides' alignment and
   the tooltip box read it, and the C++ `AxisRecipe` now lays its labels out through `layoutText`
   so its quads carry the margin too. Code that measures text from the quad extents instead overstates it by
   8 atlas texels a side (`dc_enc1696_axes` measures ink through the UV rect for this reason).
5. **Atlas capacity.** Each cell now carries 16 texels of margin, so full ASCII of Liberation
   Sans fills 83% of a 512 atlas; the wasm host's atlas is 1024 (4x the room). A full atlas
   still drops a glyph with only a stderr line (pre-existing).

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1810 --output-on-failure   # every glyph of "Price" / "18:58:30" vs stb's area raster at 11/13 px, DPR 1/2, Fira + Liberation; margin drawn; legacy band FAILS
grep -c 'DC_TEXTSDF_COVERAGE_WGSL R"WGSL' core/src/gpu/DawnTextSdfBackend.cpp   # 1: the fragment is built from the shared rule
```

**Working around it.** For text that must match the page's own typography, draw it in the DOM
over the canvas; the engine's text is for labels that move with the geometry.

**Ticket.** ENC-1797 for typography (hinting, gamma, multiple faces). None for the rest.

**Verified at** the ENC-1810 branch (base `240b372`), 2026-12-01 — both re-checks above as shown;
real-Chrome zooms (NVIDIA ampere, DPR 1 and 2, Liberation Sans) in the ENC-1810 ticket.

---

## DC-L-1916 — A region reply is matched to its requests only when the host names them, by the engine's ids 🟡

**Claim.** ENC-1916 closes the race ENC-1884 left (DC-L-1884 (6)): a view reloads mid-reply, the
engine asks the same space again, and the old reply's chunk and answer land after the re-ask.
`ingestRegionRanges`, `addRegionRecords` and `answerRegion` each take one more argument, the
engine request ids they answer (`RegionRequest.id`, as `takeRegionRequests` gave them; a JSON
array in the wasm form, `number | number[]` on `EngineHost`). A request is **open** from when it
is queued until it is answered, or superseded: a load, a clear, a changed discover key, or
`discover.bound@1` clipping it away entirely. With ids, a call whose requests are all closed is
**ignored** — nothing merged, retired or discovered, `ok` with `stale: true`; otherwise a chunk
merges as before, and an answer retires **exactly** its open requests and discovers its ranges
only where those requests still hold space in flight (less lost steps, as DC-L-1884 (6)).
`dc_enc1916_region_req_id` A drives the four steps and passes; its `--unnamed` twin drives them
through the calls without ids and must report exactly the 3 failures the race causes (the late
chunk merged, R2's space discovered with no rows, R2 retired). Disabling the stale guard on the
answer turns 3 checks red; the in-flight intersection alone already keeps a stale answer from
discovering anything. Independent review (ENC-1916) found that a named answer still forgot
ANOTHER open request's unanswered chunks over its range, so dropping those rows later left a
hole; a named answer now forgets only chunks inside its own requests' space
(`dc_enc1916_region_req_id` F; reverting it turns 2 checks red).

What it does **not** do, each measured:

1. **The ids are the engine's, not the wire's.** The wire's `req_id` (treaty `RegionRequest`,
   `RegionHeader`, `RegionEnd`, `RegionError` — no treaty change was needed) is the requester's
   own string; customer-layer's forwarder mints `r<n>`, and its ledger merges engine asks into
   one wire ask (ENC-1908). The host must keep, per wire ask, the engine ids it carries and pass
   them; that is the customer-layer follow-on ticket. Until it does, nothing a browser user sees
   changes.
2. **The forms without ids keep the old rule, race included.** They are unchanged (kept so
   customer-layer's current forwarder keeps working): an answer retires every in-flight piece it
   overlaps and discovers its whole ranges less lost steps. An open request whose ASKED space such
   an answer overlaps closes once no piece of it is left in flight (live data may already have
   covered it all), so a later named call for it is stale.
3. **Live data covering a request's space does not close it.** Its chunks still merge (they can
   carry other keys of the same steps); its answer discovers nothing new and closes it.
4. **`ingestRegion(stream, x0, x1, …)` (the `[x][fields]` layout) takes no ids.** No region
   source answers that layout (DC-L-1718 (1)).
5. **A stale call is still REFUSED, not reported `stale`, when its stream no longer resolves**
   (e.g. after `clearManifest`, which also drops the schemas): the call is checked against the
   loaded view before its ids are. After a reload it is `stale`, as A shows. Either way nothing
   changes.
6. **A request split in two by live data is answered once, whole.** A named answer for either
   piece retires the request; a second named answer for the other piece is then stale, and that
   piece is asked again when the view next reaches it. Answer a request with one call (DC-L-1785
   (3)).
7. **Size: +36,660 B of `.wasm`** (2,076,056 → 2,112,716, -O3, merged over ENC-1815). Three more Embind bindings, all
   overloads by argument count of existing names, so still **49 methods** (52 `.function(` lines);
   no new `libdc.a` member extracted.

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1916_region_req_id --output-on-failure   # both: A–F pass; the _unnamed twin prints "RACE FAILED (3 failures)"
node packages/dc-wasm/scripts/validate-node.mjs | grep -A14 'ENC-1916)' | grep -c FAIL   # -> 0 (the shipped module)
grep -c '      .function("' core/wasm/dc_engine_host.cpp                         # 52
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                             # 2113852 since ENC-1929 (+688 B the parsedRecords field, +448 B ENC-1860's backend change, merged without a rebuild), 2112716 at ENC-1916
```

**Working around it.** (1)/(2): pass the ids. (4): none needed today. (6): one call per request.

**Ticket.** (1), (2): the customer-layer forwarder follow-on (ENC-1884's), which passes `req_id`'s
engine ids through. None for (3)–(7).

**Verified at** the ENC-1916 branch (base `4733412`), 2026-12-02 — every re-check above as shown.

---

## DC-L-1884 — A region reply can be taken in chunks, but only a KEYED one, and the engine never re-asks what was not answered 🟡

**Claim.** ENC-1884 splits a KEYED region reply (chart-fill SPEC D-q: "the region streams in
progressively, so the user sees empty space filling in"; §2.2 I4) into two calls beside
`ingestRegionRanges`. `addRegionRecords(stream, ranges, records)` merges one chunk per key, the
higher watermark winning (ENC-1784), and draws it; it discovers **nothing** and retires **no**
request, so the region's request stays in flight. `answerRegion(stream, ranges)` ends the reply:
it discovers `ranges` (empty where no record came — never-ingested sub-ranges included) and
retires every in-flight request they overlap along the discover key, adding no records.
`ingestRegionRanges(s, r, records)` **is** `addRegionRecords(s, r, records)` then
`answerRegion(s, r)` — the C++ composite is built from the same three steps, and
`dc_enc1884_region_chunks` C compares rows, merged state, discovered and in-flight space, render
bytes and the next requests between the two, for a reply with records, an empty one and three
chunks (with a control that sees the difference when the answer is left out).

What it does **not** do, each measured:

1. **KEYED streams only.** `addRegionRecords` / `answerRegion` refuse an `[x][fields]` stream by
   name, as `ingestRegionRanges` does; that layout's `ingestRegion(stream, x0, x1, …)` is still
   one call per reply (DC-L-1718 (1)). No region source answers that layout today.
2. **The engine never re-asks an unanswered request.** Records added and never answered (the reply
   failed, timed out or was dropped as stale) leave the space undiscovered and the request **in
   flight**: `takeRegionRequests()` does not repeat it. Asking again is the host's ledger's job
   (customer-layer ENC-1788's timeout), exactly as for a reply that never arrived at all. The
   records already added stay, which is correct (D-g, D-h): the re-sent reply's records merge per
   key, so nothing is held twice (`dc_enc1884_region_chunks` B).
3. **A refused chunk retires nothing** — unlike a refused whole `ingestRegionRanges`, which
   retires and re-asks at once (DC-L-1785 (3), review F3). A chunk is part of a reply that has not
   ended; the forwarder decides whether the reply failed.
4. **A chunk is held to the reply's `ranges`, not to its `not_ingested` sub-ranges.** The engine
   is never told those; a record inside one is merged like any other.
5. ~~**`ingestedRecords` is per bound source,** as for `ingestRegionRanges`: with two sources bound
   to one stream a chunk of N records reports 2N. A forwarder summing it against
   `RegionEnd.count` (ENC-1884's follow-on note) must count wire records itself, or divide by the
   sources bound.~~ — **CLOSED by ENC-1929 (2026-12-02).** `ingestedRecords` is still per bound
   source, but every region call (`ingestRegion`, `ingestRegionRanges`, `addRegionRecords`,
   `answerRegion`, with or without ids) now also reports **`parsedRecords`**: the records the
   engine decoded from that call's payload, counted once, before the per-source fan-out. Summed
   over a reply's chunks it is the reply's wire record count, so the forwarder checks
   `RegionEnd.count` against it and the record layout stays in the engine. It counts what was
   **merged**: 0 for `answerRegion`, a stale (ENC-1916) call — never decoded, so a forwarder
   still counting a superseded reply sees 0, not its records — and a call refused before merging.
   A call that merged and then failed its discover step (a `discover.bound@1` eviction failing)
   returns `ok: false` **with** its count, as `ingestedRecords` always has: sum it whatever `ok`
   says (independent review, ENC-1929).
   `dc_enc1884_region_chunks` F binds two sources to one stream (chunk of 50 → parsed 50,
   ingested 100; summed = the wire count) with a one-source control; validate-node's ENC-1929
   block shows the same on the shipped module.
6. **Space whose chunks were dropped before the answer stays undiscovered until it is asked
   again** (review findings, ENC-1884). Between a chunk and its answer the chunk's rows can go:
   `evictOutside` / `discover.bound@1`, or a reload, `clearManifest` or a discover-key change.
   Unhandled, the answer marked that space discovered-and-empty with its records gone, never asked
   again (reproduced: `discovered=[19,69)` with only 44..68 held). Now the binding keeps per source
   the steps of chunks added and not yet answered; when their rows go, those steps are **lost**.
   No answer discovers a lost step; the answer still retires its request, and the **next request
   the engine issues over a lost step clears it**, so that request's answer discovers it. A stale
   answer therefore cannot fill the hole and a fresh one always can — a first attempt that instead
   swallowed "the next answer after a reload" left a `discover.start@1` view's starting range
   undiscovered for good (second review pass; now `dc_enc1884_region_chunks` E "start").
   Disabling the bookkeeping turns 3 checks of E red; disabling the re-ask clear turns 2 red.
   Coarse two ways, both costing at most an extra ask, never a hole: the steps remembered are the
   chunk's whole region along the discover key, not the steps its records hold; and with no reply
   id, an answer that nobody asked for over lost steps (a re-send) discovers none of them. Lost
   steps of a previous manifest whose step units differ are meaningless but harmless (the host
   drops such a stale reply by manifest hash, SPEC D-s (iii)), and are cleared as space is asked.
   Two overlapping replies in flight for one source (which `askFor` does not issue) share `held`:
   the first answer forgets the other's chunk steps.
   ~~**One hole remains, and closing it needs the answer to name its request.** If the lost space
   is asked again (R2) and only THEN does the stale reply's answer land, that answer retires R2
   and discovers the space (review pass 3, probe H: `discovered=[19,120)` with 25 steps holding
   no rows). R2's own reply still fills it when it lands, because records merge whether or not
   the request is in flight. The hole is permanent only if R2's reply then fails. A request id or
   load generation echoed by `answerRegion` would close it; that is a wire/API decision (treaty
   `RegionEnd`, customer-layer's forwarder), not made here.~~ — **CLOSED by ENC-1916
   (2026-12-02) for a host that names its requests.** No treaty change was needed: `req_id` was
   already on `RegionRequest`, `RegionHeader`, `RegionEnd` and `RegionError`. The three calls
   now take the engine request ids (`RegionRequest.id`) they answer; one whose requests are all
   closed is ignored (`stale`), and a named answer retires only its own requests and discovers
   only the space they still hold in flight. The exact four-step race is
   `dc_enc1916_region_req_id` A; its `--unnamed` twin (`dc_enc1916_region_req_id_unnamed`) drives
   the same steps through the calls without ids and is pinned to the 3 failures the hole causes.
   **The forms without ids keep the hole**, unchanged, until customer-layer's forwarder passes
   `req_id` through (its follow-on ticket) — DC-L-1916.
7. **Size: +16,824 B of `.wasm`** (2,058,798 → 2,075,622, -O3, merged over ENC-1811). 49 Embind methods; still 87 of
   199 `libdc.a` members extracted (no new TU).

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1884_region_chunks --output-on-failure   # A–F: drawn before the answer, failed reply, equivalence, refusals, dropped before the answer, parsed count (ENC-1929)
node packages/dc-wasm/scripts/validate-node.mjs | grep -A16 'ENC-1884)' | grep -c FAIL   # -> 0 (the shipped module)
node packages/dc-wasm/scripts/validate-node.mjs | grep -A11 'ENC-1929)' | grep -c PASS   # -> 10 (two sources: parsed = wire, ingested = 2x)
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh addRegionRecords answerRegion   # PRESENT x2
grep -c '      .function("' core/wasm/dc_engine_host.cpp                     # 52 since ENC-1916 (49 names; 3 are overloads), 49 at ENC-1884
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                         # 2113852 at ENC-1929 (incl. ENC-1860), 2112716 at ENC-1916, 2075622 at ENC-1884
```

**Working around it.** (1) none needed today; (2) keep the request in the host's ledger until
`answerRegion` and re-send on timeout; (5) closed — sum `parsedRecords` (ENC-1929).

**Ticket.** None for (1)–(4), (6), (7); (5) closed by ENC-1929, consumed by ENC-1917 (the
customer-layer forwarder's count check).

**Verified at** the ENC-1884 branch (base `a46ebc9`), 2026-12-02 — every re-check above as shown.
Restamped on the ENC-1929 branch (base `ce90732`), 2026-12-02: the region-chunk ctest (A–F, plus
the `[x][fields]` two-source check in D), both validate-node lines and the size line, as shown.
Restamped on the ENC-1916 branch (base `4733412`), 2026-12-02: `dc_enc1884_region_chunks` passes
unchanged and the shipped module's ENC-1884 block reports 0 FAIL; (6)'s last hole is closed for
named calls (above).

---

## DC-L-1895 — A view-declared compact base is one fixed origin per key per stream, on the schema's grid 🟡

**Claim.** ENC-1895 (Nick, 2026-12-02 15:16Z call; amends chart-fill SPEC D-m) lets the **view
manifest** declare the compact base of a key whose stream schema offers **no** compact form but
declares a **grid** — krn's event-time key, FULL int64 ns with the bucket period as its grid:
`source.stream@1`'s `keyForm: {"time": {"form": "compact", "base": "<int64 ns>"}}`. The step is the
schema's grid. The binding applies the declaration to the schema **in effect**
(`ManifestSceneBinding::streamSchema*`; the registered one is kept and re-derived on every manifest
load), so the key offers that compact form, carried FULL, and everything that reads a compact form
from the schema reads it with no further change: the held column is the exact step count
`n = (v - base) / grid` (ENC-1783's FULL→step path), `discover.onEnter@1` and `discover.start@1`
measure space in those steps (DC-L-1785, DC-L-1786), `play.frames@1` plays one grid step per frame
(DC-L-1795), and `scale.time@1`'s clock is `base + n * grid` (DC-L-1805). Records still arrive FULL
and region requests stay in the key's own units (`lo = base + x0 * grid`, ns), so embassy,
customer-layer and krn_fill change nothing. Measured: 120 one-minute bars in 2026 hold steps
870..989 exactly, on 120 distinct positions; in real Chrome on a hardware adapter
(nvidia/ampere, `apps/showcase/manifest-history.html`) panning back one window asked for
12:29–14:28 in ns and drew the 120-bar reply, and the unanswered control drew nothing. What it does
not do:

1. **One fixed origin, chosen by the view.** Only `|n| <= 2^24` steps either side of the base are
   holdable or requestable (DC-L-1785 (2)): 31.9 years at a 1-minute grid, 194 days at 1 s, 4.7 h at
   1 ms. A base too far from the data refuses every record by name ("step count … is not exact in an
   f32 column") — a base at the epoch does exactly that to 2026 minute bars. Pick a base near the
   data the view shows; changing it is a manifest reload, which starts the view over.
2. **The base must sit on the records' lattice.** A record whose value is not `base + n * grid`
   is refused (the whole call, nothing taken), as for any compact form: the grid is a bucket width
   with no declared origin (DC-L-1838 (2)), so nothing checks the base's phase at load. A base on a
   whole minute matches krn's minute buckets. The FULL→step conversion is exact in 128 bits, so
   a value that only *wraps* onto the lattice from a base near the int64 edge is refused too
   (independent review of ENC-1895: it was accepted at step 16 beside step 2, out of order; the
   COMPACT-on-wire decode still wraps, DC-L-1783).
3. **The step is the grid, always.** There is no coarser declared step, and a key with no grid
   cannot be declared (refused by name: "declares no grid for it, so it has no step").
4. **A schema's own compact form is never overridden.** If the schema offers one, a declared base
   is refused by name; prefer the schema's with `keyForm: {"<key>": "compact"}` (D-m unchanged).
   If a schema starts offering one later, the manifest that declared a base stops binding and must
   drop the declaration.
5. **One compact form per key per stream.** Two sources on one stream declaring different bases for
   one key are refused; the same base binds. A source on that stream that does not declare one sees
   the declared form too (it is the stream's, in this view). CATEGORICAL keys are refused.
6. **Only the object form `{"form":"compact","base":…}`.** `form` must be `compact`; an INT64 base
   is an integer literal or a decimal string (exact past 2^53), a FLOAT64 key's a number.
7. **The SPEC text is not amended here.** D-m in the workspace's
   `specs/2026-12-01-chart-fill/SPEC.md` still says the manifest only prefers what the schema
   declares; Nick's ruling amending it is recorded on ENC-1895 and ENC-1792.
8. **Size: +21,462 B of `.wasm`** (2,036,430 → 2,057,892). No new Embind method (47), no new
   translation unit; the `.js` glue byte-identical. The catalogue's `keyForm` param changed, so its
   fingerprint moved (`fnv1a64:1b63ed0b93413650`).

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1895_declared_base --output-on-failure   # A–H pass, "PASS (0 failed)"
node packages/dc-wasm/scripts/validate-node.mjs | grep -c 'PASS: ENC-1895'   # -> 6
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                       # 2057892 at ENC-1895
```
Falsification, run once by hand: `dc_enc1895_declared_base` against the `61f46da` sources fails 39
checks, the first "param 'keyForm.time' must be string"; `validate-node.mjs` against the module
committed at `61f46da` fails 5 ENC-1895 checks. Chrome: `manifest-history.html?answer=0` (requests
counted, never answered) draws no history after the same pan.

**Working around it.** (1) declare a base near the data. (2) put the base on a grid line of the
producer's buckets.

**Ticket.** None. (7) is a workspace SPEC edit.

**Verified at** `61f46da`+ENC-1895, 2026-12-02 — every re-check above as shown.

---

## DC-L-1891 — The merged keyed state is readable only as a diagnostic, and only what a source binds 🟡

**Claim.** ENC-1891 adds a **diagnostic / test-only**, read-only export of the per-key merge
(ENC-1784, chart-fill SPEC D-g): `ManifestSceneBinding::diagnosticKeyedState(stream)`, on the
browser `EngineHost.diagnosticKeyedState(stream)` (Embind `diagnosticKeyedState`, JSON;
`parseDiagnosticKeyedState` turns INT64 values into `bigint`). Per KEYED source of the stream, one
row per held key tuple in tuple order: every declared key's exact value (INT64 past 2^53 exact,
FLOAT64 exact, a compact key decoded to `base + n * step`), the winning watermark, and the field
values. It exists for ENC-1791's conformance sweep (SPEC D-n). It is `const`, renders nothing and
changes nothing. What it does not do:

1. **Not a data API.** Nothing in a view may read it; it is named and documented as diagnostic.
2. **Fields are the source's bound field columns only**, as f32. A stream field the manifest's
   source does not bind is not held by the merge, so it is not reported. Two sources of one stream
   are reported separately (each holds its own merge).
3. **Committed state only.** A refused or rolled-back call never shows. `EngineHost` returns
   `null` while a render is in flight or manifest calls are queued (they have not happened yet):
   read again after they drain.
4. **A played source (`play.frames@1`) reports every frame's rows**, not the frame drawn.
5. **Size: +17,814 B of `.wasm`** (2,018,616 → 2,036,430). One Embind method (46 → 47), no new
   translation unit.

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1891_keyed_state_export --output-on-failure   # passes, "ALL PASS"
pnpm exec vitest run packages/dc-wasm/src/EngineHost.manifest.test.ts -t ENC-1891   # 2 passed
```

**Working around it.** (2) bind every field you need to check in the source.

**Ticket.** None.

**Verified at** `a43e7a4`+ENC-1891, 2026-12-02 — both re-checks above as shown.

---

## DC-L-1890 — Only a LIVE keyed batch reports its per-key extent, and it reports every record it decoded 🟡

**Claim.** ENC-1890 makes `ingestFrame` report, per KEYED stream, each declared key's `[min, max]`
over the records the call took in (`FrameResult::extents`; on the browser `ManifestOutcome.extents`,
protojson `KeyRange`s, INT64 as exact decimal strings). The bounds are the engine's own decode, so
a COMPACT key reports `base + n * step` exactly as a FULL one reports itself (chart-fill SPEC D-m),
and an event-time key past 2^53 stays exact (ENC-1838). It is what customer-layer ENC-1889 clears
remembered-empty space from (SPEC D-g, history = live). What it does not do:

1. **Live frames only.** `ingestRegion` / `ingestRegionRanges` report no extent: the caller already
   holds the ranges it asked for, and a region reply is not live data landing.
2. **Every decoded record counts, merge winner or not.** A record that LOSES the per-key merge
   (lower or equal watermark, ENC-1784) still widens the extent, because its key has data. So the
   extent can be wider than what the call changed — over-reporting, never under-reporting.
3. **Nothing for the `[x][fields]` layout** (no declared keys), nor for a frame dropped as
   unregistered or unbound, nor for a refused call or one whose keyed merge failed (nothing was
   taken in).
4. **A CATEGORICAL key is reported too**, over its label indices, because it is a declared key and
   the fold knows nothing of kinds. treaty's `KeyRange` calls a range over a categorical key
   malformed in a *request*, so a consumer must not send one of these back as a request range.
5. **One extent per stream per call**, folding all its frames; nothing accumulates across calls.
   **`ok: false` can carry extents**: when the records went in and the discover step after them
   failed (an eviction), the call reports the failure and the records it took. A consumer that
   skips failed outcomes under-reports (independent review).
6. **Size: +9,914 B of `.wasm`** (2,008,702 → 2,018,616). No new Embind method (46) and no new
   translation unit: one field on the `ingestFrame` result.

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1890_batch_extents --output-on-failure   # passes, "ALL PASS (0 failures)"
pnpm exec vitest run packages/dc-wasm/src/EngineHost.manifest.test.ts -t ENC-1890   # 2 passed
```

**Working around it.** (2) none needed by ENC-1889 (over-forgetting only costs a re-ask). (4) skip
keys a consumer cannot range over.

**Ticket.** None.

**Verified at** `81f9059`+ENC-1890, 2026-12-02 — both re-checks above as shown.

---

## DC-L-1838 — A full-form event-time key is held as grid steps from the first value its stream delivers 🟡

**Claim.** ENC-1838 makes the FULL form of a keyed stream's **event-time key** (INT64 ns, the
chart-fill SPEC D-m default and what krn sends) exact in its f32 source column. The column holds
`(value - base) / unit`: `unit` is the key's declared grid (1 ns with none), `base` the first value
the stream delivered for that key, kept for every source of the stream. The clock carries the base
(`dc::streamColumnClock`'s `fullBaseNs`: `baseMs = base / 1e6`, `periodMs = unit / 1e6`), so the
time axis and `viewportState().time` read wall-clock time exactly. It holds for FULL on the wire and
for a COMPACT wire preferred `full`, through the per-key merge, region replies (a reply before the
base lands at negative steps) and `play.frames@1`. Measured on the ENC-1836 shape (FULL, grid 60 s,
no compact form): 120 one-minute bars at 2026 epoch ns land on **120** distinct, evenly spaced
candle positions; before, the column was the ns narrowed to f32 (a 2^37 ns = 137 s grid) and they
landed on **53**. What it does not do:

1. **Only the key with a clock.** Which keys are held from a base is `dc::keyHeldFromBase`: the
   event-time key, INT64. Any other INT64 key's full value is still narrowed to f32, and so is a
   FLOAT64 key's (DC-L-1784 (1)): a `scale.linear@1` over such a key labels its column values, so
   holding them from a hidden base would mislabel it. **The event-time key under
   `scale.linear@1` is held from the base too** (the column is per source, not per scale), so a
   linear axis over it labels steps from that base, not nanoseconds (independent review,
   reproduced: 5 one-minute bars read 0..4). Map the event-time key with `scale.time@1`.
2. **Exact within 2^24 units of the base.** Whole steps are exact up to 16,777,216 grid steps either
   side of the base: 31.9 years at a 1-minute grid, 194 days at 1 s, 16.8 ms with no grid (1 ns
   units). Past that the step is rounded to f32, never refused. A value off the declared grid holds
   a fractional step. **The base is the first value itself, never floored to the grid**: a treaty
   grid is a bucket width with no declared origin, so flooring would invent one (tried under review,
   and it put ENC-1805's 00:03-phased 10-minute bars at 0.3 steps). So if the FIRST record is off
   the others' lattice, every later bar holds the same fractional offset (+30 s first, then
   on-grid minutes: 0, 0.5, 1.5, 2.5) — exact, and drawn where it is. **With no grid** the unit is
   1 ns and only 16.8 ms either side of the base is whole-ns exact; a first value years from the
   rest (an old region reply arriving first) leaves later bars on a coarser f32 grid (~34 s at 10
   years). Still far finer than before; declare a grid, as krn does.
3. **The base is data, so the column's units are steps from it.** `viewportState()`'s
   `x0`/`x1`/`extent`, a literal scale `domain` and `setViewportInput`'s anchor are in grid steps
   from the first value seen, not nanoseconds: a literal `domain` on a time scale over a full-form
   key means steps from whatever arrives first. Use `domainFrom`, and read `viewportState().time`
   for clock time. Before any data the clock's base is 0.
4. **The base lives until the view starts over**: a manifest load or clear, or a schema registered
   for the stream while no source holds rows of it. Evicting every row keeps it.
5. **Size: +5,719 B of `.wasm`** (1,987,590 → 1,993,309). No new Embind method (44), no new
   translation unit, the `.js` glue byte-identical. The catalogue's `keyForm` and ContextKit's
   time-scale text and `scale.time@1`'s doc changed with it, so its fingerprint moved
   (`fnv1a64:cb4cb04211c3b2e3`).

**Re-check.**
```bash
ctest --test-dir build -R 'dc_enc1838_keyed_exact|dc_enc1805_keyed_time|dc_enc1784_keyed_merge' --output-on-failure   # all pass
./build/core/dc_enc1838_keyed_exact | grep 'A: 120 distinct key positions'   # PASS
node packages/dc-wasm/scripts/validate-node.mjs | grep -c 'PASS: ENC-1838'   # -> 4
```
Falsification, run once by hand: `dc_enc1838_keyed_exact` (its G block, which names the new API,
removed) against the `e6e4d57` sources fails 36 checks, A reading "53 distinct key positions of
120 rows"; `validate-node.mjs` against the module committed at `e6e4d57` fails 4, "53 of 120".

**Working around it.** (1) declare a compact form for the key and prefer it — since ENC-1895 the
view can declare one, with a fixed base, where the schema offers none (DC-L-1895); that also pins
(3)'s units to steps from that base. (3) use `domainFrom`.

**Ticket.** None.

**Verified at** `e6e4d57`+ENC-1838, 2026-12-01 — every re-check above as shown.

---

## DC-L-1805 — A keyed time axis reads its clock from the event-time key's declaration, which assumes that key is nanoseconds 🟡

**Claim.** ENC-1805 lets `scale.time@1` map a KEYED source's **event-time key** column (chart-fill
SPEC D-m, D-h). A keyed schema has no `timeBasis` (treaty forbids one), so the clock comes from the
key's own declaration, generically, through one pure function, `dc::streamColumnClock`
(`StreamSchema.hpp`): `t_ms = baseMs + v * periodMs`, where for the column the source holds

- **compact form in effect** (the source's `keyForm` preference, else the form the records carry):
  `v` is the exact step count n, `baseMs = base / 1e6`, `periodMs = step / 1e6`;
- **full form in effect:** `v` is the nanoseconds themselves, `baseMs = 0`, `periodMs = 1e-6`
  (*since ENC-1838: whole grid steps from the first value seen, `baseMs = base / 1e6`,
  `periodMs = grid / 1e6` — DC-L-1838*);
- **the `[x][fields]` x lane:** the `timeBasis`, as ENC-1748 did — that path's numbers and refusal
  message are unchanged (`dc_enc1748_stream_time` passes unmodified apart from its lookup now
  taking the scale id).

Axis ticks, their placement and `viewportState().time` all go through that one map, so a new key
shape needs no code here. Everything DC-L-1748 says about units holds for keys too: the scale's
domain, a literal `domain`, the window and region requests stay in the **column's** units (steps,
or ns). What it does not do:

1. **The unit is an assumption pinned by treaty, not a declared field.** `StreamKey` has no unit.
   treaty `dynacharting.proto` (ENC-1758) says the `event_time` key is ORDERED INT64 *"nanoseconds
   of event time per SPEC D-m, where that unit is marked as proposed for Nick's confirmation"*, and
   this reads it that way. If the unit changes, `streamColumnClock` changes in one place.
2. **Only the event-time key has a clock.** `scale.time@1` over any other key (a `seq`, a plain
   ordered int64) is refused by name (`BadParam`, path `scales['<id>']`, "…is not the schema's
   event-time key, so it declares no clock"), whichever of schema and manifest arrives second;
   `scale.linear@1` over it is fine. A schema that later redeclares the key as non-event-time is
   refused the same way.
3. ~~**The full form draws at f32 precision.** The column is f32 (DC-L-1784 (1)): at today's epoch
   an ns value is held to 2^37 ns, so a bar is drawn up to **68.7 s** from its time and
   `viewportState().time.t0` measured 41.6 s early for a bar at 00:03. The **ticks are exact**
   clock times (chosen in ms, placed in double). Prefer `keyForm: compact` for a time key.~~
   **RETIRED by ENC-1838** (2026-12-01): the full form is held as exact grid steps from the first
   value seen, and the clock carries that base, so `time.t0` is the first bar's exact time
   (DC-L-1838). The full-form clock is `baseMs = base / 1e6`, `periodMs = grid / 1e6`, no longer
   `0` and `1e-6`.
4. **One scale maps one column's clock.** Two columns on one time scale must agree on stream and
   key at load, and on the form **in effect** once the schema is known: no preference and
   `compact` on a compact-on-wire stream are one form and load; `compact` and `full` are refused
   by name ("…hold key 'time' in different forms"), whichever of schema and manifest arrives
   second. The x lane and a key on one scale are refused at load. (The first cut compared the raw
   preferences and refused the one-form case; the independent review found it.)
5. **A schema that changes a key's wire form changes a literal domain's meaning.** With no
   `keyForm` preference, a column holds the form the records carry. Replacing the schema with
   one carrying the other form **while no rows are held** is accepted (the DC-L-1784 (6)
   redeclare guard fires only over held rows), and a literal `domain: [0, 60]` then means 60 ns
   instead of 60 steps; the axis relabels with no warning. State `keyForm` to pin it.
6. **Size: +10,912 B of `.wasm`** (1,899,333 → 1,910,245). No new Embind method (42), no new
   translation unit (85 of 197), the `.js` glue byte-identical.

**Re-check.**
```bash
ctest --test-dir build -R 'dc_enc1805_keyed_time|dc_enc1748_stream_time' --output-on-failure   # both pass
./build/core/dc_enc1805_keyed_time | grep "step count 72"   # the 01:15 tick pinned at n = 72, compact
node packages/dc-wasm/scripts/validate-node.mjs | sed -n '/(ENC-1805)/,/(ENC-1796)/p' | grep -c FAIL   # -> 0
git -C ../../../treaty show origin/main:proto/dataplane/v1/dynacharting.proto | grep -n 'event_time = 5' -B3   # the unit, still "proposed" (from a worktree; ../treaty from the shared checkout)
```
Falsification, run once by hand: the same validate-node block against the module committed at
`510f38f` fails 10 checks — the manifest is refused (`DTypeMismatch … rejects field 'time'`).

**Working around it.** (3) declare a compact form for the time key and prefer it — since ENC-1895
the view can declare one where the schema offers none (DC-L-1895). (2) use `scale.linear@1` for a
key with no clock.

**Ticket.** None. (1) follows Nick's confirmation of D-m's proposed unit.

**Verified at** the ENC-1805 branch (base `510f38f`), 2026-12-01 — every re-check above as shown.

---

## DC-L-1795 — A played view draws one frame of ONE source, has no clock of its own, and cannot evict 🟡

**Claim.** ENC-1795 (chart-fill SPEC `specs/2026-12-01-chart-fill/SPEC.md` D-z) adds the `play`
section and `play.frames@1 {source, key}`. The named KEYED source is drawn one frame at a time: the
rows of its per-key merged state (DC-L-1784, the higher watermark wins) whose `key` value is
`base + n * step` for the frame `n` shown. The binding holds the merged state of every frame; the
source's columns (what the marks encode, `rowCount`, `columnSource`) hold the shown frame only.
Live records and region replies merge exactly as before (one region form, no fill-path change); a
record for the shown frame redraws it, one for another frame is drawn when that frame is shown.
What it does **not** do, each measured by `dc_enc1795_play_frames` (A–D) and validate-node:

1. **The engine has no clock (D-f).** It never advances a frame on time. Until the host moves it
   — and after `{"op":"live"}` — the view follows the newest frame held, so a live stream "plays"
   as its data arrives. Playing a held range is the host calling `{"op":"step","by":1}` at its own
   pace (the proof page does it once per animation frame); scrubbing is `{"op":"seek","frame":n}`.
2. **Frames are the key's compact steps, not the frames that hold data.** A step with no rows is
   an empty frame, drawn as nothing ("if there's no data, there's no data"); `step` does not skip
   it. `playState` reports `held: [lo, hi]`, the lowest and highest frame holding rows, for a
   scrubber's range. A frame is an int32 step count with |n| <= 2^24, like a discover key's.
3. **The played key must be ORDERED with a declared compact form** (the step is the frame
   period). A key with no compact form, a categorical key, or a key the schema lacks is refused by
   name whichever of schema and manifest arrives second; a record off the declared grid is refused
   like any keyed record. It need not be `eventTime`, and it need not be one of the source's
   `keys` columns. *ENC-1895: a gridded key with no compact form can be given one by the view
   (`keyForm` `{"form": "compact", "base": …}`, step = the grid) — DC-L-1895.*
4. **A frame change is a full rebuild of that frame**, never an O(Δ) append: every redraw refolds
   from row 0 over the frame's rows (`sameAsFullBuild` at every frame in A). Cost is O(rows held)
   to select plus O(frame rows) to encode, per step.
5. **One played source per view; no eviction.** The section is Single. `discover.bound@1` on the
   played source is refused at load, and `evictOutside` on it is refused: eviction is defined over
   the drawn rows, and a played source's held state is every frame's. Its memory grows with every
   frame merged until the manifest is reloaded or cleared.
6. **Auto-domains and fits see the shown frame only.** A `domainFrom` scale or a data-driven fit
   re-fits per frame, so an animation over one would rescale as it plays; declare literal domains
   or `fit.fixed@1` for a stable view.
7. **Discovery is unchanged.** A played source is discovered along the key its marks place x by
   (DC-L-1785), not along the played key; playing into undiscovered frames asks for nothing. Asking
   for frames as the playhead reaches them would be a new `discover.*` unit.
8. **Size: +38,674 B of `.wasm`** (1,947,717 → 1,986,391, -O3): `PlayFrames.cpp`, now 87 of 199
   `libdc.a` members extracted; 44 Embind methods (`setPlayInput`, `playState`).
9. **Found and fixed on the way: the x axis was drawn one window-offset off the data after any
   X re-anchor** (`core/src/manifest/Guide.cpp` `viewOf`). A guide maps a value through the X
   scale's own domain and then applied `ViewState::transform`, which starts from the encode
   *reference*; the two agree only while the reference is the domain. A refold on a fresh load with
   the follow window in force re-anchors it to the window — every frame a played view draws — so in
   Chrome the played axis sat one price step left of its line. `viewOf` now maps domain → window
   directly (the same transform whenever the reference is the domain). Test D compares a played
   frame with a no-play control holding only that frame: every shown x and the axis geometry
   equal; red without the fix. In Chrome the two canvases differ by at most 8/255 on a 51x22 px AA
   sliver. A pan past `kFitMaxRatio` re-anchors the same way and is fixed by the same change, and
   so is a follow view whose X scale is a `domainFrom` auto-domain: its domain grows past the
   reference with no re-anchor at all, and its axis was off by up to 0.12 clip (review, mapping
   ticks back through the window: old 0, 19.51, 39.02… vs new 0, 20, 40…). So existing axes of
   that kind move, to the right place; literal-domain and no-follow axes keep their geometry, up
   to 1–3 f32 ulp (the transform is now computed in double, not read back from f32).
10. **The proof page draws a line, not points**: `points@1`'s Dawn backend never re-uploads a
   changed vertex buffer, so a played `mark.point` shows its first frame forever — ENC-1830
   (not this ticket's; DC-L-1830 below). *(Fixed by ENC-1830: a played `mark.point` redraws;
   the page draws dots with `?mark=point`.)*

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1795_play_frames --output-on-failure   # A–D
node packages/dc-wasm/scripts/validate-node.mjs | grep -A25 'ENC-1795)' | grep -c FAIL   # -> 0
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh registerPlayFramesV1   # PRESENT
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                   # 1986391 at ENC-1795
```
Falsification, run once by hand: widening the frame filter in `frameReplacement` to `f` or `f + 1`
turns 40 checks red, the acceptance among them.

**Working around it.** (1) step from the host's own loop; (5) reload the manifest to drop held
frames; (6) literal domains or `fit.fixed@1`.

**Ticket.** None for (1)–(9); ENC-1830 for (10).

**Verified at** the ENC-1795 branch (base `057b26c`), 2026-12-01 — every re-check above as shown.

---

## DC-L-1846 — Dawn picking: points/lines are picked as triangles *(item 1 — a rewritten mark was hit-tested at its first rows — RETIRED by ENC-1846; item 2 — a manifest mark's id did not survive the pick — RETIRED by ENC-1858; item 3 — points/lines picked as triangles — RETIRED by ENC-1859; item 4 — triAA/texturedQuad drew their first bytes — RETIRED by ENC-1860; item 5 — every browser pick trapped — RETIRED by ENC-1873)* 🟠

> **ENC-1860 (2026-12-02): item (4) is RETIRED.** `DawnTriAABackend` and
> `DawnTexturedQuadBackend` now stamp their per-geometry GPU buffers with the `CpuBufferStore`
> versions of the vertex and index buffers they were built from and rebuild on a bump —
> `DawnLine2dBackend`'s ENC-569 rule, as `DawnInstancedRectBackend` applies it for the instanced
> case. Only *when* they upload changed: the draw counts are still the geometry's declared ones,
> not clamped to the bytes held (the pick pass draws `min(declared, held)`, ENC-1846; the two
> differ only for a geometry declaring more than its buffer holds, as before this ticket). Still
> not seen by this rule, here as in every sibling backend: a count-only command
> (`setGeometryVertexCount`) and a rebind to another buffer id whose version happens to equal the
> old one's. Proved by
> `dc_enc1860_triaa_texquad_redraw` on one warm renderer, through the command path (no manifest
> unit reaches either pipeline): (A) a `triAA@1` `pos2_alpha` buffer, (B) a `texturedQuad@1`
> `pos2_uv4` record, (C) a `texturedQuad@1` D26 gather and (D) an indexed `triAA@1`, each of
> whose **index** buffer alone is rewritten — each in place, same size, moving the drawing from
> the left half to the right. Each requires the warm redraw to equal a cold renderer's draw and
> not be frame 1, with a control that the cold draw differs from frame 1. Red against
> `a46ebc9`'s backends (12 failures: the three acceptance checks on all four parts — the warm
> redraw was frame 1 pixel for pixel), green with
> the fix, on Vulkan / NVIDIA GeForce RTX 3070 Ti. With it every Dawn backend checks the version:
> `grep -L getCpuDataVersion core/src/gpu/Dawn*Backend.cpp` prints nothing.

> **ENC-1859 (2026-12-02): item (3) is RETIRED**, and the footprint it left open is decided —
> see **DC-L-1859** below. The flat pick pass now draws `line2d@1` as a LineList and `points@1`
> as a PointList (the visible backends' topologies), and a pointer's pick covers the CSS pixel
> it names. Measuring it found item (3) was worse than recorded for a manifest line: a
> polyline's LineList (`p0 p1 p1 p2 …`) makes every vertex triple degenerate, so a `line2d@1`
> `mark.line` was **not pickable at all**, not even on its own pixels (0 of 60 in
> `dc_enc1859_pick_footprint`; 0 of 15 clicks in Chrome), while a dot chart was picked on the
> triangles between its dots and **missed on the dots themselves** (3 dots, 0 hit, 336 undrawn
> pixels hit).

> **ENC-1881 (2026-12-02): the row now crosses the wasm boundary.** `pick` keeps returning the id;
> the rest of the `DawnPickResult` is kept from the last pick and read with `pickInstanceIndex()` /
> `pickRowId()`, which do not suspend, and `EngineHost.pickAsync` reads them while it still holds
> the single-flight gate, so `PickResult` is `{ drawItemId, instanceIndex, rowId }` with the C++
> semantics (−1 → `null`). For a manifest mark `instanceIndex` is the row in the source's shown,
> sorted rows; `rowId` is `null` (item 2's note: no `PickInstanceTable` rows are registered). The
> row resolves only where the C++ pick has a per-instance pass — `mark.rect` (`instancedRect@1`)
> and the colour rect/point pipelines; a `mark.line` (`lineAA@1`), `mark.candle` or `mark.point`
> (`points@1`) reports the mark with `instanceIndex` `null`, exactly as natively. `EventSurface`'s
> hover/selection signals still carry the DrawItem id only. Proved in Chrome 158 on nvidia / ampere
> (`isFallbackAdapter` false, the harness's flags) on `manifest-play.html?play=0&region=0&mark=rect`
> — 20 bars located from a canvas-only capture by colour, not by the pick — at DPR 1 and 2: real
> CDP clicks on bars 0, 1, 7, 13, 18, 19 (and 13 near its top) report `1879048209` with
> `instanceIndex` equal to the bar, the gap between bars 7 and 8 reports `null`; the same run
> with `origin/main`'s `EngineHost.ts` and wasm reports the id only (7 failures).
> `EngineHost.pick.test.ts`'s ENC-1881 block is 4 of its first 5 red against `origin/main`'s `EngineHost.ts`; a read of the row after the gate opens turns its gate-order case red.

> **ENC-1873 (2026-12-02):** item (5) is **RETIRED**, and it was three bugs on one path, all in
> TypeScript — the wasm is unchanged. (a) **The trap.** `core.pick()` suspends under ASYNCIFY exactly
> as `core.render()` does, but only `renderOnce` took `EngineHost`'s single-flight gate
> (`rendering`). Mid-pick, the page's tick called `core.playState()`: Embind answers every call made
> while an operation is suspended with `Asyncify.whenDone()`, so `playState()` returned a Promise
> (`manifestPlay.ts` threw *"[object Promise]" is not valid JSON*) and stole the pick's promise
> handlers, and the pick's rewind (`Asyncify.doRewind` → `dynCall`) trapped with `memory access out
> of bounds`. Found with a `-O1 -g -sASSERTIONS=2` build, which aborts at the first re-entry with
> *cannot have multiple async operations in flight at once* naming `playState`; ENC-1858's
> experiment held off renders but not the sync calls, which is why it still trapped. `pickAsync`
> now waits for the gate, holds it while the pick is suspended and releases it the way a render
> does (`releaseAsync`); `pick()` goes through `pickAsync`. (b) **The row.** The pick read raw
> readback row `y`, but every presented frame is that readback row-flipped (DC-L05), so a pick hit
> the vertical mirror of the pixel clicked; `pickAsync` takes a presented pixel and picks row
> `h-1-y`. (c) **Density.** `EventSurface` passed element-local CSS px, while the pick is in canvas
> backing px, so at devicePixelRatio 2 a click picked the point at half its coordinates; it now
> scales by backing size over layout size, for picks only (the brush keeps CSS px). The independent
> review found what holding the gate costs: a pick per pointermove held it nearly all the time, and
> measured in Chrome a playing chart drew **0** frames in 2 s of hovering (20 with the pointer still).
> Hover picks are now paced by the display — at most one per animation frame, started after that
> frame's callbacks, one in flight, at the latest position — and a frame that is due renders before
> the next waiting pick: **20** frames in 2 s of hovering. A call still suspended across `shutdown()`
> settles into nothing (a generation count) instead of holding the gate of the core that replaced it.
> Still open, not this ticket: `shutdown()` disposes the core while a call may be suspended in it,
> as it always has for renders. Proved in
> Chrome 158 on nvidia / ampere (`adapter.info.isFallbackAdapter` false, the harness's three
> flags) on `manifest-play.html?play=0&region=0` with the committed `-O3` wasm: a real CDP mouse
> click on the line through `attachInteraction()` puts `1879048209` (`0x70000011`) in the
> `selection` signal, a click on an empty pixel clears it, `pickAsync` at the empty pixel and at
> the line's mirror resolves `null`, 20 concurrent `pickAsync` calls all resolve to the line — at
> DPR 1 (900×565) and DPR 2 (1800×1304). The same run with `origin/main`'s `EngineHost.ts` traps as
> the ticket describes. `EngineHost.pick.test.ts` (5 of 6 red on `origin/main`) and the DPR case in
> `EventSurface.test.ts` (red on `origin/main`) hold it. What a click still did **not** carry was
> the row: the browser `pick` returned the DrawItem id only — fixed by ENC-1881 (above).

> **ENC-1858 (2026-12-01):** item (2) is **RETIRED**. The id pass no longer writes a DrawItem's
> id into the pixel; it writes the item's **1-based ordinal in that pass's walk** and maps the
> decoded ordinal back through a per-pass table (`DawnPickBackend::pickOrder_`) to the full id,
> and `DawnPickResult::drawItemId` is a `dc::Id` (it was `uint32_t`). So the id can be anything
> 64 bits hold, and only the *number of pickable items in one pass* is bounded by the pixel's 24
> bits (16,777,215; an item past that is not drawn into the pick pass, so it cannot be hit rather
> than aliasing another). Proved by `dc_enc1846_pick_redraw` part A, extended: the manifest
> `mark.rect` DrawItem `0x70000011` must pick as itself, with `instanceIndex` naming the hit row
> (row 0 = key 1000 before and after its rewrite, row 1 = key 1010), and `GeometryClicked` must
> carry `0x70000011`. Red against `22ce120`'s backend — 5 failures, the hit decoding as `17` with
> instance −1 — and green with the fix, on Vulkan / RTX 3070 Ti. `rowId` stays −1 for a manifest
> mark: `ManifestSceneBinding` registers no `PickInstanceTable` rows, and nothing in this ticket
> asked it to; the instance index is the row in the source's sorted order.

> **ENC-1846 (2026-12-01):** item (1) is **RETIRED**. `DawnPickBackend`'s per-geometry pick
> buffers are now stamped with the `CpuBufferStore` versions they were built from and rebuilt on a
> bump — `DawnLine2dBackend`'s ENC-569 rule — and each pipeline's draw count mirrors its visible
> backend (bytes held for line2d / points / triSolid / triGradient / lineAA; the declared count,
> clamped to the bytes, for the rest). Proved by `dc_enc1846_pick_redraw`: (A) a keyed per-key
> merge moves one `mark.rect` row in place through `ManifestSceneBinding`; (B) a `triSolid@1`
> buffer is rewritten in place (the flat path `points@1` and `line2d@1` share); (C) an
> `instancedRect@1` record moves and the per-instance index pass resolves it. Each picks once to
> warm the cache, then requires a hit at the new position and a miss at the old one, with controls
> that frame 1 is the opposite. Red against `origin/main`'s backend (7 failures: every acceptance
> check on all three paths, plus warm ≠ cold), green with the fix, on Vulkan / RTX 3070 Ti.

1. ~~**A rewritten mark is hit-tested at its first rows.**~~ RETIRED (above). It covered **every**
   pick pipeline, not only the flat ones the ticket named: a `mark.rect` (`instancedRect@1`) had it
   too. A `latestPerBucket` rewrite, a keyed merge or a `play.frames@1` frame drew its new rows and
   picked its old ones.
2. ~~**A manifest mark's DrawItem id does not survive the pick.**~~ RETIRED by ENC-1858 (above).
   It was: the pick pass encoded an id as 24-bit RGB, and a manifest's ids start at
   `ManifestSceneBinding::kIdBase` = `0x70000000`, so a pick of a manifest mark decoded only the
   id's low 24 bits — the mark's DrawItem `0x70000011` picked as `17`. `scene.getDrawItem(17)` was
   null, so the per-instance pass never ran (`instanceIndex` −1), `rowId` was −1, and
   `GeometryClicked` carried the wrong target.
3. ~~**`points@1` and `line2d@1` are picked as filled triangles.**~~ RETIRED by ENC-1859 (above;
   DC-L-1859). Every flat pipeline went through one `pickFlat` pipeline created with
   `PrimitiveTopology::Triangles`, while the visible backends draw a PointList / LineList, so
   consecutive vertex triples were hit-tested as the triangle between them.
4. ~~**Two visible backends still cache forever.**~~ RETIRED by ENC-1860 (above). It was:
   `DawnTriAABackend` and `DawnTexturedQuadBackend` had no version check, so a rewritten
   `triAA@1` / `texturedQuad@1` drew its first bytes — and since ENC-1846 the pick pass hit-tested
   the NEW bytes, so for these two the mismatch ran the other way (picked where it was not yet
   drawn). No manifest mark reaches either pipeline.
5. ~~**Every browser pick traps.**~~ RETIRED by ENC-1873 (above). Found by ENC-1858 trying to click a manifest mark in Chrome.
   In Chrome 149 on a hardware adapter (nvidia / ampere), on the showcase's
   `manifest-play.html?play=0&region=0`, `await __engine.pickAsync(213, 276)` (a pixel on the
   line) rejects with `RuntimeError: memory access out of bounds` — at every pixel tried, through
   `attachInteraction()` with a real mouse click (EventSurface swallows the rejection, so the
   `selection` signal just stays empty), and with `22ce120`'s committed wasm as well as
   ENC-1858's. It is not an overlap with the host's in-flight render (a pick that waits it out and
   holds renders off traps too, first pick on a fresh page) and not `pick`'s `double` return (an
   `int` debug build traps the same way). In a `-O1 -g` build the top frame is Embind's
   `dynCall_diiiiii` stub, nothing inside `DcEngineHost::pick`. So the native pick is right (items
   1, 2) and **no browser user can reach it**. A node run cannot show this: `pick` returns 0 there
   for want of a device (DC-L07).

**Re-check.**
```bash
grep -c getCpuDataVersion core/src/gpu/DawnPickBackend.cpp        # 4 (0 before ENC-1846)
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json \
  ctest --test-dir build-dawn -R dc_enc1846_pick_redraw --output-on-failure  # passes; part A picks
                                                                  # id=1879048209 (0x70000011) instance=0 (item 2, retired)
grep -c 'pickOrder_' core/src/gpu/DawnPickBackend.cpp            # 8 (7 before ENC-1859; 0 before ENC-1858; item 2)
grep -c 'PrimitiveTopology::\(Lines\|Points\)' core/src/gpu/DawnPickBackend.cpp  # 6 (0 before ENC-1859; item 3)
grep -c getCpuDataVersion core/src/gpu/DawnTriAABackend.cpp core/src/gpu/DawnTexturedQuadBackend.cpp  # 4, 4 (0, 0 before ENC-1860; item 4)
ctest --test-dir build-dawn -R dc_enc1860_triaa_texquad_redraw --output-on-failure  # passes (item 4, retired)
npx vitest run packages/dc-wasm/src/EngineHost.pick.test.ts  # 18 passed (15 before ENC-1859; 5 red before
                                                             # ENC-1873, item 5; the ENC-1881 block 4 of 5
                                                             # red before it)
node packages/dc-wasm/scripts/validate-node.mjs | grep pickInstanceIndex  # PASS (ENC-1881 export)
# item 5, live: showcase dev server + Chrome with the harness's three hardware flags, then in the
# page's console on /manifest-play.html?play=0&region=0, with (x, y) a pixel on the drawn line:
#   const s = __engine.attachInteraction()  // click the line, then: s.store.get('selection').rows
#   await __engine.pickAsync(x, y)          // { drawItemId: 1879048209, instanceIndex: null, rowId: null }
#                                           //   (trapped before ENC-1873; a line has no row)
# ENC-1881, live: /manifest-play.html?play=0&region=0&mark=rect, click bar p (p-th from the left):
#   __manifestPlay.clicks.at(-1).hit        // { drawItemId: 1879048209, instanceIndex: p, rowId: null }
```
Falsification, run once by hand: restoring `origin/main`'s `DawnPickBackend.{hpp,cpp}` (at
`49d189d`) turns `dc_enc1846_pick_redraw` red — 7 failures. Building ENC-1858's extended test
against `22ce120`'s `DawnPickBackend.{hpp,cpp}` (the raw-id encoding) turns it red — 5 failures,
all in part A.

**Working around it.** (3) Retired. (4) Retired. (5) Retired.

**Ticket.** ENC-1858 for (2) (done); ENC-1859 for (3) (done); ENC-1860 for (4) (done); ENC-1873 for (5) (done).

**Verified at** `22ce120` + the ENC-1858 branch, 2026-12-01 — the re-checks above as shown; the
render test on Vulkan / NVIDIA GeForce RTX 3070 Ti and on lavapipe
(`VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`); item 5 in Chrome 149 on
nvidia / ampere. Item 5's retirement verified at `f4f1a6e` + the ENC-1873 branch, 2026-12-02,
in Chrome 158 on nvidia / ampere. (First verified at `49d189d` + the ENC-1846 branch.) Item 3's
retirement verified at `aabf3cf` + the ENC-1859 branch, 2026-12-02 (DC-L-1859). Item 4's
retirement verified at `a46ebc9` + the ENC-1860 branch, 2026-12-02, on Vulkan / NVIDIA GeForce
RTX 3070 Ti (the two `grep -c` lines and the `dc_enc1860` ctest above).

---

## DC-L-1859 — A 1 px dot or line is picked on its drawn pixels, widened to the pointer's CSS pixel — and no further *(item 6 — a fractional layout width drifted the pick — RETIRED by ENC-1887)* 🟡

**Claim.** The pick footprint of a **hairline** — a `points@1` dot or a `line2d@1` line, both
drawn exactly 1 canvas px wide on Dawn (DC-L-1830 (2)) — is decided (ENC-1859, ruled by Nick
2026-12-02): **its drawn pixels, widened to the CSS pixel the pointer names.** A pointer reports
positions in CSS pixels, so at `devicePixelRatio` d one position is a d × d block of canvas
pixels and cannot name one canvas pixel inside it; an exact-pixel pick made three dots in four
unclickable at d = 2 (measured: 0 of 6 dots and 2 of 7 line points reachable in Chrome). So:

- The pick pass draws each hairline with its visible topology (PointList / LineList), so it lands
  in the pick target on exactly its drawn pixels (`DawnPickBackend::flatTopologyOf`).
- `EngineHost.pickAsync` hands the core the pointer's cell (`pointerCell`: the canvas pixels the
  CSS pixel holding (x, y) covers) with the exact pixel; `DcEngineHost.pick(w, h, x, y, x0, y0,
  x1, y1)` and `DawnSceneRenderer::renderPick(…, DawnPickCell, …)` take it.
- A hairline lit at **any** pixel of the cell is a candidate; every other mark only at the exact
  pixel (its footprint is its drawn extent — a fill or a rect is not widened). The topmost
  candidate (latest in scene order) wins, so a dot above a fill wins its cell and a dot hidden
  under one does not.
- **Cost.** The cell is read with ONE copy + map of just its rectangle
  (`GpuDevice::readPixelRect`, Dawn override), and only when the pass drew a hairline; the
  instance pass reads its one pixel the same way. `readPixel` copied the **whole target** per
  call, so the first cut (one `readPixel` per cell pixel) cost 27 ms per pick at a 2 × 2 cell and
  2.7 s at 8 × 8 on 1920 × 1080 (the independent review's bench). Now, same bench, Debug
  `dc_gpu`, RTX 3070 Ti: **2–3 ms per pick for 1 × 1 through 8 × 8 cells**, with or without a
  hairline — below the old exact pick's 7–9 ms.
- **The cell's arithmetic is exact at fractional ratios.** `pointerCell` recovers the CSS pixel
  with slack for the caller's floating-point scale (a v of `19 × 704 / 640` divided back gives
  18.999999999999996) and spans it with integer products first; the vitest sweep (1.1, 1.25 with
  rounded backing sizes, 1.5, 1.75, 2.5, 3, 2) requires every canvas pixel to be reachable and
  every cell to be exactly the pixels its CSS pixel overlaps — red against the first cut, which
  left 25 canvas pixels unreachable at 704 / 640.
- A cell is intersected with the view; one that does not hold the pick pixel is ignored (the
  pick is exact); then it is capped at `kMaxPickCellSide` = 8 per side, keeping the pick pixel.

What it does **not** do:

1. **No hover or snap tolerance.** A click one CSS pixel beside a hairline — a cell holding none
   of its pixels — misses, as does a click between dots. A larger hit radius (snap to the nearest
   dot, a hover halo) is a separate UX choice, **not made here**; it would be a declared policy,
   not a change to this footprint.
2. **Native callers get the exact pixel.** `renderPick` without a cell is a one-pixel cell, as
   before; only a caller that passes the pointer's cell (the browser path) widens.
3. **The cell is capped at `kMaxPickCellSide` = 8** canvas px per side; no real device pixel
   ratio reaches it.
4. **`points@1` / `line2d@1` still report no row** (`instanceIndex` −1 / `null`): the pick has no
   per-instance pass for them (DC-L-1846, ENC-1881 note).
5. **Every Dawn pick cache is keyed by (geometry id, buffer version), not by store** (found
   writing the test, not changed): one renderer used across two `CpuBufferStore`s that hand out
   the same ids at the same versions serves the second the first's bytes. One store bumps
   versions monotonically, so a browser page cannot hit it; the test uses a renderer per scene.
6. ~~**When the canvas's layout width is not a whole number of CSS px, the host's CSS → canvas map
   drifts, so a click one CSS pixel beside a hairline can hit** (open, **ENC-1887**).~~
   **RETIRED by ENC-1887 (2026-12-02).** `EventSurface.pickPx`, `pickAsync`'s `pointerCell` and the
   showcase page now all take the canvas's size from one function, `canvasLayoutBox`
   (`packages/dc-wasm/src/interaction/layoutBox.ts`). It reads the content box from the computed
   style, offset by the padding, which is the frame `offsetX/Y` use. When the element has no
   transform of its own and the rect's size agrees with the computed size, it **snaps both ends
   of the box to the device pixels the canvas is painted over**: the image starts at the device
   pixel its leading edge rounds to, not at the layout edge `offsetX` counts from. Snapping the
   size alone left any canvas whose edge is not on a device pixel off by up to half one (the
   second independent review). **Measured, not assumed:** a device-resolution screenshot matched
   against the canvas raster shows the canvas painted exactly at the rounded edge in every layout
   tried: layout edges at device (3.75, 1.25), (1.375, 0.375) and (1.344, 0.438) were painted at
   (4, 1), (1, 0) and (1, 0). Neither raw source is exact. The computed width is
   a string rounded to 6 significant digits (`"1283.2px"`; a 1000.203125 px box reads
   `"1000.2px"`, the independent review's counterexample). The bounding rect is float32
   (1283.2000732), which lands an exact boundary (CSS 260 → canvas 325 at 1.25) a hair short.
   `pointerCell`'s span takes the same 1e-6 slack as its CSS-pixel recovery; at snapped widths
   399 of 7069 swept cells are wrong without it (a vitest case).
   **A second cause was found live: Chrome rounds a MouseEvent's `offsetX/Y`.** A `click` or
   `mousedown` at x 467.5 reports `offsetX` 468 and `clientX` 467, which names the neighbouring
   CSS pixel. A PointerEvent carries the exact 467.5. `EventSurface` already listened to pointer
   events. The showcase page picked on `click`, and now picks on `pointerup` (primary button). A
   host that picks from a `click`'s offsets reintroduces up to half a CSS px of error.
   Measured in Chrome 158 on nvidia / ampere (`adapter.info.isFallbackAdapter` false). Real CDP
   clicks were made at each CSS pixel + 0.5 (and + 0.1 / + 0.9), on
   `/manifest-play.html?play=0&region=0&mark=line2d|point`, and judged by the drawn pixels
   located by colour in the canvas-only raster. At DPR 1.25 (1283.2 CSS px over 1604 canvas px)
   every one of 2525 line cells and 47 dot cells hits; 0 of 2459 and 0 of 123 cells exactly one
   CSS pixel beside them hit. At DPR 1.5 (569.33 CSS px tall) the line is 2122 / 2122 and
   0 / 2470, the dots 28 / 28 and 0 / 95. Control, the same harness with `origin/main`'s three
   files: at + 0.25 (the width drift alone) 73 of 492 beside-line cells hit; at + 0.5 (adding the
   click rounding) 207 hit and 244 of 505 line cells miss; the dots at 1.25 hit 21 of 123 beside
   cells and only 5 of 47 drawn ones; at 1.5 196 of 494 beside-line cells hit.
   **At a fractional origin**, the canvas was given a margin before load: (3, 1) and (1.1, 0.3) at
   DPR 1.25, and (0.9, 0.3) at 1.5. Each click was judged in device space against the measured
   painted position, with no CSS-pixel grid: a pointer on a drawn pixel (its centre and within
   0.03 of each edge) must hit, and a pointer at least 1 CSS px from every drawn pixel must miss.
   Results: line 1680 / 1680, 1685 / 1685 and 1685 / 1685 hit, with 0 / 484, 0 / 450 and 0 / 458
   far clicks hitting; dots 95 / 95 and 0 / 133 at both ratios. Control (size-only snapping, the
   branch's previous commit): 105 of 1685 drawn-pixel clicks on the line at 1.5 miss, as do 13 of
   95 dot clicks at 1.25.
   **Not covered.** The snap uses the viewport-relative rect, so a page scrolled by a non-whole
   number of device pixels is unmeasured. A rotation or flip on an **ancestor** is not detected,
   because only the element's own `transform` and the rect's size are checked; a scale is detected.
   A page whose backing store is not the painted device span (sized from the integer
   `clientWidth`, as `manifest-play` does) is resampled by Chrome, and the 1:1 judge above could
   not score it.
   *Original text, kept:*
   `EventSurface.pickPx` and the showcase page scale by the canvas's **integer** `clientWidth`,
   and `pointerCell` follows that ratio to stay consistent with the point it is handed; but the
   real layout width can be fractional — at DPR 1.25 the showcase canvas is 1282.4 CSS px over
   1603 canvas px, not 1282. The drift grows across the canvas to at most ½ CSS px (DPR / 2
   canvas px) at the far edge; it can happen at any DPR, including 2, whenever the layout width
   is fractional. Measured at DPR 1.25 in Chrome: every dot and line cell still hits (20/20,
   15/15), but judged by the real geometry 5 of 8 clicks exactly one CSS pixel beside the
   `line2d@1` line hit it, and 13 of 71 empty cells around the dots. Judged by the host's own
   `clientWidth` model all 61 and 36 empty cells miss, so the cell rule is right and the ratio is
   the error. Exact-pixel picks of every mark carry the same drift. A whole-number layout width
   (the DPR 1 and 2 runs above) is unaffected. **Fix EventSurface and `pointerCell` together:**
   moving only one to a fractional width makes them disagree again (the review measured 1 canvas
   px unreachable at 640.4 / 640 / 704). Workaround: none.

**Re-check.**
```bash
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json \
  ctest --test-dir build-dawn -R dc_enc1859_pick_footprint --output-on-failure  # passes
grep -c 'isHairlinePipeline' core/src/gpu/DawnPickBackend.cpp      # 3 (0 before ENC-1859)
npx vitest run packages/dc-wasm/src/EngineHost.pick.test.ts        # the ENC-1859 and ENC-1887 blocks pass
npx vitest run packages/dc-wasm/src/interaction/layoutBox.test.ts  # ENC-1887: passes
# live: showcase dev server + Chrome with the harness's three flags, at --force-device-scale-factor
# 1, 1.25, 1.5 and 2, /manifest-play.html?play=0&region=0&mark=point (or mark=line2d): click the CSS pixel
# holding a drawn dot / line pixel -> __manifestPlay.clicks.at(-1).hit.drawItemId 1879048209;
# a CSS pixel holding none of them (beside it, or between dots) -> null.
```
`dc_enc1859_pick_footprint` picks **every** pixel of a manifest `mark.point`, a manifest
`line2d@1` `mark.line` and a raw `line2d@1` and requires the hit set to equal the lit set; then
every aligned 2 × 2 cell (d = 2) and requires a hit iff the cell holds a drawn pixel; then that a
fill is not widened (with a far dot in the pass, so the cell is really scanned) and that the
topmost candidate wins, each with a control, plus that a cell not holding the pick pixel is
ignored and an oversized one is capped. Falsification, run
once by hand: the test's first version (the whole-frame and probe checks, parts A–C, before the
cell API existed) against `origin/main`'s `DawnPickBackend.{hpp,cpp}` (at `aabf3cf`) — 7 failures
(the dot triangle picks 336 undrawn pixels and none of the 3 dots; the manifest line picks 0 of
its 60 pixels; the raw line 656 undrawn pixels); with the cell candidate disabled — 4 failures
(every hairline cell check and D2); with the cell widening every pipeline — D1 fails (17 of 17
edge cells pick the fill).

**Ticket.** ENC-1859 (done). (6) ENC-1887 (done). Hover / snap tolerance: none (not decided).

**Verified at** `aabf3cf` + the ENC-1859 branch, 2026-12-02 — the native test on Vulkan / NVIDIA
GeForce RTX 3070 Ti and on lavapipe; in Chrome 158 on nvidia / ampere
(`adapter.info.isFallbackAdapter` false, the harness's three flags), at DPR 1 (1280 × 709) and
DPR 2 (2560 × 1418), dots and line located by colour in a canvas-only capture, not by the pick:
all 20 dots and 15 cells along the line hit; 97 (dots) and 56 / 51 (line, DPR 1 / 2) cells
holding no drawn pixel miss, among them every cell exactly one CSS pixel beside a dot or the line.
The same run with `origin/main`'s wasm and `EngineHost.ts`: 3 of 20 dots and 0 of 15 line cells
hit, and 19 (DPR 1) / 15 (DPR 2) empty cells between dots hit. At DPR 1.25 (1603 × 889): every
dot and line cell hits; for the empty cells see item (6). Re-run on the final branch, after the
independent review's fixes (single-rectangle readback, exact `pointerCell`, the clamp): the
counts above unchanged at DPR 1 and 2. Item 6's retirement verified at `a46ebc9` + the ENC-1887
branch, 2026-12-02, in Chrome 158 on nvidia / ampere at DPR 1.25 and 1.5 (the counts in item 6).

---

## DC-L-1830 — A `points@1` point is 1 px on the Dawn renderer: `pointSize` and a `mark.point`'s `size` are ignored *(item 1 — a changed buffer drew its first bytes forever — RETIRED by ENC-1830)* 🟡

> **ENC-1830 (2026-12-01):** item (1) is **RETIRED**. `DawnPointsBackend` now has
> `DawnLine2dBackend`'s ENC-569 rule verbatim: each geometry's GPU buffers are stamped with the
> `CpuBufferStore` versions they were built from, rebuilt on a bump, and drawn with the count the
> current bytes hold (bytes / stride), not the geometry's declared `vertexCount`. Proved by
> `dc_enc1830_points_redraw` (a keyed per-key merge rewrites one `mark.point` row in place; the
> warm renderer's redraw must equal a cold renderer's, and the moved dot must land on the row its
> new value maps to) — red against the old backend (3 failures, both acceptance checks among
> them), green with the fix, on Vulkan / RTX 3070 Ti. And in Chrome on nvidia/ampere with the
> rebuilt wasm: `apps/showcase/manifest-play.html?mark=point&region=0` seeked to frames 120 and
> 220 drew identical dots before the fix and the right frame after it (all 20 dots on the
> frame-120 line view, 0 of 20 before); `?mark=point&play=0&rewrite=8000` (a keyed rewrite, no
> play) kept the old heights before the fix — and slid every dot 55 px sideways, the new view
> transform applied to stale bytes — and draws the new values after it.

1. ~~**A `points@1` draw item whose bytes change draws what it first uploaded.**~~ RETIRED (above).
   It was: `ensureGeoBuffers` uploaded once and cached by geometry id; unlike the line2d, lineAA
   and instanced backends it never compared `CpuBufferStore::getCpuDataVersion`, so a
   `latestPerBucket` rewrite, a keyed merge or a `play.frames@1` frame kept its first bytes. Found
   by ENC-1795 in Chrome: the render store's bytes and version changed between frames 20 and 80,
   the canvas did not.
2. **Points are 1 px.** WebGPU's `PointList` has no point size, and the backend ignores
   `DrawItem::pointSize` (TODO(ENC-490) in the `.cpp`), so `mark.point@1`'s `size` (alias
   `width`) — which its catalogue doc says "sets the point size" — draws nothing different on the
   Dawn renderer or in the browser. On a 1200 px canvas the dots are single pixels (the ENC-1830
   proof shots are dilated for viewing).
3. ~~**Picking still sees the first bytes.**~~ RETIRED by ENC-1846 (DC-L-1846 below).
   `DawnPickBackend::ensureGeoBuffers` (`core/src/gpu/DawnPickBackend.cpp`) had the same
   cache-forever shape item (1) had, so a rewritten mark drew its new rows and hit-tested its old
   ones. Found by ENC-1830's review.

**Re-check.**
```bash
grep -c getCpuDataVersion core/src/gpu/DawnPointsBackend.cpp     # 4 (0 before ENC-1830)
ctest --test-dir build-dawn -R dc_enc1830_points_redraw --output-on-failure   # passes
grep -n 'pointSize' core/src/gpu/DawnPointsBackend.cpp            # 3 lines, every one a comment
grep -c getCpuDataVersion core/src/gpu/DawnPickBackend.cpp        # 4 (0 before ENC-1846; item 3)
```
Falsification, run once by hand: restoring `origin/main`'s `DawnPointsBackend.{hpp,cpp}` (at
`13be3dc`) turns `dc_enc1830_points_redraw` red — the warm redraw equals frame 1, the cold one does
not.

**Working around it.** (2) In a manifest, draw sized dots as small `mark.rect` boxes
(`instancedRect@1`); `instancedPointColor@1` has per-point size but no manifest mark unit reaches
it. (3) Retired.

**Ticket.** ENC-490 for (2); ENC-1846 retired (3).

**Verified at** `13be3dc` + the ENC-1830 branch, 2026-12-01 — the re-checks above as shown; the
render test on Vulkan / NVIDIA GeForce RTX 3070 Ti and on lavapipe
(`VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`).

---

## DC-L-1786 — A declared starting range is asked once per load, and does not move the view 🟡

**Claim.** ENC-1786 (chart-fill SPEC `specs/2026-12-01-chart-fill/SPEC.md` D-s (iv)) adds
`discover.start@1 {source, lo, hi}`: the first and last value, **inclusive**, of a starting range
along the axis the source is discovered along — a bar ordinal on the `[x][fields]` layout; on a
KEYED source, the key its marks place x by (DC-L-1785), in **its own units**. An INT64 key's bound
is an integer literal or a decimal string, both exact at any magnitude; the manifest is now parsed
at full precision (as the schema and region ranges already were), so a FLOAT64 bound written as an
exact key value (`%.17g`) is that value — the default parse misreads about one in five of them. As soon as the stream's schema is known — at load, or
when the schema arrives second — the engine queues region requests for the steps whose values lie
in `[lo, hi]`, less anything discovered or in flight, before any data and whatever the X window is.
That retires DC-L-1718 (3)'s "nothing is asked before data" for any manifest that declares one.
The bounds are data values: nothing in it reads a clock. What it does **not** do, each measured by
`dc_enc1786_discover_start` (A–F; F is the independent review's findings, each seen red before
its fix):

1. **Asked once per load.** A reply retires the request as any reply does (DC-L-1785 (3)); what a
   partial reply did not cover is **not** asked again by this unit (C). `discover.onEnter@1` asks
   for what the view enters, as before; reloading the manifest asks for the range anew. A
   re-registered identical schema does not (A); one that moves the discover key's steps (dtype,
   compact base or step) drops that source's queued and in-flight requests, which named old steps,
   and asks the range anew in the new ones (F).
2. **It does not move the view.** Before data the X window is the scale's placeholder domain and
   stays so; once the reply lands, what is shown is the X scale's, the fit's and the follow's. A
   view whose X domain is a fixed literal far from the range shows none of it until a follow or a
   pan takes it there. Moving the view to the range would be a separate declared policy.
3. **The bound does not clip it before data** (D). `discover.bound@1` centres on the view, which
   before data is the placeholder; its in-flight clip now waits until the source holds something.
   Once it does, the bound wins as before: a starting range wider than the bound is fetched whole
   and then evicted outside it — accepted with no warning (measured: start 1000 steps, bound 60,
   1000 records ingested, 60 kept).
4. **Refused, by name, whichever of schema and manifest arrives second** (E): `lo > hi`; a string
   bound on a bar ordinal or a FLOAT64 key; an INT64 bound that is not an integer, or one written
   with a fraction or exponent at or past 2^53; a malformed decimal; a range holding no REQUESTABLE
   step (DC-L-1785 (2)), or no HOLDABLE bar ordinal (an integer with |x| <= 2^24, which the f32 x
   lane holds exactly); the unit twice on one source. A range that could ask for nothing is an
   error, never a silent no-op. A bar range reaching past 2^24 is asked only up to it (F).
6. **Two sources on one stream each ask.** Discovered space is per source, so two sources reading
   one stream with a starting range each queue two identical requests; one reply retires both.
7. **Size: +31,364 B of `.wasm`** (1,916,353 → 1,947,717, -O3): `DiscoverStart.cpp`, now 86 of 198
   `libdc.a` members extracted. Still 42 Embind methods: no new export (the unit is data).

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1786_discover_start --output-on-failure    # A–F
node packages/dc-wasm/scripts/validate-node.mjs | grep -A5 'ENC-1786)' | grep -c FAIL   # -> 0 (5 checks)
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh registerDiscoverStartV1 startSteps   # PRESENT x2
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                         # 1947717 at ENC-1786
```
Falsification, run once by hand: skipping the start step in `discoverStep` (`if (true || …)`) turns
11 checks red, the acceptance among them; dropping the bound's "holds something" guard turns D red; the default (not full-precision)
manifest parse and dropping the re-encode reset turn F's three checks red.

**Working around it.** (1) declare `discover.onEnter@1` too, so the view asks for what it enters;
(2) declare a follow policy, or an X domain that covers the range.

**Ticket.** None for (1)–(7).

**Verified at** the ENC-1786 branch (base `cd70337`), 2026-12-01 — every re-check above as shown.

---

## DC-L-1785 — A keyed source is discovered along ONE key, in compact steps; a reply retires every request it overlaps 🟡

**Claim.** ENC-1785 generalises discovered space and region requests from `x` to the key
dimensions of a KEYED stream (chart-fill SPEC D-s (i), (ii), D-l). A keyed source with a
`discover.*` unit is discovered **along the key its marks place x by**, in that key's **compact
steps** (value = base + n * step — the keyed form of a bar ordinal). A live keyed record at or
past the live end discovers its step contiguously with the live data before it
(`[liveEnd, n + 1)`), as an `[x][fields]` bar does; one BEHIND the live end — a late,
higher-watermark correction — discovers only its own step `[n, n + 1)`, so a frame mixing a
correction for step 10 with the new step 120 never marks 11..99 discovered (review finding F1).
On the first live frame each record discovers its own step. A request for undiscovered steps `[x0, x1)` carries `ranges`: ONE treaty
`dataplane.v1.KeyRange` over that key, **inclusive**, in the key's **own units** —
`lo = base + x0 * step`, `hi = base + (x1 - 1) * step`, computed by the record decode's own
arithmetic — and **no other key**, which per treaty asks for all of it: a time × price view asks
for a time range with the full price range. The reply comes back through
`ingestRegionRanges(stream, rangesJson, records)` (C++ `ingestRegion(stream, ranges, …)`): its
records merge per key (ENC-1784), and it discovers the steps whose values lie in its range over
that key — **with or without records**, so an empty reply is discovered-and-empty and is never
asked for again (D-s (ii)). `ingestRegion(stream, x0, x1, …)` on a KEYED stream is now **refused**,
naming the ranges form: one region form per layout (D-z).

The request, as `takeRegionRequests()` returns it (the shape a forwarder — customer-layer
ENC-1787 — copies into a treaty `RegionRequest`; `x0`/`x1` are the engine's own bookkeeping):

```json
{"id":3,"source":"d","stream":"tp","x0":20,"x1":71,
 "ranges":[{"key":"time","lo":{"int64Value":"1764462000000000000"},
                          "hi":{"int64Value":"1764465000000000000"}}]}
```

INT64 bounds are decimal strings (exact past 2^53); FLOAT64 bounds are JSON numbers printed
`%.17g` and parsed back with rapidjson's FULL-PRECISION flag — its default parse is not exact
(`-2.0999999999999986e+307` came back one ulp off, and a request's own echo then discovered
nothing; `dc_enc1785_keyed_discover` F, 4/5 without the flag). `ingestRegionRanges` reads exactly that array back, under the rules treaty gives
for a malformed request. The KEYED **record** bytes are unchanged: still `StreamSchema.hpp`'s
header (ENC-1783), which embassy ENC-1781 packs.

What it does **not** do, each measured:

1. **One key, the x-placed one.** Discovered space is one-dimensional, along the key a source's
   marks place x by; every other key is always requested whole. A reply that names a range over
   **any other key** covers part of the space only, so it discovers nothing (its records still
   merge) and the overlapped request is asked again. Discovering along price as well is a new
   `discover.*` unit (D-s (i)), never this one widened. Marks placing x by two different keys, or
   by a field, are refused at load.
2. **The discovered key must be ORDERED and held as its compact step count** — the manifest's
   `keyForm: {"<key>":"compact"}`, or the form the records carry. A categorical key, a key held as
   its full (f32-narrowed) value, and a key with no compact form are refused by name, whichever of
   schema and manifest arrives second. Discovered space and requests are clamped to the
   REQUESTABLE steps: `|n| <= 2^24`, the steps a key column can hold exactly (DC-L-1784 (1)), and
   only where `base + n * step` is a real point of the key — for INT64 where it does not wrap (an
   ns hourly grid wraps past step 2,071,919, well inside 2^24; a daily one past ~87k), for FLOAT64
   where it is finite. Space beyond is never asked for: it could never be answered — asking
   emitted `lo > hi` or a non-JSON `inf`, and that request stayed in flight for ever (review
   finding F2, reproduced; now `dc_enc1785_keyed_discover` F). *ENC-1895 (2026-12-02): a key with
   no compact form but a grid (krn's) can now be given one by the VIEW,
   `keyForm: {"<key>": {"form": "compact", "base": …}}` — DC-L-1895.*
3. **A reply retires every in-flight request it overlaps** along the key — accepted or refused,
   whole or partial — as on the `[x][fields]` layout (DC-L-1718 (1)). So answer ONE request with
   ONE call: covered records and never-ingested sub-ranges together, over the request's ranges.
   That is ENC-1759's partial-coverage option A as a single call, and option B (an error that ends
   the request, answered as an empty reply over its `uncovered` ranges) works too. A forwarder
   that splits one reply into two calls gets the remainder asked once more between them. A
   refused reply (a record outside its ranges) also retires, and the call's own discover step
   asks for that space again at once (review finding F3; the `[x][fields]` form still waits for
   the next view or data change, DC-L-1718 (1)). *ENC-1884 (2026-12-02): a reply can now be taken
   in chunks without any of this — `addRegionRecords` per chunk retires nothing, and one
   `answerRegion` at the end retires and discovers — DC-L-1884.* *ENC-1916 (2026-12-02): a call
   that names its requests retires exactly those, not every request it overlaps — DC-L-1916.*
4. **Records on unreal steps still land.** A live record whose compact count lies past an INT64
   wrap is held (its column is the exact count) and discovered by live data, but no request ever
   reaches its step and no range can name it: the wrapped value is not on the key's line
   (DC-L-1783 is why the decode wraps rather than fails). A FLOAT64 key there decodes to `inf`
   and the record is refused, as before.
5. **Built against treaty ENC-1759's unmerged `KeyRange`** (`013e231`, branch
   `enc-1759-treaty-region-request-reply-and-error-me`): inclusive bounds, full units, absent key =
   whole range. If ENC-1759 changes any of that before it merges, this changes with it.
6. **Still no manifest hash and no timeout** on a request (DC-L-1718 (1), (6)): those are
   customer-layer's (ENC-1788, SPEC D-s (iii), (v)).
7. **Size: +44,550 B of `.wasm`** (1,854,783 → 1,899,333, -O3): `ingestRegionRanges` and the
   KeyRange parser. 42 Embind methods; still 85 of 197 `libdc.a` members extracted (no new TU).

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1785_keyed_discover --output-on-failure   # A–F: acceptance, records, float exactness, bound, refusals, review findings
node packages/dc-wasm/scripts/validate-node.mjs | grep -A6 'ENC-1785)' | grep -c FAIL   # -> 0 (the shipped module)
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh ingestRegionRanges parseKeyRanges   # PRESENT x2
grep -c '      .function("' core/wasm/dc_engine_host.cpp                     # 42
stat -c %s packages/dc-wasm/wasm/dc_engine_host.wasm                         # 1899333 at ENC-1785
```
Falsification, run once by hand: making `ingestRegion`'s discovered-space update unconditional-off
(`if (false && a.discovers …)`) turns 6 checks red — the acceptance's discovered-and-empty check,
A's and B's single-request checks (the space answered empty was asked again: 2 requests), C's
exactness (0/25), and both F2 "nothing re-asked" checks. Dropping the full-precision parse flag
turns F's bit-exact round trip red (4/5).

**Working around it.** (1) put the key to discover along on x; (2) declare a compact form and
prefer it; (3) answer each request with one call.

**Ticket.** ENC-1786 (a manifest-declared starting range: still nothing is asked before data,
DC-L-1718 (3)) — landed, `discover.start@1`, DC-L-1786; ENC-1788 for (6); none for (1), (2), (4),
(7). (5) follows ENC-1759.

**Verified at** the ENC-1785 branch (base `cc9f8b2`), 2026-12-01 — every re-check above as shown.

---

## DC-L-1784 — The per-key merge: what a keyed source's columns can and cannot hold, and what it leaves to ENC-1785 🟡

> **ENC-1838 (2026-12-01):** item (1) is **RETIRED for the event-time key** — its full value is
> held as exact grid steps from the first value the stream delivers (DC-L-1838). Any other key's
> full value is still narrowed to f32, as item (1) says. Item (1) is kept below as it stood.
>
> **ENC-1785 (2026-12-01):** item (3) is **RETIRED** — a keyed source now has discovered space
> along the key its marks place x by, `discover.*` on it is accepted (with that key in compact
> form), it queues region requests over its keys, and `ingestRegion`'s `[x0, x1)` on a keyed
> stream is refused in favour of `ingestRegionRanges`. See DC-L-1785. Item (3) is kept below as it
> stood. The re-check's `validate-node` region calls use the ranges form now.
>
> **ENC-1805 (2026-12-01):** item (2) is **RETIRED** — `scale.time@1` maps a keyed source's
> event-time key, its clock read from the key's declared encoding (compact: base + n * step;
> full: ns). See DC-L-1805. Item (2) is kept below as it stood.

**Claim.** ENC-1784 lands KEYED records (DC-L-1783) in a view: a `source.stream@1` that names
`keys` binds a KEYED stream, and `ingestFrame` (live) and `ingestRegion` (a region reply) both
**merge per key** (chart-fill SPEC D-g, D-h). The rule is one line: per exact key tuple, the
record with the **higher watermark** wins, never arrival order; an **equal** watermark leaves the
held value (Nick, via the manager, 2026-12-01). There is no close flag and no lock: an old key
takes a later record whose watermark is higher. Rows are one per tuple, sorted by tuple
(`dc::planKeyedMerge`, `KeyedRecords.hpp`). A keyed source requires `consume: "latestPerBucket"`;
`append` is refused at load. What the merge does **not** do, each measured:

1. **A key column is f32, so a full value is not exact.** A key column holds the **exact step
   count** n (value = base + n * step) when the compact form is in effect — the manifest's
   `keyForm` preference, else the form the records carry (D-m, confirmed ws #251) — and the
   **value narrowed to f32** when the full form is in effect. An int64 nanosecond time key at
   today's epoch has neighbouring f32 values minutes apart, so a time key drawn in full form is
   wrong; prefer `compact`. The merge itself compares the exact decoded tuple, so this costs
   drawing precision only, never which record wins. A step count with |n| > 2^24 (not exact in
   f32), a value off the declared compact grid, and a full float64 value outside f32 range are
   **refused** — the whole call, naming the record and key — never stored inexactly. No 64-bit
   columns here (option C, out of scope).
2. **No time axis over a keyed key yet.** `scale.time@1` maps an epoch-ms `timestamp` column or
   the `[x][fields]` layout's ordinal `x` through the schema's `timeBasis`; a KEYED schema has no
   `timeBasis` (treaty refuses one) and no `x`, so a time scale over a keyed source's step-count
   column is refused by name. The compact base and step are what it would need.
3. **Discovered space and region requests are still x-only (ENC-1785).** A keyed source has no
   `x`, so it has no discovered extents; `discover.*` on it is refused (no `timeBasis`); it never
   queues a region request; and `ingestRegion`'s `[x0, x1)` must be a finite, non-empty span but
   bounds nothing and is not recorded. A region reply on a keyed stream is merged per key exactly
   as live data is — not "authoritative" for what it carries, as the `[x][fields]` region is.
4. **A call carrying both layouts commits in two steps:** the `[x][fields]` sources, then the keyed
   ones. Every record is validated before either, so only a structural rebuild failure can split
   them, and that rolls back the keyed sources alone: the call then returns that failure, while
   its `ingestedRecords`, drop counters and discover step account for the `[x][fields]` part that
   did commit. (The independent review found the keyed half reading freed sources when the
   `[x][fields]` half re-loaded the manifest; keyed sources are now re-resolved by id —
   `dc_enc1784_keyed_merge` F1, which is an ASan use-after-free on the pre-fix code.)
5. **A rewrite that changes bytes repacks from row 0** (O(N)), on a fresh load of the manifest so
   every running fold forgets the superseded value — the same price as DC-L-1721, for the same
   reason. A rewrite that changes nothing, and new keys all after the held ones on a live frame,
   stay O(Δ). Measured while testing this: a region **before the head** under `fit.lifetime@1`,
   or under `follow.live@1`, gives store bytes that differ from one full build **on the
   `[x][fields]` layout too** (a scratch probe over ENC-1717's own manifest at `0ca5acb`: 2 of 4
   fit/domain configurations differ without follow, 4 of 4 with it), so the keyed tests compare
   bytes under `fit.fixed@1` and a non-live stream, as ENC-1717's do.
6. **A schema that redeclares a stream's keys while a source holds rows of it is refused**: held
   tuples and step counts mean the old keys. The check compares with the keys recorded when the
   rows were merged, so displacing the schema first (another schema on its buffer id or name)
   does not get round it (review finding, `dc_enc1784_keyed_merge` F2). Re-load the manifest to
   start the source over. An identical re-registration is a no-op, as before.
7. **Rows are sorted by the schema's whole key tuple, in schema key order** — not by the keys a
   source lists, nor in its order. A source that lists a subset of the keys, or lists them in
   another order, holds a key column that need not be monotonic, and two rows can show the same
   values in every listed column (they differ in an unlisted key).
8. **A COMPACT FLOAT64 key is one key per decoded value, not per step count.** The tuple is the
   decoded `base + n * step`; if the declared step is so small against the base that two counts
   round to one value, they merge as one key and the column shows the winning record's count. A
   producer declaring such a grid has declared keys that cannot be told apart.

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1784_keyed_merge --output-on-failure      # P, A–F: acceptance, live/region, 24 shuffles, columns, binding, review findings
grep -n 'inWm\[i\] > ' core/src/manifest/KeyedRecords.cpp                  # the rule: strictly higher only (2 sites)
node packages/dc-wasm/scripts/validate-node.mjs | grep 'ENC-1784' -A12     # the merge on the shipped module
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh dc::planKeyedMerge   # PRESENT
```
Falsification, run once by hand: making both sites of the rule unconditional (arrival order wins)
turns 10 checks of `dc_enc1784_keyed_merge` red, including both acceptance checks and C.

**Working around it.** (1) declare a compact form for a time key and prefer it; (2)–(3) wait for
ENC-1785 and a scale ticket; (6) re-load the manifest.

**Ticket.** ENC-1785 for (3). None yet for (2) and (1)'s 64-bit columns.

**Verified at** the ENC-1784 branch (base `0ca5acb`), 2026-12-01 — every re-check above as shown.

---

## DC-L-1783 — A COMPACT INT64 key wraps instead of failing *(items 1 and 2 — no view landed KEYED records, and the decoder was not in the shipped wasm — RETIRED by ENC-1784)* 🟡

**Claim.** ENC-1783 adds the versioned KEYED record layout (treaty ENC-1758
`StreamSchema.record_layout = KEYED`; chart-fill SPEC D-m): `registerStreamSchema` accepts a
KEYED schema under every treaty key rule, and `dc::decodeKeyedRecords` (`KeyedRecords.hpp`)
decodes its records by applying each key's DECLARED encoding — one lane plan, one loop, for any
number of keys. Three things it does not do yet:

1. ~~**Decoded records reach no source.**~~ **RETIRED by ENC-1784** (2026-12-01): a
   `source.stream@1` that names `keys` binds a KEYED stream and merges its records per key, the
   higher watermark winning (DC-L-1784). A source over a KEYED stream that names **no** `keys` is
   still refused by name, so a KEYED frame is never misread as `[x][fields]`
   (`dc_enc1783_keyed_ingest` F).
2. ~~**So the decoder is not in the browser module.**~~ **RETIRED by ENC-1784**: `ingestFrame`
   and `ingestRegion` now call it, so wasm-ld extracts `KeyedRecords.cpp.o` (19 functions in the
   census; 85 of 197 TUs). `validate-node.mjs` drives the merge on the shipped module.
3. **A COMPACT INT64 key wraps instead of failing** when `base + n * step` leaves int64: treaty
   pins two's-complement arithmetic and makes such a value unrepresentable rather than an
   error, so the producer must not emit it. Categorical `labels` are parsed and held, unused.

**The bytes are pinned here, for ENC-1781 (embassy) to pack**, in `StreamSchema.hpp`'s header
comment: per record, packed little-endian with no padding — each key in `keys` order (FULL
INT64 → int64, FULL FLOAT64 → binary64, COMPACT → int32 step count), each field in `fields`
order (binary32), then a **watermark as int64**. The watermark's width, position and
"opaque, compare-only, higher wins" reading are this ticket's choice (treaty left the bytes
to ENC-1781/1783; the krn producer, ENC-1762, owns its unit), recorded for Nick's review.

**Re-check.**
```bash
ctest --test-dir build -R dc_enc1783_keyed_ingest --output-on-failure   # A–F, incl. F's refusal of a source with no `keys`
ctest --test-dir build -R dc_enc1783_compact_fma --output-on-failure    # no FMA, in an -mfma build (its control must fuse)
grep -n 'KEYED layout' core/src/manifest/ManifestSceneBinding.cpp        # the no-`keys` refusal
source ~/emsdk/emsdk_env.sh && bash packages/dc-wasm/scripts/wasm-census.sh dc::decodeKeyedRecords   # PRESENT since ENC-1784
```

**Working around it.** For (3), the producer keeps `base + n * step` inside int64.

**Ticket.** None for (3) (treaty's choice). ENC-1784 retired (1) and (2).

**Verified at** the ENC-1784 branch (base `0ca5acb`), 2026-12-01 — the ctest and grep re-checks
as shown; the census line after the wasm rebuild. (Items 1 and 2 were verified absent at the
ENC-1783 branch, base `5aa4ec1`.)

---

## DC-L-1756 — The browser wasm is -O3 now, so it no longer declares its wasm features, carries no runtime assertions, and a C++ exception escaping to JS has no message 🟡

**Claim.** Until ENC-1756 `build-wasm.sh` passed no `-O` flag, so every committed
`dc_engine_host` was compiled **and linked** at -O0. It now passes `-O3` (the constant
`OPT_LEVEL`) on both, and changes nothing else: not `CMAKE_BUILD_TYPE` (Release would add
`-DNDEBUG` and turn RapidJSON's asserts off), and no `-s` setting or wasm feature flag.
`core/CMakeLists.txt` is untouched, and the `build.ninja` link line is the old one with `-O3` in
front. What that buys, measured:

| | before (`bc1d70c`, -O0) | after (`bcbef0b`, -O3) |
|---|---:|---:|
| `dc_engine_host.wasm` | 6,932,613 B (gzip -9: 2,126,375) | **1,754,495 B** (gzip -9: 564,596) |
| `dc_engine_host.js` | 276,591 B (gzip -9: 61,201) | **119,381 B** (gzip -9: 27,821) |
| e2e `loadManifest`, the shipped export from JS, cold median: real-candle / real-heavy | 789 / 1,148 µs | **80.5 / 111 µs** |
| in-engine load (parse+validate+compile+scene): real-candle / real-heavy | 616 / 1,047 µs | 42 / 66 µs |
| `ingestColumns` 1 row onto 1,000: real-candle / real-heavy | 23.6 / 57.2 ms | **1.06 / 2.45 ms** |
| `new DcEngineHost()` (Node, one call, pre-ENC-1796 tree) | ~92 ms | ~0.5 ms |
| Chrome 158, one page load: instantiate / `new DcEngineHost()` / first `loadManifest` / 40-row ingest | 47.7 / 111.6 / 126.2 / 37.6 ms | 18.0 / 1.1 / 18.8 / 4.2 ms |

The before column is main's committed artifact, which a -O0 rebuild of `bc1d70c` reproduces byte
for byte. Timings come from ENC-1724's harness
(`specs/2026-11-30-manifest-view-plan/enc-1724/` in the workspace), run as `run-1756.sh`: it
differs from `run.sh` only in taking the optimisation flag for the "as shipped" configure (so its
own byte-identity `cmp` still holds, and it passed both runs), compiling the bench TU at that
flag too (RapidJSON is header code instantiated in the TU, so an -O0 harness over an -O3 library
measured parse 67 µs and ingest 9.0 ms, a mix nobody ships), patching the two realistic manifests
for SPEC D5's mandatory fit (one `fit.lifetime@1` replacing `yp`'s `domainFrom`), and timing only
those two. Node 24.19, pinned to one core of a Ryzen 7 5800XT, on a **shared box**: load average
3–10 during the before run, ~4 during the after run, so read the ratios, not the third digit.
Two cross-checks agree: the after run's separate all-`-O3` column gives the same ingest
(1,064 vs 1,059 µs), and the after e2e repeated at 78.6 µs. ENC-1724 measured 24 µs in-engine at
-O3 on `9ab52f3`; it is ~42 µs now because ENC-1697 to ENC-1796 added work to the load. Of the
80.5 µs e2e, about 39 µs is JS/Embind marshalling around the engine call.

**-O3 was chosen, not assumed.** The same source built at -O2, -O3 and -Os, then five
interleaved rounds of ENC-1724's bench (pre-ENC-1796 tree): -O2 and -O3 ran at the same speed
(real-candle load 75.9 vs 76.6 µs, 1-row ingest 1.94 vs 1.99 ms, medians), and -O3 was 53 KB
smaller (1,743,686 vs 1,796,654 B). -Os was 10% smaller again (1,566,464 B) but loaded 70% slower
(128 µs) and ingested 15% slower (2.29 ms). In Chrome all three render the identical framebuffer.

What an optimised link changes, besides speed and size. Each of these follows from `-O3` alone:

1. **The module no longer declares its wasm features.** The optimised link strips the
   `target_features` custom section, so "what features does it use" can no longer be read off the
   artifact. It is checked by **validation** instead. The -O0 module declared exactly eight:
   mutable-globals, nontrapping-float-to-int, bulk-memory, sign-ext, reference-types, multivalue,
   bulk-memory-opt, call-indirect-overlong. The -O3 module validates under exactly that set, and an
   MVP-only validation rejects it (the control). It has no SIMD, atomics, shared memory, exception-
   handling, tail-call or GC instruction, and its memory is `(memory 260 32768)`, not shared. The
   independent review (ENC-1756) dropped the eight one at a time: the module now *needs* only
   nontrapping-fptoint, sign-ext and bulk-memory(-opt), so the requirement shrank, it did not grow.
   The JS glue has no `SharedArrayBuffer`, `Atomics` or `crossOriginIsolated`, so nothing needs
   cross-origin isolation, before or after.
2. **emcc turns `ASSERTIONS` off at -O1 and above** (`tools/link.py`: `if settings.OPT_LEVEL >= 1:
   default_setting('ASSERTIONS', 0)`), and with it the stack-overflow check (`checkStackCookie`:
   6 references before, 0 after), `EXCEPTION_STACK_TRACES` and the descriptive `abort()` messages.
   A stack overflow is now undetected memory corruption, not an abort.
3. **A C++ exception that escapes into JS is no longer an `Error`.** The -O0 glue declared
   `class EmscriptenEH extends Error` and filled in the message via `getExceptionMessage`; the -O3
   glue has `class EmscriptenEH{}` and no `getExceptionMessage`. So `(e as Error).message` on a
   thrown C++ exception (an escaped `std::runtime_error`, say) reads `undefined`. Exceptions caught
   inside C++, which is every designed path (`loadManifest`/`ingestColumns` return `{ok, error}`),
   are unaffected.
4. **Import names are minified**, which is what removed §C7's `encode` false positive.
5. **`wasm-census.sh` had to change.** Any name-bearing relink perturbs the -O3 output, so it now
   gates on a map-only relink, byte for byte (DC-L-1112's ENC-1756 restamp).

Browser behaviour did not change in what was measured: in Chrome 158.0.8127.36, headless with
`--enable-unsafe-webgpu --enable-features=Vulkan --ignore-gpu-blocklist --use-angle=vulkan`, on
the NVIDIA Ampere GPU (`adapter.info`: vendor `nvidia`, architecture `ampere`,
`isFallbackAdapter: false`), the -O0 and -O3 modules both `loadManifest` a candle+line manifest,
ingest 40 candles and render 2 draw calls through WebGPU, and the two **framebuffers are
SHA-256-identical** (`1600cdb6…`). Control: 39 candles hash differently (`bb3f2fa6…`), so the hash
does see the scene. Firefox was not tested (out of scope by Nick's call, 2026-12-01). The build is
byte-reproducible across checkout paths: a clone at a second path, and the reviewer's at a third
of a different length, produced the committed sha256 `6c3c4d45…` / js `cef8b93f…`.

**Re-check.**
```bash
grep -E '^ *(FLAGS|LINK_FLAGS) =' build-wasm/build.ninja | grep -vc -- '-O3'     # 0: every line carries -O3
grep -E '^ *FLAGS =' build-wasm/build.ninja | grep -c NDEBUG                      # 0: asserts stay on
B=~/emsdk/upstream/bin; W=packages/dc-wasm/wasm/dc_engine_host.wasm
$B/wasm-opt $W --mvp-features --enable-mutable-globals --enable-nontrapping-float-to-int \
  --enable-bulk-memory --enable-sign-ext --enable-reference-types --enable-multivalue \
  --enable-bulk-memory-opt --enable-call-indirect-overlong -o /dev/null && echo VALID   # VALID
$B/wasm-opt $W --mvp-features -o /dev/null 2>/dev/null || echo REJECTED                   # REJECTED (the control)
grep -c 'class EmscriptenEH{}' packages/dc-wasm/wasm/dc_engine_host.js                   # 1 (2 and 3 above)
```

**Working around it.** For (2) and (3), a debug build is one line: set `OPT_LEVEL="-O0"` in
`build-wasm.sh` locally and rebuild (never commit it; `pnpm test`'s sections test fails on an -O0
module, which is the guard). To catch an escaped C++ exception's text in production, catch it in
C++ at the binding and return it as `{ok:false, error}`, which is the pattern every manifest
method already follows.

**Ticket.** None: (1)–(4) are the known price of an optimised build, recorded so nobody reads
them as regressions. Re-enabling `-sASSERTIONS` or `-sSTACK_OVERFLOW_CHECK` in the shipped
module would be a separate decision (it adds a setting, so it is outside ENC-1756's
"optimisation level only").

**Verified at** `bcbef0b` (ENC-1756 merged with ENC-1796 `bc1d70c`), 2026-12-01: every re-check
above as shown, plus `pnpm test` 520/520 and `validate-node.mjs` PASS.

---

## DC-L-1112 — The browser wasm contains 66 of the core's 178 translation units, and 16 whole subsystems are not in it at all 🔴

> **Restamped by ENC-1756 (2026-12-01): the module is linked at `-O3`, and the census
> mechanism below changed with it.** At `-O3` a `--profiling-funcs` (or `--emit-symbol-map`)
> relink no longer equals the shipped module: every section keeps its size but CODE, TYPE,
> IMPORT, EXPORT, FUNCTION and ELEM change bytes, so the probe could never pass its own gate.
> `wasm-census.sh` now relinks with only `-Wl,--Map` and `-Wl,--why-extract`, requires the
> probe to equal the artifact **byte for byte, with no strip**, and reads demangled function
> names from the link map's CODE section. So PRESENT now means *linked*, i.e. emitted by wasm-ld
> after `--gc-sections` and before wasm-opt. wasm-opt then inlines, merges identical functions and
> drops what became unreachable. Of 2,502 unique link-map names, 1,713 survive as their own
> function in a `--profiling-funcs` build (`dc::EncodePass::compileInto` is inlined, for one), so a
> PRESENT function's code may live on in its callers, or as an identical twin, or not at all.
> ABSENT is unchanged: wasm-opt adds no code. At `bcbef0b` (ENC-1756 merged with ENC-1796): `ok probe module == committed artifact,
> byte for byte (sha256 6c3c4d457cd74f11…)`, **84 of 196** extracted, the same 16 zero-code
> subsystems, EncodePass/LinearScale PRESENT, serializeScene/Recipe ABSENT. The gate was seen
> to fail: with the -O0 artifact put back in place it exits **2**. The `--profiling-funcs`
> wording further down is the ENC-1112 mechanism, kept as history.
>
> **Restamped by ENC-1881 (2026-12-02):** `pickInstanceIndex` and `pickRowId` bring the surface to
> **46 methods**; the census still reads **87 of 199** members extracted, probe == committed artifact
> byte for byte (sha256 `ad7c13bd…`), the zero-code subsystem list unchanged.
>
> **Restamped by ENC-1795 (2026-12-01):** `setPlayInput` and `playState` bring the surface to
> **44 methods**; the census reads **87 of 199** members extracted (`PlayFrames.cpp` added), probe
> == committed artifact byte for byte (sha256 `c3519616…`), the zero-code subsystem list unchanged.
>
> **Restamped by ENC-1718 (2026-11-30):** `takeRegionRequests` and `ingestRegion` bring the
> surface to **40 methods**, and the census to **83 of 195** members extracted
> (`wasm-census.sh takeRegionRequests ingestRegion discoverStep` gives PRESENT x3; the three
> `Discover*` TUs are in). The zero-code subsystem list is unchanged.
>
> **Restamped by ENC-1695 (2026-11-30):** `registerStreamSchema` and `ingestFrame` bring the
> surface to **31 methods**, and the census to **73 of 185** members extracted
> (`wasm-census.sh dc::parseStreamSchema ManifestSceneBinding::ingestFrame` gives PRESENT / PRESENT).
> The zero-code subsystem list is unchanged.
>
> **Restamped by ENC-1693 (2026-11-30): the manifest layer is now IN the module.**
> `manifestCatalogue` / `loadManifest` / `ingestColumns` (29 methods now, the 26 below plus those
> three) reach `manifest/`, `manifest/instructions/`, `encode/`, `data/`, `scale/` and
> `transform/transforms/`, so the census is now **64 of 176** `libdc.a` members extracted and
> **16** zero-code subsystems: `anim/`, `binding/`, `debug/`, `drawing/`, `export/`, `geo/`,
> `geometry/`, `interaction/`, `layout/`, `measure/`, `minimap/`, `recipe/` (20 TUs — every recipe
> is still absent), `selection/`, `session/`, `style/`, `viewport/`. `dc::EncodePass`,
> `dc::markSpecOf`, `dc::LinearScale` and `dc::TableStore` are now **PRESENT**; `Recipe`,
> `serializeScene`, `serializeChartState` and `DChartFileIO` are still **ABSENT**. So the render-
> correctness SPEC §5 **Q1** consequence below ("D2/D4 hold on nothing a browser user sees") no
> longer holds for a manifest-path view — it still holds for every recipe. The cost was
> **+2,403,842 B** of `.wasm` (3,034,126 → 5,437,968), nineteen times this entry's EncodePass floor;
> **DC-L-1693** says why. One new `strings` trap with it: `LinearScale` is now a literal —
> `N2dc11LinearScaleE`, the RTTI name of a linked polymorphic class — so a `strings` hit no longer
> even means "bound" (`dc_engine_host.sections.test.ts` pins it). Everything below the re-check stamp is the ENC-1112 measurement at
> `d66e500` and is kept as history (§H device 4); the re-check's expected output is updated.

**Claim (ENC-1112, at `d66e500`).** `packages/dc-wasm/wasm/dc_engine_host.wasm` — the artifact `customer-layer` ships —
contains **16 of `libdc.a`'s 148 translation units**. **Twenty-two of the 32**
`core/src/` subsystem directories that hold archive members contribute **zero functions**:
`recipe/` (20 TUs), `transform/transforms/` (17), `data/` (16), `interaction/` (13),
`viewport/` (8), `anim/` and `layout/` (5 each), `math/`, `scale/`, `session/` and `drawing/`
(4 each), `export/` and `manifest/` (3 each), `encode/`, `debug/`, `selection/` and `style/`
(2 each), `binding/`, `geo/`, `geometry/`, `measure/` and `minimap/` (1 each). Measured, not
inferred — see the gate below.

The browser surface is **26 methods on one Embind class**, enumerated from the running module:

```
applyControl applyDataBatch backend bufferCount bufferSize dispose drawItemCount framebuffer
framebufferHeight framebufferWidth geometryCount getBufferBytes getSceneDocument layerCount
listResources loadFont measureText paneCount pick render renderMessage selfTestCompute
setTextGeometry setTextGeometryX setTexturePixels stats
```

**ENC-995's premise was right and its diagnosis was one step off.** A substantive `EncodePass`
change produced a byte-identical rebuild. The reason is **not** that the encode pass is excluded
from the link — `target_link_libraries(dc_engine_host PRIVATE dc)` puts the whole archive on the
link line, and `EncodePass.cpp.o` is a member of it, carrying all five `dc::EncodePass`
symbols (`compile`, `compileInto`, the ctor, the dtor and move-assign).
It is that **wasm-ld never extracts the member**, because nothing in the link's own sources
(`core/wasm/dc_engine_host.cpp` + the 17 `core/src/gpu/*.cpp` objects) names anything in it. So
editing it cannot move a byte. **That matters because the two have different remedies**, which is
what ENC-1112 was asked to settle: this is the *reachability* case, so the fix is a reference
from the module (one `.function(…)` + an adapter, ENC-984's recipe), **not** a CMake change.

**Two levels of removal, in this order.** Both have to be reasoned about separately:

1. **Archive extraction** (before any optimisation). 132 of the 148 members are never pulled in.
2. **`--gc-sections`**, which runs *after*. Within the 16 extracted members roughly half the
   functions are still dropped — `SceneExport.cpp.o` lands **10** of its 652, and
   `ComputeWgsl.cpp.o`/`ExprWgsl.cpp.o` are extracted and then collected **entirely**, 0
   functions each. *Extraction is necessary, not sufficient*: judge by the link map, never by the
   extraction list.

**What IS in it**, by functions emitted (link map):

| TU | fns | TU | fns |
|---|---:|---|---:|
| `commands/CommandProcessor` | 633 | `metadata/AnnotationStore` | 86 |
| `document/SceneDocument` | 548 | `render/BackendRegistry` | 84 |
| `scene/Scene` | 476 | `pipelines/PipelineCatalog` | 83 |
| `ingest/IngestProcessor` | 274 | `render/BarSizing` | 44 |
| `text/GlyphAtlas` | 220 | `document/SceneExport` | 10 |
| `render/CpuBufferStore` | 199 | `transform/CustomCompute` | 1 |
| `scene/ResourceRegistry` | 149 | `transform/ComputeWgsl` | 0 |
| `event/EventBus` | 87 | `transform/ExprWgsl` | 0 |

plus **17 of the 19** `core/src/gpu/*.cpp` TUs, which are **not** `libdc.a` members — `core/CMakeLists.txt`
filters them out of the `dc` glob and compiles them straight into `dc_engine_host` (all but
`DawnWindowContext.cpp`, native-windowed only, and `placeholder.cpp`), so they are
whole-object-linked and the renderer *is* there — `DawnDevice` contributes 2016 names,
`DawnSceneRenderer` 39, and every Dawn backend class is present (13 of them, picking included).

**The five ENC-950 named, settled.** ENC-950 found these implemented and none bound. Binding is
not the only question — reachability is:

| symbol | TU | in the shipped wasm |
|---|---|---|
| `dc::serializeSceneDocument` | `document/SceneDocument` | **yes** (ENC-984 reaches it via `getSceneDocument`) |
| `dc::sceneToDocument` | `document/SceneExport` | **yes** |
| `dc::serializeScene` | `session/SceneSerializer` | no — member not extracted |
| `dc::deserializeScene` | `session/SceneSerializer` | no — member not extracted |
| `dc::serializeChartState` | `session/ChartState` | no — member not extracted |
| `dc::DChartFileIO::{serialize,deserialize,save,load}` | `export/DChartFile` | no — member not extracted |
| `dc::EncodePass::{compile,compileInto}` | `encode/EncodePass` | no — member not extracted |

**What it costs to reach one** — measured by forcing a single GC root onto the real link and
re-reading the CODE section (`-Wl,--export=<mangled>`, no source edit), against a baseline CODE
of 2,896,051 bytes:

| forced root | CODE growth | libdc TUs pulled in |
|---|---:|---|
| `dc::CandleRecipe::build` | +32,004 B | +1 |
| `serializeScene` + `serializeChartState` + `DChartFileIO::serialize` | +58,715 B | +3 |
| `dc::EncodePass::compile` | +125,046 B | +4 (`EncodePass`, `Encoding`, `RowIdentity`, `TableStore`) |

That is the *floor* for a binding, and it is the number ENC-984's "+209 KB for one function" was
the first instance of. Budget it; do not read it as unrelated churn.

**Consequences worth stating plainly.**

- The `EncodePass` decisions in
  `specs/2026-09-14-dynacharting-render-correctness/SPEC.md` **D2** (`lineAA@1` as the default
  line pipeline, driven from `markSpecOf`'s default argument) and **D4** (arc chords at
  `segmentsPerTurn = 72`) hold on the native path and on **nothing a browser user sees**.
  `dc::markSpecOf` and `dc::arcSegmentsFor` are both absent. That is SPEC §5 **Q1**, now
  measured rather than suspected.
- `scale/` is absent in full, so **no `dc::LinearScale` runs in the browser**; the browser's
  scale, plot box and axis maths are the TypeScript reimplementations in
  `packages/dc-wasm/src/chart/{scale,plotbox,axis}.ts`. A C++ test of a scale is not a test of
  what the browser computes.
- DC-L08's third proof of unreachability ("dead-stripped from the shipped wasm") is confirmed by
  a stronger instrument: every `transform/transforms/` and `layout/` TU is among the 132 never
  extracted.
- Nothing above is specific to `EncodePass`. **Before binding anything, run the census** — that
  is the whole point of ENC-1112's AC for ENC-949/985/986/987/988/990.

**Re-check.**
```bash
source ~/emsdk/emsdk_env.sh
bash packages/dc-wasm/scripts/build-wasm.sh                     # expect: no diff under packages/dc-wasm/wasm/
bash packages/dc-wasm/scripts/wasm-census.sh \
     dc::EncodePass dc::markSpecOf Recipe dc::LinearScale dc::TableStore \
     dc::serializeScene dc::serializeChartState dc::DChartFileIO \
     dc::serializeSceneDocument dc::sceneToDocument
#  -> since ENC-1711: 178 total, 66 extracted (ENC-1693: 176, 64); 16 zero-code subsystems; EncodePass, markSpecOf,
#     LinearScale, TableStore, serializeSceneDocument, sceneToDocument PRESENT; Recipe,
#     serializeScene, serializeChartState, DChartFileIO ABSENT; exit 1 (an ABSENT answer, not a failure)
#  (at d66e500, ENC-1112: 148 total, 16 extracted; 22 zero-code subsystems; first eight ABSENT)
```
`wasm-census.sh` relinks the **same** link command (read out of `build-wasm/build.ninja`, so it cannot drift
from `core/CMakeLists.txt`) with `--profiling-funcs`, and then **proves that is all it did**: it
strips the added `name` section back off and refuses to report unless the bytes equal the
committed artifact. Observed at the stamp below:
`ok probe module == committed artifact after stripping 'name' (sha256 d7bbf1fce8660b9d…)`.
Without that gate the census would describe a module nobody ships.

**The gate has been seen to fail, which is the only reason to trust it.** Flip one byte of the
committed artifact and the script refuses with exit **2**, naming both hashes:
```bash
W=packages/dc-wasm/wasm/dc_engine_host.wasm; B=$(sha256sum "$W" | cut -d' ' -f1)
printf '\xff' | dd of="$W" bs=1 seek=$(( $(stat -c%s "$W") - 1 )) count=1 conv=notrunc status=none
[ "$B" != "$(sha256sum "$W" | cut -d' ' -f1)" ] || echo 'MUTATION DID NOT APPLY — control invalid'
bash packages/dc-wasm/scripts/wasm-census.sh dc::EncodePass; echo "exit=$?"   # CANNOT RUN, exit 2
git checkout -- "$W"
```
Flip the **first** byte instead and the control is vacuous: a wasm file begins `\0asm`, so
writing `\x00` at offset 0 changes nothing, the sha256 does not move, and the script reports a
clean census that looks exactly like the gate passing. That attempt was made first here. Assert
the mutation applied.

Toolchain-free partial checks — the causal condition and the premise, not the artifact:
```bash
grep -rn 'EncodePass' core/wasm/dc_engine_host.cpp core/src/gpu/   # 0 hits -> nothing can reach it
grep -rl 'DawnSceneRenderer' core/wasm/dc_engine_host.cpp core/src/gpu/ | wc -l   # 4 — positive control
pnpm test   # incl. packages/dc-wasm/wasm/dc_engine_host.sections.test.ts (4 assertions)
```
That test needs no toolchain and pins what the census *rests on*: the committed module has no
`name` custom section, so it has no symbol table, so `strings` can only report literals. Two of
its four assertions fail if a `-g`/`--profiling-funcs` build is ever committed — demonstrated by
swapping this entry's own name-bearing probe build in (`expected [ 'name', 'target_features' ]
to not include 'name'`). Its fourth assertion passed even against that build, because
`EncodePass`, `markSpecOf`, `treemap`, `LinearScale` and `DChartFileIO` are absent from the
*code*, not merely from the literals.

**Ticket.** ENC-1112 is the measurement and stops here, by its own terms. Exposing any of the
above is its own ticket (ENC-987/988/990 for recipes, ENC-949/986 for session state), and each
one is now a known quantity rather than a discovery.

**Verified at** `d66e500`, 2026-10-03 — `build-wasm.sh` rebuilt the committed artifact
byte-identically (`sha256 d7bbf1fc…`, `git diff --stat -- packages/dc-wasm/wasm/` empty); the
name-stripped `--profiling-funcs` relink equals it byte-for-byte; `llvm-nm` reports 8,760 defined
functions and 0 matching `EncodePass`, `markSpecOf`, `Recipe`, `Manifest`, `TableStore` or
`LinearScale`; the 26-method surface was enumerated by loading the committed module under node;
`node packages/dc-wasm/scripts/validate-node.mjs` PASS; default `ctest --test-dir build`
197/197 with `dc_gpu`, `dc_json_host` and the headless servers excluded at configure time
(DC-L01).
**Restamped** on the ENC-1693 branch (base `2316a52`), 2026-11-30 — before any source edit,
`build-wasm.sh` rebuilt `2316a52`'s artifact byte-identically (`sha256 b1c368e2…`, 3,034,126 B;
census 8,935 functions, 16 of 175 extracted). After ENC-1693 the committed artifact is
`sha256 0c0f073b…`, 5,437,968 B; the census gate printed `ok probe module == committed artifact`;
the re-check above returned exactly the PRESENT/ABSENT split it now states, 16,972 functions,
64 of 176 extracted; `validate-node.mjs` PASS.
**Restamped** on the ENC-1711 branch (base `9ab52f3`), 2026-11-30 — `layout.pane@1` added two
archive members (`LayoutBox.cpp`, `instructions/LayoutPane.cpp`), both extracted: the artifact is
`sha256 c3209ca4…`, 5,483,691 B (+45,723); the re-check above returned the same PRESENT/ABSENT
split, 17,049 functions, **66 of 178** extracted, the same 16 zero-code subsystems (`core/src/layout/`
is the unrelated legacy layout subsystem, still zero); `validate-node.mjs` PASS.
**Restamped** on the ENC-1696 branch (merged with `main` at `c127091`), 2026-11-30 — the axis
units (`AxisV1.cpp`, `AxisX.cpp`, `AxisY.cpp`) and `Guide.cpp` are new archive members and all
are extracted: the artifact is `sha256 0cf22a39…`, 6,421,260 B; **80 of 192** extracted, 19,690
defined functions, the same 16 zero-code subsystems (`recipe/` still 20 TUs, zero: `AxisRecipe`
is **not** what draws a manifest axis); the host now has **37** methods (ENC-1696 adds `setPixelRatio` and `guideWarnings`;
`getRenderBufferBytes` is ENC-1698's, which this ticket reuses). `dc::detail::registerAxisXV1`/`registerAxisYV1`,
`ManifestSceneBinding::refreshGuides`, `computeNiceTicks64`, `computeNiceTimeTicks` and
`TimeScale::ticks` PRESENT; `validate-node.mjs` PASS.
**Restamped** under ENC-1680, 2026-11-30 at `6d03295` + that branch, which rebuilds the artifact
with a buffer-delete hook in `DcEngineHost` (2,986,694 → 3,034,126 bytes; a `std::function`, its lambda and
the in-frame snapshot/rollback): `wasm-census.sh` still reports **148 total, 16 extracted**, the probe relink equals the new
artifact after stripping `name`, and 8,935 defined functions. The TU set is unchanged.

---


# §C — Corrections

Beliefs that were held confidently and were wrong. They are here because each one cost real
time, and because a reader who half-remembers the wrong version needs to find the correction.

### C0 — ENC-558 fixed the stale-GPU-buffer cache in every Dawn backend except `textSDF@1`

ENC-558 (and ENC-569 for `line2d@1`) taught the Dawn backends to remember the `CpuBufferStore`
**version** each cached GPU instance buffer was built from, and to re-gather when it moves —
which is what lets a streaming series keep animating past the first frame. Six backends carry
the comment; `DawnTextSdfBackend` did not. Its `ensureGeoBuffers` was keyed on `geometryId`
alone and returned the first upload forever, glyph **count** included.

Nothing noticed for four months because **nothing had ever re-laid out text**. The browser's
only text caller was a one-shot demo; the C++ recipes that build axis labels are unbound in the
WASM module (`strings dc_engine_host.wasm | grep -ci recipe` → `0`). A cache that is only ever
written once cannot be observed to be stale.

ENC-1253 was the first caller to re-lay out a label — an axis whose numbers track a measured
domain — and the symptom was a chart whose gridlines moved while its numbers did not: the plan
said `$410 … $418` with three time labels, and the canvas showed `$414 … $418` with two, from
several seconds earlier. The fix is the ENC-558 pattern, ported verbatim
(`core/src/gpu/DawnTextSdfBackend.cpp` `buildGeoBuffers` + the version check in
`ensureGeoBuffers`), and it is in the committed wasm.

Re-check: `grep -c 'vtxVersion' core/include/dc/gpu/DawnTextSdfBackend.hpp` → `1` (it was `0`),
and `grep -l 'vtxVersion' core/include/dc/gpu/Dawn*.hpp | wc -l` → `9`, i.e. every geometry
backend now carries it.

The general lesson is the one this file keeps relearning: **a capability with one caller is a
capability with no coverage.** DC-L08 and §1.2 of the chart-quality SPEC are the same shape, and
in-engine text was in it — "unused, not unbuilt" (ENC-1260) turned out to also mean "unused, and
broken in a way only use could reveal".

### C1 — `AxisRecipe::enableAALines` does not antialias anything

It **adds a second, shorter set of tick marks** hugging the axis (slots 16-21) alongside the
base ticks, which are created unconditionally. Turning it on **doubles the ticks**; it does not
smooth them. Since ENC-993 both sets bind the *same* `lineAA@1` pipeline
(`core/src/recipe/AxisRecipe.cpp:72` and `:114`/`:129`), which settles the question — a flag
cannot be "the AA switch" when what it gates and what it sits beside render identically.

This misreading was the stated premise of ENC-993's own ticket. The correction is now recorded
in both the header and the source: `core/include/dc/recipe/AxisRecipe.hpp:35-38`,
`core/src/recipe/AxisRecipe.cpp:97-101`. Re-check: `sed -n '95,101p' core/src/recipe/AxisRecipe.cpp`.

### C2 — `lineAA@1` is the default line pipeline; `line2d@1` is the opt-out

Since ENC-993 (`6a6f3d4`) a line mark gets `lineAA@1` unless it explicitly asks otherwise
(`core/src/encode/EncodePass.cpp:44-60`; the default parameter is `LineStyle::LineAA` at
`core/include/dc/encode/EncodePass.hpp:140`). There is **no MSAA anywhere in the renderer** —
every target is `sampleCount = 1` — so lineAA's shader coverage is the only antialiasing the
engine has, and it is the only line pipeline that honours `lineWidth` and the dash pattern.

Opt back out by pinning `"pipeline": "line2d@1"` on the mark (inference reads both directions —
`applyV0Mark` in `core/src/manifest/instructions/MarkV0.cpp` since ENC-1691, which moved it out of
`Manifest.cpp`; re-derive the line, do not quote it) or passing `LineStyle::Line2d`. `CrosshairRecipe` and
`DebugOverlay` are deliberate holdouts. Reach for it only when you want a raw 1px hairline.

### C3 — A `pick()` of 0 under node means "no WebGPU", not "picking is unwired"

The retired workspace entry diagnosed a zero pick result as `renderPick`/`DawnPickBackend` not
being triggered. That was wrong on both counts: `pick` *does* call `renderPick`
(`core/wasm/dc_engine_host.cpp:433`) and `DawnPickBackend` *is* registered
(`core/src/gpu/DawnSceneRenderer.cpp:160`). The zero came from `ensureRenderer()` failing under
node, which has no `navigator.gpu`. See DC-L07.

### C5 — "the high lands near the framebuffer top" — a test file asserted the opposite of DC-L05

`core/tests/d14_6_dawn_candle.cpp`'s **file header** said that with an identity transform "the
HIGH (large y) lands near framebuffer TOP and the LOW near framebuffer BOTTOM". Its own inline
comment forty lines later said the true thing — low near the top, high near the bottom — and
**DC-L05 is the general statement of it**: every Dawn backend negates clip y while the readback
is top-down, so the raw framebuffer is vertically MIRRORED relative to what a user sees.

Nothing caught the contradiction because the test's assertions are up/down **symmetric**: it
probes for a lit wick pixel above *and* below the body, in the same colour, so an upside-down
frame satisfies every one of them. That is DC-L05's own warning ("silent on any vertically
symmetric scene") reproduced inside a test whose subject is exactly that orientation.

Measured under ENC-1249 on lavapipe: an authored clip y of `+0.80` reads back at row **230** of
256 (the bottom) and lands at row **26** (the top) only after the flip
`EngineHost.blitFramebuffer` applies. The header was corrected in the same commit. Re-check:
```bash
bash scripts/tier0.sh          # B1/B2 spans hold on the presented raster and fail on --invert-render
```

**The general lesson, and it is the reason ENC-1249 exists:** a pixel assertion has to name
*which raster* it is about. Asserting on the raw readback would have enshrined the mirror in the
quality standard and "proved" that a rising series falls.

### C4 — `CHART_AUTHORING.md` §8/§9 used to promise GPU gradient fills that do not render

Until ENC-991, §8 ("Apply a gradient to any DrawItem… this creates gradient area charts") and
§9 ("Dashboard panels — `instancedRect@1` with `cornerRadius` and gradient fills") described
behaviour that does not exist on the GPU path — see DC-L04. Anyone following the guide would
have authored a chart that silently rendered flat. Both passages were corrected in the same PR
as this file, and now point at DC-L04 and at the `triGradient@1` workaround.

Worth noting as a pattern: the authoring guide and the limitations log had drifted into
contradicting each other, and the guide was the one people read.

### C6 — "`price-line-area` fills on the wrong side of the line" — it does not; the still is upside down

`specs/2026-09-19-chart-quality-bar/SPEC.md` §1.1 scored `price-line-area` a **tier-0 (Truthful)
failure** — *"the area is filled on the wrong side of the line. The dark silhouette is the price
series; the green mass is everything above it"* — and §5 Q6 promoted that to a locked open
question. It was wrong. The green mass **is** the fill and the dark region **is** the complement;
the frame is vertically **mirrored**, because every committed still was captured at `537c995`
(2026-06-11) and the `EngineHost` blit flip landed at `d6b5acd` (2026-06-21), ten days later.

The engine was never at fault. `instruction.json` puts the baseline in `y0` and the streamed
value in `y1`, `instancedRect@1` mixes `y0..y1`, and the baked `sy` is positive — all three of
which §5 Q1 checked and found correct. **Q1's error was comparing a 2026-06 artifact against
2026-09 source** and concluding the mirror had been ruled out. The fix it verified was real; it
just postdated the picture.

Why nobody caught it for three months: **a mirrored random walk is still a random walk.** The
only numbers in the frame are a hand-typed DOM overlay (SPEC §1.3), so they flip with the image
and agree with it either way. There is no feature of the picture that contradicts the mirror —
which is exactly DC-L05's "silent on any vertically symmetric scene" one level up, at the level
of a whole chart instead of a single mark. Orientation had to be measured against the data the
capture replayed, and the measurement is decisive because the two hypotheses differ in **sign**:
`view.json`'s `sy = 0.121428571` over `H = 600` predicts **-36.43 px/$** upright and
**+36.43 px/$** mirrored, and the fill boundary fits **+36.40 px/$** at `r = +0.9895`.

Re-check — **as of ENC-1288 the gallery has been recaptured**, so the live still is upright and
the historical claim is checked against the archived file (this is the ENC-1310/ENC-1311 rule:
a correction's re-check must assert the correction, not the defect):

```bash
# the 2026-06-11 still the SPEC actually read — still MIRRORED, which is the correction's premise
d=$(mktemp -d); git show 537c995:apps/showcase/stills/price-line-area.png > "$d/old.png"
python3 apps/showcase/tools/still-orientation.py price-line-area --still "$d/old.png"
# -> VERDICT : MIRRORED  (exit 1; +36.40 px/$, r = +0.9895)

# the live still, recaptured at 2c03358 — the fill was never on the wrong side
python3 apps/showcase/tools/still-orientation.py price-line-area
# -> VERDICT : UPRIGHT   (exit 0; -29.24 px/$, r = -1.0000)

bash scripts/tier0.sh                                             # -> case C: the ENGINE fills correctly
```

**The lesson, and it is DC-L09's lesson arriving somewhere new:** a rendered artifact carries the
date of the code that drew it, not the date you look at it. Before reading a bug out of a
committed image, check whether the image predates the fix — `git log -1 -- <image>` against
`git log -1 -S<the fix> -- <source>` is the whole test, and it cost three months here.
See **DC-L15**.

### C7 — `parity_golden.hpp`'s ORIGIN CONVENTION was backwards, and every probe it governs was right

`core/tests/parity_golden.hpp` carried an `ORIGIN CONVENTION` block stating that a clip-space
point maps to readback row `(H-1)/2*(1-y)` — *"higher clip y ⇒ smaller row index (toward the
top)"* — an **upright** raw readback. The true mapping is `row = (1 + clipY)/2 * H`: higher clip
y ⇒ **larger** row index. The two differ in **sign**, so this is decisive, not a matter of
degree. **DC-L05 is the general statement**; this correction is about the four golden suites
that stood on top of it for three months.

**Measured on the real path (ENC-1432).** `core/tests/parity_origin.cpp`, a registered `ctest`
case, through `DawnSceneRenderer` + `DawnDevice::readPixel` on Dawn/Vulkan (lavapipe) in a
`-DDC_FETCH_DAWN=ON` build — the same renderer and the same readback the goldens use. No mock,
no replay, no copied artifact.

| fixture (asymmetric in BOTH axes) | measured | `row=(1+y)/2·H` predicts | `row=(1-y)/2·H` predicts |
|---|---|---|---|
| rect, clip y centroid **+0.65**, 240x160 | row **131.50** | 132.0 | 28.0 |
| rect, clip y centroid **−0.65**, 240x160 | row **27.50** | 28.0 | 132.0 |

The same run re-drove **ENC-717's own fixture at ENC-717's size** — apex-up triangle, apex clip
`y=+0.70`, base `y=−0.70`, 600x400 — and read the base (the wide end) at row **60** and the apex
at row **338**. ENC-717 measured **60** and **338** through the *browser* on the committed wasm.
The C++ and wasm readbacks agree row-for-row, and both contradict the comment. The col centroids
(59.50 / 179.50 for a left rect and a right rect) show clip x is **not** mirrored, so this is a
vertical mirror and not a 180° rotation.

**Why the goldens could not catch it, and why no probe coordinate moved.** The probes were never
written from the comment — they were baked from the real output, so fixture and hardware agreed
and only the prose was wrong. A green parity run was never evidence either way. Three inline
comments in the suites already said the true thing in so many words (*"clip +y -> bottom rows"*
in `parity_conformance`'s `transforms` scene, `parity_extended`'s `indexed-gather`, and
`parity_multipane`'s scenes 1 and 4) while the header said the opposite, one file away. The
withdrawn citation is part of the lesson: the block claimed `d79_dawn_json_host` had *"already
established (and documented)"* the orientation. That file contains **no orientation claim at
all**, and all four of its probes are convention-independent — it was evidence for neither side.

**All 63 probes were re-derived two ways** — by hand geometry, and by measurement with the
readback rows mirrored (`DC_GOLDEN_FLIP_READBACK`). **None moved.** The two methods agreed on 62
of 63, and the disagreement is worth more than the agreement: the hand derivation called
`pipelines/line2d-1px` convention-*independent* — the segment runs through the clip origin, so
"it passes through the centre either way" — and the mirrored run shows it **failing**. The hand
argument treated the mapping as continuous; the raster is not (details in the table below). Where
geometry and measurement disagree, believe the measurement. 22 probes in 8 scenes are
convention-dependent:

| suite | scene | convention-dependent probes |
|---|---|---|
| `parity_conformance` | `transforms/scale+translate` | 1 — (65,62) |
| `parity_conformance` | `pipelines/line2d-1px` | 1 — (48,48), by a **quarter of a pixel**. At an even `H` no pixel row is centred on clip y=0: the origin falls on the row-47/row-48 boundary. The probe's centre (48.5, 48.5) is clip (0.0104, 0.0104); the line `y = x/2` is at 0.0052 there, i.e. row **48.25**, so the 1px line rasterises into row 48 — and the mirror of row 48 is row **47**, which is background. This is the probe the hand derivation got wrong |
| `parity_multipane` | `multipane/per-pane-clear` | 2 |
| `parity_multipane` | `multipane/content+clear` | 4 |
| `parity_multipane` | `multipane/content+clear+border+sep` | 2 |
| `parity_extended` | `texturedQuad/4-corner-texels` | 4 (row mapping ⊕ texture v axis) |
| `parity_extended` | `indexed-gather/instRect-diagonal` | 4 |
| `parity_extended` | `indexed-gather/texQuad-diagonal` | 4 |

**The other 41 test nothing about origin, and that is the sharper half of this correction.** Two
whole families of the parity suite cannot detect an origin flip at all, so no past green from
either was ever evidence about orientation — the same error as the comment itself, one level up.
Both are **measured**, and the pick half needed its own instrument:

- **`parity_text`** — the row-mirror knob does reach it, and all five checks still pass with the
  mutation applied and its banner printed. Its assertions are whole-frame *population counts*,
  which a row permutation leaves identical; convention-blind by construction despite a strongly
  asymmetric glyph run.
- **The entire pick path (10 probes, 4 scenes)** — the row-mirror knob **cannot** reach it:
  `renderPick` answers a point query and never builds a frame, so "pick passes with the knob on"
  would have been a no-op masquerading as evidence. `pickDawn` now mirrors the **query** instead
  (`y -> H-1-y`, the point-query analogue of the refuted convention) and prints its own banner.
  Measured: every probe still returns its expected id.

In the conformance suite only two probes see the convention at all. The reasons for the rest are
vertical symmetry, a probe on the shape's vertical centre line, an x-decided verdict, or a
uniform frame — the full table is in the header block.

**Not all 22 witnesses are equally solid, either.** The robust single-shape witness is
`transforms/scale+translate` (65,62), which clears the wrong answer by **~24 rows** (body at rows
57.6–76.8 measured, 19.2–38.4 under the refuted mapping). `pipelines/line2d-1px` must **not** be
load-bearing: quarter-pixel margin, a 1px unantialiased primitive, and clip (0,0) maps to
continuous row 48.0 under *both* conventions because row `H/2` is the reflection's fixed line —
widen `line2d@1` or give it AA and the probe silently becomes convention-blind.
`texturedQuad/4-corner-texels` pins the **composition** of the row mapping and the texture v
axis, not the row mapping alone (mirror both and all four pass again), so it is not a pure origin
witness. And `indexed-gather/instRect-diagonal` fails in both directions at once — its two
"expect clear" probes go red while its two red probes go clear.

**The symmetric-fixture trap, demonstrated rather than warned about.** The triangle's vertical
*span* is 60..338, and mirroring it gives 61..339 — so the span is ~invariant and
`parity_origin`'s span assertion (`[B3-convention-blind]`) **passes under both conventions**, by
design and in the actual negative-control run. A test that checked only the span would have
measured nothing. What discriminates is *where the wide end is*.

**Three of `parity_origin`'s eight checks survive the mutation, and all three now say so in their
own names** — `[A0-precondition]` (both rects rendered), `[A4-convention-blind]` (clip x is not
mirrored) and `[B3-convention-blind]` (the span). Only `A1`, `A2`, `A3`, `B1` and `B2` are origin
assertions, and exactly those five fail under `--flip-readback`. `A4` was initially unlabelled
while being presented as part of the origin finding; it is a real discriminator, but against a
*different* hypothesis — 180° rotation versus vertical mirror — and being decided purely by x it
can say nothing about origin. An unlabelled assertion that passes under both conventions is how
the original defect survived, so the rule is applied to this entry's own test too.

**`row = (1 + clipY)/2 · H` is an EDGE coordinate, not a pixel-centre index.** The centre of
integer row `r` is at clip `y = (r + 0.5)/H·2 − 1`, so the centre form is
`(1 + clipY)/2 · H − 0.5`. That half-pixel is precisely why the measured centroids read
**131.50 / 27.50** against edge predictions of 132.0 / 28.0 — the agreement is *exact*, and the
±4 px tolerance is absorbing nothing.

**Re-check** — the mutation is permanent and registered, so every run re-demonstrates that these
checks can fail (the ENC-1249 pattern; a check never seen to fail is not a check):
```bash
cmake -B build-dawn -G Ninja -DDC_BUILD_TESTS=ON -DDC_FETCH_DAWN=ON \
  -DFETCHCONTENT_SOURCE_DIR_DAWN=~/dawn-src        # ~55-60 min cold; see DC-L01
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json

./build-dawn/core/dc_parity_origin                  # 8 passed, 0 failed
./build-dawn/core/dc_parity_origin --flip-readback  # 3 passed, 5 failed  (exit 1)

# and the suites, with and without the mutation
ctest --test-dir build-dawn -R 'dc_parity_'         # 9/9: 5 plain + 4 WILL_FAIL controls
DC_GOLDEN_FLIP_READBACK=1 ./build-dawn/core/dc_parity_conformance  # 15 pass, 2 FAIL
DC_GOLDEN_FLIP_READBACK=1 ./build-dawn/core/dc_parity_multipane    #  2 pass, 3 FAIL (8 probes)
DC_GOLDEN_FLIP_READBACK=1 ./build-dawn/core/dc_parity_extended     #  7 pass, 3 FAIL (12 probes)
DC_GOLDEN_FLIP_READBACK=1 ./build-dawn/core/dc_parity_text         #  5 pass, 0 FAIL — blind, by construction

# the pick path needs the QUERY mirrored, not the frame — its own banner, its own result
DC_GOLDEN_FLIP_READBACK=1 ./build-dawn/core/dc_parity_extended 2>&1 | grep -E 'golden-pick|pick/'
#   -> 4 "FALSIFICATION ACTIVE ... probe y mirrored to H-1-y" banners, and all 4
#      pick scenes still PASS: the pick path is convention-blind, measured.

# THE ROW THAT MATTERS: run the whole thing with NO adapter and check nothing goes
# green for nothing. Before ENC-1432's second fix, the four controls passed here.
VK_ICD_FILENAMES=/nonexistent/none.json ctest --test-dir build-dawn -R 'dc_parity_'
#   -> 4/9. The 4 plain probe suites PASS (skipped — graceful-skip contract),
#      dc_parity_origin FAILS (exit 3, CANNOT RUN), and all 4 _flipped controls
#      FAIL with "Required regular expression not found". Not one false green.
ctest --test-dir build-dawn -R 'dc_parity_'          # real adapter -> 9/9 passed
```
Each mirrored frame prints `FALSIFICATION ACTIVE: … readback rows mirrored`, and
`dc_parity_origin` exits **4** if the mutation was requested and did not apply — a no-op mutation
reads exactly like a passing gate.

**This entry's own instrument had the same defect, and that is the most useful thing in it.** An
adversarial re-check of ENC-1432 found that the four `WILL_FAIL` negative controls **passed on a
box with no adapter**, certifying nothing at all. Dawn does *not* fail `init()` when there is no
usable Vulkan ICD — it falls back to its **Null backend**, which accepts every command and draws
nothing. So `renderDawn` never set `skipped`, the suites rendered empty frames and exited
non-zero, and bare `WILL_FAIL` — which asserts only "exited non-zero, for any reason" — turned
that into PASSED. The same mechanism inverted `dc_parity_origin`'s own exit-3 ("CANNOT RUN") and
exit-4 ("mutation did not apply") guards into passes, and the four suites' advertised
graceful-skip never fired either (no adapter gave `2 passed, 15 failed`, not `0 passed, 0 failed,
17 skipped`). **DC-L01's defect, reproduced inside the instrument built to detect it.** Fixed two
ways, because either alone is insufficient:

1. `parity_golden.hpp` treats a `Null` backend as **no adapter** in both `renderDawn` and
   `pickDawn`, restoring the graceful-skip contract; `dc_parity_origin` then exits 3 as designed.
2. The controls pin their **exact expected failure counts** with `PASS_REGULAR_EXPRESSION`
   (e.g. `golden conformance: 15 passed, 2 failed, 0 skipped`) rather than an exit code. A
   regex on the summary line cannot be satisfied by a renderer that never ran.

Measured both ways afterwards — this is the row that matters, and a single green column would
have hidden it:

| `ctest -R dc_parity_` | real adapter (lavapipe) | `VK_ICD_FILENAMES=/nonexistent` |
|---|---|---|
| 4 plain probe suites | **Passed** | Passed *(skipped — contract restored)* |
| `dc_parity_origin` | **Passed** | ***Failed*** *(exit 3, CANNOT RUN)* |
| 4 `_flipped` controls | **Passed** | ***Failed*** *(regex not found)* |
| total | **9/9 passed** | 4/9 — and **not one false green** |

Before the fix that right-hand column read `Passed` for all four controls. **If you add a
`WILL_FAIL` test to this repo, assert what failed, not that something did.**

**Two numbers in this entry were wrong before they were right, both the same way.** The
clip-y negation census was published first as "16 call sites", then "17 sites / 13 files", and is
**21 sites across 14 files** — each wrong figure came from a grep, and each grep missed a
spelling (`-pos2.y`, `-(c.y)`, and with it the whole `instancedPointColor` backend). The fix is
to enumerate the `@vertex` stages, not to pattern-match; the table is in the header block. The
raw-reader census in **DC-L05** was likewise restated from counted figures. A number written down
beside the thing it describes and never re-derived is this file's recurring failure, and it does
not stop being so inside an entry about exactly that.

**The lesson.** A comment is not a measurement, and a fixture baked from real output will agree
with the hardware while disagreeing with every word written above it — silently, forever, because
nothing compares the two. If a test's subject is orientation, the fixture must be asymmetric and
the check must be shown to fail under the opposite hypothesis. Related: **C5** (the same error in
one test's own file header), **C6** (the same error one level up, at the level of a whole chart),
and **DC-L05** (the convention itself, still unfixed at the source).

**Verified at** `d66e500` + this branch, 2026-10-03/04 (ENC-1432) — a real `-DDC_FETCH_DAWN=ON`
build (Dawn pinned at `58263fae`), **Dawn's Vulkan backend on the Mesa lavapipe software ICD**
(`VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`), 249/249 `ctest` green including
the four new negative controls; the default build is unchanged at 197/197 and still proves none
of it. **Name the adapter honestly:** lavapipe is a *software* rasteriser, not hardware — but it
is a real Vulkan driver running real WGSL through real Tint/SPIR-V compilation with a real
texture readback, which is this repo's documented headless render path (DC-L01's *Working around
it*, and what ENC-992/993/995 and `scripts/tier0.sh` use). No browser is involved, so Chrome's
`--ignore-gpu-blocklist` / `adapter.info.isFallbackAdapter` checks do not apply here; there is no
fallback-adapter concept in native Dawn, and `backendName()` reported `Vulkan`, not `Null`. An
orientation convention is a property of the shader-plus-readback contract, which lavapipe
implements faithfully — but this result has **not** been re-confirmed on hardware.

---

---

### C7 — `strings dc_engine_host.wasm | grep -ci <name>` is an EMBIND-NAME test, not a code-presence test

**The belief.** ENC-984 established the house method for "is this thing in the shipped wasm?":
`strings packages/dc-wasm/wasm/dc_engine_host.wasm | grep -ci sceneDocument` went **0 → 1** when
the binding landed, and `… | grep -ci recipe` is **0** because the recipe family is
dead-stripped. `CLAUDE.md` and **DC-L08** both state the method, and three entries rest on it.

**Why it is weaker than it looks.** The committed `.wasm` carries **no `name` custom section**
(`llvm-objdump --section-headers` lists `TYPE IMPORT FUNCTION TABLE MEMORY GLOBAL EXPORT ELEM
DATACOUNT CODE DATA target_features` and nothing else), so it has no symbol table at all.
`strings` can therefore only see **string literals in `DATA`** — which for this module means the
Embind names, `applyControl`'s command vocabulary, WGSL shader text, and assertion messages. It
is blind to code, and it is wrong in **both** directions:

| probe | `strings` | actually in the module |
|---|---:|---|
| `dc::sceneToDocument` | 0 | **yes** — 1 function |
| `dc::serializeSceneDocument` | 0 | **yes** — 1 function (what ENC-984 bound!) |
| `dc::layoutText` | 0 | **yes** — 1 function |
| `encode` | **25** | **no** encode-pass code — all 25 are `wgpu*CommandEncoder*` / `emwgpuCreate*Encoder` import names |

ENC-984's own 0 → 1 did not measure its function; it measured the *method name*
`getSceneDocument`, which happens to contain `sceneDocument` case-insensitively. The function it
bound, `dc::serializeSceneDocument`, is in the module and `strings` scores it **0**.

**What it is still good for.** A probe that *is* a literal in the target TU — DC-L08's
`treemap`, which `Treemap::op()` returns as a `const char*` — works, but by coincidence of the
code having that literal, not by construction. Neither conclusion changed: `recipe` and
`treemap` really are absent, confirmed by the authoritative instrument below.

**Use instead.** `bash packages/dc-wasm/scripts/wasm-census.sh <symbol> …` — it relinks the real
link with `--profiling-funcs`, proves the result *is* the committed artifact by stripping the
added `name` section and comparing sha256, and then reads the symbol table. **DC-L-1112** has the
full mechanism and the census. A `strings` count that disagrees with it is `strings` being wrong.

**Found at** `d66e500`, 2026-10-03 (ENC-1112).

**Restamped by ENC-1756 (2026-12-01).** The module is now linked at `-O3`. Three things above
changed, and the conclusion did not. (1) The section list is now `TYPE IMPORT FUNCTION TABLE
MEMORY GLOBAL EXPORT ELEM DATACOUNT CODE DATA`: the optimised link also drops
`target_features`. (2) Import names are minified, so the `encode` row's 25 `wgpu*` import
literals are gone. `strings … | grep -ci encode` now finds 6 (at `bcbef0b`), all error- or
doc-message text, and
`wgpuCommandEncoder` finds 0, so the **false positive no longer exists** while every false
negative in the table still does. `dc_engine_host.sections.test.ts` pins both. (3) The census
no longer uses `--profiling-funcs`; see DC-L-1112's ENC-1756 restamp.

---


# §R — Retired

Entries that stopped being true. Nothing is deleted: a log that shows its own falsifications is
the only kind worth believing on the entries it still asserts.

The `L*` ids below belong to the superseded workspace-level document
(`specs/2026-06-21-dynacharting-authoring-corpus/docs/LIMITATIONS.md`, single commit `cf21af4`,
2026-06-21, never amended). This file's ids are `DC-L*` and do not continue that numbering.

| Old | Claim | Disposition |
|---|---|---|
| **L1** 🔴 | Per-instance colour pipelines absent from the WASM build (`rect4_color` → `UNSUPPORTED_VERTEX_FORMAT`, `instancedRectColor@1` → `UNKNOWN_PIPELINE`) | **RESOLVED** by ENC-713 (`9f1d2c9`, 2026-06-23) — the artifact was stale, not the source. Both pipelines now create and bind successfully against the committed wasm. |
| **L2** 🟠 | WASM framebuffer readback is bottom-up; a raw blit renders inverted | **RESOLVED at the blit** by ENC-696 (`d6b5acd`, 2026-06-21), with regression test `EngineHost.blit.test.ts`. The underlying convention is unchanged → **DC-L05**. |
| **L3** | Pipeline/format matrix: 10 available, `instancedRectColor@1` and `instancedPointColor@1` unavailable | **SUPERSEDED.** All **12** registered pipelines are now present and accepted by the committed wasm; there are no ✗ rows. Re-check: `grep -c '^  reg(' core/src/pipelines/PipelineCatalog.cpp` → `12`. |
| **L4** 🟡 | Picking API present but not trivially exercisable | **CARRIED with its cause corrected** → **DC-L07** and **§C3**. The symptom was real; the diagnosis was wrong. |
| **L5** 🟠 | `applyControl` failures are silent | **MITIGATED** by ENC-701 (`181c305`, 2026-06-21). Four residuals survive → **DC-L06**. |
| **L6** | The engine has no layout — treemap, collision-avoided labels etc. are on you | **SUPERSEDED.** The engine *has* a squarified treemap and a collision solver; they are unreachable → **DC-L08**. Text wrapping and force-directed remain genuinely absent. |
| **L7** 🟠 | `setDrawItemGradient` is a no-op *in this WASM build* | **STILL TRUE and broader** — it is a no-op in the native Dawn renderer too → **DC-L04**. |

**Three of these seven were false, and two were false before the document was committed.**
ENC-696 landed at 19:52:31 and ENC-701 at 19:52:34 on 2026-06-21; the document was committed at
20:06:20 the same evening. Fourteen minutes. Its author could not have known, because the file
lived in a different repository from the code it described.

---

## DC-L14 — The plot box exists, and no render path frames anything with it ✅ *(RETIRED — fixed by ENC-1273)*

**Retired 2026-09-20** by ENC-1273, which put `frameSeries` on the showcase's render path:
`useViewSwitch` fits the ENC-1252 measured domain into the plot box and applies BOTH halves the
call returns (`setPaneRegion` and `setTransform`, contract note 7), and the chrome overlay maps
its ticks through that SAME fitted transform and that SAME box rather than reproducing one. The
original entry is kept verbatim below, because §H's whole argument is that a falsification is
worth more than a claim.

**What the measurement says**, on a canvas-only capture of `#/view/candles-aapl` off the app's
own vite server, hardware adapter (`vendor: nvidia, architecture: ampere`,
`info.isFallbackAdapter: false`, `subgroupMinSize: 32` — SPEC D8), scored against the domain
folded out of the view's own committed capture:

| 900×497 canvas | before | after |
|---|---|---|
| `checkTier2Framing` | **FAIL** — `edge clearance -526.1px < 4px` | **PASS** |
| dead margin (of canvas) | 19.9% | 16.2% — *all* of it reserved gutter (`gutterFrac` 16.2%) |
| fill ratio (ink ÷ plot box) | 0.956 | 1.000 |
| min edge clearance | **−526.1px** (right) | **+12.0px** (top) |
| candle ink, measured off the raster | 90.3% of width × **52.5%** of height | 89.4% × **91.1%** |

Two things in that table are worth keeping. The **fill ratio nearly passed while the framing
was broken** — 0.956 against a 0.9 floor — because the ink overflowed the box horizontally by
about as much as it underfilled it vertically, and the two errors cancel in an area ratio. Only
`minEdgeClearancePx` caught it. And the −526px is not a rounding artifact: the baked literal's
X window is 150 record-indices while the capture runs to index 270, so the last ~40% of the tape
was projected to clip x > 1 — off the render target — and what the raster shows is the pane
scissor cutting it at ±0.95, which looks exactly like a chart that ends there.

**What is left**, and it is not nothing: only single-pane views are framed, the flagship view is
a stacked two-pane one that is refused, and `customer-layer` — the surface SPEC §1.0 measured —
has adopted none of it. That is **DC-L-1273**, in the active section.

---

### The original entry, as it stood at `ENC-1253 HEAD`

**Claim.** As of ENC-1256 this engine finally has a plot-box concept —
`packages/dc-wasm/src/chart/plotbox.ts`: a clip-space rectangle inset from the canvas by
per-side gutters given in CSS pixels, `gutters()` naming the four furniture bands,
`paneRegionFor()` deriving the matching `setPaneRegion`, `fitToPlotBox()` / `frameSeries()`
mapping an ENC-1252 `ObservedDomain` into it, and `checkTier2Framing()` scoring the result
against SPEC D1's tier-2 measures. It is exported from `@repo/dc-wasm` and
`@repo/dc-wasm/chart`, and covered by 32 unit tests including a before/after reconstruction of
the live NEXO chart's measured framing.

**Nothing that renders calls any of it.** The one consumer is `SceneBuilder`'s
`transform({domain, canvas})` / `pane({plotBox})` overloads, and `SceneBuilder` itself has zero
non-test callers — so the whole chain is reachable only from tests. Concretely:

- Every `apps/showcase/views/*/view.json` still bakes a literal `transform`, and
  `useViewSwitch.bakeTransform` still writes that literal into the engine. **The showcase's
  framing is exactly what it was**; DC-L13 part (2)'s measured numbers are unchanged.
- `customer-layer` (the live product, and the surface SPEC §1.0 measured) is a separate repo
  and has not adopted it either.

**Why it bites.** This is the **DC-L08 shape**, and DC-L08 is in this file precisely because
nobody noticed it happening: a well-built layer with no callers reads, at a glance, like a
capability the product has. Someone who greps `plotBox` and finds a tested module will
reasonably conclude the charts are framed. They are not. The tier-2 numbers on the *product*
move when a render path calls `frameSeries`, not when this module lands.

It is logged at 🟡 rather than 🟠 because, unlike DC-L08, the gap is one call site rather than
an unreachable subsystem — the module is pure, exported, and has a worked example in
`SceneBuilder.test.ts`.

**Re-check.**
```bash
# 1 — the primitive exists, is exported, and is covered
grep -c 'export function frameSeries' packages/dc-wasm/src/chart/plotbox.ts        # -> 1
grep -c 'from "./chart/plotbox"' packages/dc-wasm/src/index.ts                     # -> 2
npx vitest run packages/dc-wasm/src/chart/plotbox.test.ts                          # -> 32 passed

# 2 — one app file references it now, and it is the AXIS, not the framing
grep -rl 'frameSeries\|fitToPlotBox\|plotBox' apps/ --include=*.ts --include=*.tsx
# -> apps/showcase/src/chrome/engineAxis.ts   (ENC-1253: the furniture is laid
#    out against plotBox(canvas); the DATA is still on the view's baked literal,
#    which is what this entry is about and is unchanged)

# 3 — its only package-side consumer is SceneBuilder ...
grep -rl 'frameSeries\|fitToPlotBox\|paneRegionFor' packages/ --include=*.ts \
  | grep -v 'chart/plotbox' | grep -v 'index.ts'          # -> packages/dc-wasm/src/chart/SceneBuilder.ts

# 4 — ... which is itself never constructed outside a test (the DC-L08 shape)
grep -rl 'new SceneBuilder' apps/ packages/ --include=*.ts --include=*.tsx \
  | grep -v '\.test\.' | wc -l                            # -> 0

# 5 — the showcase still bakes a literal, so its framing is unchanged
grep -h '"transform"' apps/showcase/views/candles-aapl/view.json
# -> "transform": { "sx": 0.011333333, "sy": 0.10625, "tx": -0.895333333, "ty": -43.88125 },
```

**Working around it.** To frame a chart today you call it yourself:

```ts
const framed = frameSeries(tracker.domain(), { width: canvas.clientWidth, height: canvas.clientHeight });
host.applyControl({ cmd: 'setPaneRegion', id: PANE, ...framed.paneRegion });
if (framed.transform) host.applyControl({ cmd: 'setTransform', id: TRANSFORM, ...framed.transform });
```

Re-run it when the domain moves or the canvas resizes — nothing recomputes it for you. Do not
read `checkTier2Framing` passing in a unit test as the product being framed; score the delivered
raster (SPEC D10) for that.

**Ticket.** **ENC-1273** — adopt the plot box on the showcase render path (`useViewSwitch` +
the chrome overlay's tick mapping, which must map through the SAME transform or the ticks and
the geometry will disagree). customer-layer adoption is separate and unticketed. **ENC-1253**
(engine-drawn axis marks) is the first intended consumer of `gutters()`.

**Update, 2026-09-20 (ENC-1253).** `plotBox()` now has its first app caller —
`apps/showcase/src/chrome/engineAxis.ts` lays the axis furniture out against it. That does NOT
retire this entry, and the distinction is the whole point: the furniture knows where the frame
is, the DATA still does not go there. Every `view.json` still bakes its `transform`, no render
path calls `frameSeries`, and `grep -rl 'new SceneBuilder' apps/ packages/ --include=*.ts
--include=*.tsx | grep -v '\.test\.'` is still empty. The visible consequence, in the
ENC-1253 capture: the leftmost bars are drawn to the left of the plot box's left edge, under the
price labels. Adoption for the data is still **ENC-1273**.

**Verified at** `ENC-1253 HEAD`, 2026-09-20 — commands 1, 3, 4 and 5 re-run unchanged in the
ENC-1253 worktree; command 2's expected output is restamped above.

---

## DC-L16 — Nothing on the market-data path carries a timestamp, so a time axis is the client's *observation* time ✅ *(RETIRED for the LIVE path by ENC-1282 — replay is unchanged, and so is a default build)*

**Retired 2026-09-20** by the *Timestamps on the wire* project — ENC-1279 (treaty `DcTimeBasis`),
ENC-1280 (GMA_V3 stamps `bucketStartMs`), ENC-1281 (embassy emits the basis on `createBuffer`),
ENC-1302 (the record's `x` lane became a bar ordinal), ENC-1303 (customer-layer carries it), and
**ENC-1282**, this repo's half: `timeBasisFromWire` / `transmittedBasisFromSceneInit` turn the
producer's declaration into a `TimeBasis` with `source: 'transmitted'`, which the overlay now
publishes beside the numbers, and the showcase's live path prefers it over the fit. ENC-1326
(`065e6d8`, embassy, **branch open, not merged**) made the forum-less instruction-file DECODE
carry `pipeline`/`node`/`operations` — without it no fixture could declare a bar period, so no
basis existed to consume.

**Three of the entry's four claims are now false; the fourth is still true and did not need to
change.** GMA_V3 emits `bucketStartMs`, `BucketTime`/`TumblingWindow` keep the boundary they
compute, and embassy declares the basis — but the binary record still has **no time field**, and
it does not need one. The basis rides `createBuffer` once per stream and the record's float32 `x`
carries a bar ordinal, exact to 2²⁴ = 16 777 216 bars: ~31 years at 1-minute bars, and **194 days
at the `periodMs: 1000` measured below**, which is the figure that applies to the run quoted here.
`RECORD_HEADER_SIZE` is still **13**.

**SCOPE, stated because the heading alone would overclaim.** This retires the entry for a **live
data plane**. A default `pnpm --filter @repo/showcase dev` is replay-only, none of the 22
committed views is reachable this way, and none of their `instruction.json` files carries a
pipeline — so in a default build every chart still shows a fitted, tape-relative axis. The live
fixtures that produce the measurement are committed at
`apps/showcase/tools/live/` with the four processes written down; the ENC-1326 branch they need
(embassy) is open and **not merged**.

**MEASURED at retirement** — real `GMA_V3/tools/smoke-test/feed-inject.js` → real `gma_server`
(`TumblingWindow periodMs 1000` → `VectorReducer first/max/min/last`) → real forum-less
`embassy` on `apps/showcase/tools/live/candles-live.instruction.json` → the showcase in headless
Chromium 1228 on `nvidia`/`ampere` (`info.isFallbackAdapter: false`), canvas-only capture via
`specs/2026-09-19-chart-quality-bar/harness/shoot-live.mjs`. One capture, one set of numbers:

```
createBuffer 10100 timeBasis {"baseMs":1789922556000,"epochKnown":true,"periodMs":1000}
window.__dcAxisDomain["candles-aapl"].x.time
  -> {"msPerIndex":1000,"originMs":1789922556000,"epochKnown":true,"samples":0,
      "source":"transmitted"}
records: 74   x domain: -0.4 .. 219.4   (220 BARS, not 74)
x tick labels -> ["12:43","12:44","12:45","12:46"]
harness/score.py T1.5 -> PASS "all 4 x tick labels parse as times"
```

An earlier capture of the same stack over a dense feed gave
`["12:15","12:16","12:17","12:18","12:19"]` against `baseMs = 12:14:53 EDT`, and the in-page run
of D1's own exported `parsesAsTimestamp` over those labels returned `[true,true,true,true,true]`.
The two captures are quoted separately on purpose: a label count from one and a verdict string
from the other would not describe any run that happened.

`samples: 0` is the point: nothing was fitted. `epochKnown: true` is the first time it has been
true anywhere in this repo.

**The T1.5 above is PROVISIONAL and is quoted as such.** That verdict's own result is
`attained: -1, stoppedAt: 0` — tier 0 is UNPROVEN because the scene can cite no
`scripts/tier0.sh` run (it needs a `DC_FETCH_DAWN=ON` build — **DC-L01**), which is true of every
verdict committed in that harness. T1.5 therefore ran under `--diagnose`. The primary evidence
for this retirement is the in-page run of D1's own exported `parsesAsTimestamp` over the engine's
labels; score.py's independent regex set corroborates it. Neither is a tier claim.

**The gap renders as TIME, and that is the half worth checking.** The feed above ran at 3 000 ms
into 1 000 ms buckets, so two of every three buckets were genuinely empty and `TumblingWindow`
emitted nothing for them (`EmptyBucketDoesNotEmit`, D7 mechanism 1 — not a stalled producer, and
not a lossy socket). On the wire the ordinals arrive `0, 3, 6, 9, … 33` — **12 records across 34
bars**. On screen, in the capture above, **74 records span 219.8 ordinals = 219.8 s of axis**, and
`originMs + x.max·msPerIndex` lands 2.0 s before the wall clock at read time. A delivery-count
reading of the same lane would have drawn 74 s of axis and placed the newest bar two and a half
minutes early — cumulatively, 1 `periodMs` per bar nobody sent. That is the defect D7 removes,
and its absence is visible in the rendered domain rather than inferred from the wire. The
executed unit proof of the mechanism itself is embassy's
`internal/pipeline/bar_ordinal_test.go:134,180,214`, which includes a negative control for the
old lane's drift.

**And the negative control, same stack, one field removed.** With the bucketing stage dropped
from the fixture (`apps/showcase/tools/live/candles-live-nobasis.instruction.json`) — a stream
with no uniform bar period, which declares no basis rather than `periodMs: 0` (SPEC D7
corollary) — 1 553 records streamed and the axis was **dropped**, not captioned:
`data-dc-axis-domain` published `"x":null`, the engine drew **0** x tick labels, and the price
axis kept rendering, so the emptiness is the time axis's and not the chart's.

**What is NOT retired.** Replaying a captured tape still fits its basis from arrival times and
still reports `epochKnown: false` — the tape does not carry the producer's declaration (SPEC §4
non-goal). The paragraphs below describe that path accurately and are the reason
`TimeBasis.source` distinguishes `'observed'` from `'transmitted'` rather than collapsing them.

**And one live case still reports `epochKnown: false`, by upstream design.** embassy learns
`baseMs` from the producer's FIRST bucket stamp, so a client that subscribes before that stamp
arrives gets `{"baseMs":0,"epochKnown":false,…}`. The corrected envelope embassy re-renders is
given only to FUTURE subscribers and is deliberately not broadcast, because a scene-init is not
idempotent at the client and pushing it would zero exactly the records the basis was learned from
(ENC-1101; `embassy/internal/dataplane/server.go` `UpdateSceneSnapshot`). Measured: a client that
subscribed **76 ms** into a fresh stream saw `epochKnown: false` and no further envelope in 14 s;
one that subscribed seconds later saw `baseMs: 1789922150000, epochKnown: true`. A browser that
opens inside the first bar therefore shows a tape-relative axis **until it reconnects** — which
is correct behaviour on both sides and is not the failure this entry described.

The original entry is kept verbatim below.



**Claim.** As of ENC-1254 the x axis of the market views renders time rather than `INDEX`
(SPEC D1 tier 1). The time it renders is **when this client saw the record**, not when the bar
closed upstream — because no timestamp exists anywhere on the path to render. Four independent
places drop it:

1. **GMA_V3 does not emit one.** A value update is exactly four keys — `type`, `id`,
   `streamKey`, `value` (`GMA_V3/src/ws/WSResponder.cpp`). `StreamValue` itself has no time
   slot (`GMA_V3/include/gma/StreamValue.hpp`).
2. **The one node that computes a bar boundary throws it away.** `BucketTime` floor-aligns to
   a wall-clock period expressly so "a 1m bar means the same wall-clock window across the data
   plane" — and then emits `StreamValue{"", 0.0}` (`GMA_V3/src/nodes/BucketTime.cpp:70,72`).
   The aligned instant it just computed never enters the stream.
3. **embassy declares the field and never reads it.** `inboundProbe.Timestamp *int64` exists
   (`embassy/internal/gma/types.go:53`) and has **zero** readers; the handler signature
   forecloses it anyway — `type ValueHandler func(value float32)`.
4. **treaty's dataplane record has no time field**, and the binary record is
   `[1B op][4B bufferId][4B offsetBytes][4B payloadBytes]` + little-endian f32s. `x` is
   embassy's `recordIndex`, a uint32 counter.

And the lane could not carry one if it were wired: it is `float32` end to end, whose 24-bit
mantissa quantises an ms epoch (~1.7e12) to roughly **2-minute** steps.

**What ENC-1254 therefore does.** `IndexTimeTracker` (`packages/dc-wasm/src/chart/time.ts`)
fits `t = origin + recordIndex·msPerIndex` by least squares from the times at which the client
*observed* each record, and the fitted `TimeBasis` carries an **`epochKnown`** flag:

- `true` — a live socket stamping `Date.now()`. The labels are real wall-clock instants, and
  they are the time of *receipt*, not of the bar.
- `false` — the showcase, replaying a captured tape. The origin is the tape's own zero, the
  labels are rendered in UTC, and they describe the **capture's cadence** (≈75 ms/record), not
  a market interval. `candles-aapl`'s 267 bars therefore span 20 seconds of axis, not 267
  seconds of market.

`epochKnown` and `msPerIndex` are published on `data-dc-axis-domain` /
`window.__dcAxisDomain[viewId].x.time`, so the distinction is readable without trusting a label.

**Why it bites.** A reader who sees a clock on the x axis will assume it is market time. On the
showcase it is tape time; on the live product it will be arrival time. Both are true statements
about the stream and neither is the statement a trading chart normally makes — and because the
frame contains no second opinion, there is nothing to contradict the assumption (SPEC §1.3, the
same mechanism that let `INDEX 4→160` stand for six months).

**Re-check.**
```bash
# 1, 2, 3 and 4 — run from the WORKSPACE root (the parent of DynaCharting/)
grep -c 'w.Key(' GMA_V3/src/ws/WSResponder.cpp                    # -> 4  (type,id,streamKey,value)
grep -n 'onValue(StreamValue' GMA_V3/src/nodes/BucketTime.cpp     # -> StreamValue{"", 0.0} ×2
grep -rn 'Timestamp' embassy/internal/gma/ | wc -l                # -> 1  (the declaration; no readers)
grep -n 'type ValueHandler' embassy/internal/gma/client.go        # -> func(value float32)
grep -cE 'timestamp|epoch|time' treaty/proto/dataplane/v1/dynacharting.proto   # -> 0

# 5 — from the DynaCharting repo root: the capture's ONLY time is the frame's own offset
python3 -c "import json;d=json.load(open('apps/showcase/views/candles-aapl/records.json'));print(sorted(d['meta']),sorted(d['frames'][0]))"
# -> ['cadenceMs', 'durationMs', 'frameCount', 'viewId'] ['b64', 't']

# 6 — and the axis says so, rather than implying market time
npx vitest run apps/showcase/src/chrome/axisTicks.test.ts         # -> 16 passed
```

**Working around it.** Read `window.__dcAxisDomain[viewId].x.time.epochKnown` before quoting a
time off a chart. To get *market* time onto the axis, the producer has to state it: the pieces
already exist — `BucketTime` guarantees `recordIndex` is an exact, wall-clock-aligned bar
ordinal, and forum already authors the interval (`forum/db/seed/seed.go`, `candleWindowMs =
3000`) and ships it to GMA as opaque `pipeline_json` that embassy never parses. So
`t = base + recordIndex × periodMs` would be **exact** if `base` and `periodMs` were transmitted
once per buffer on the dataplane buffer spec. `TimeBasis.source: 'declared'` is the seam that
consumes them; nothing produces them yet. This is a `treaty` + `embassy` change, not a client
one — do not try to infer a bar interval in the browser.

**Ticket.** None yet for the wire change (it belongs to `treaty`/`embassy`, not this repo).
ENC-1254 landed the client half. DynaCharting's own `dc::TimeScale`
(`core/include/dc/scale/Scale.hpp`) already maps epoch-ms and needs a timestamp column that the
live path never produces — it is unreachable for the same reason.

**Verified at** `2423de6`, 2026-09-19 — every command above run by hand in the ENC-1254
worktree and against the sibling repos at their checked-out state. The `epochKnown: false` /
`msPerIndex: 74.9998` figures were read off the running showcase over CDP (headless Chrome,
`vendor: nvidia, architecture: ampere`, `info.isFallbackAdapter: false`, `subgroupMinSize: 32`,
`maxBufferSize: 2 GiB` — SPEC D8), not inferred from the tests. The float32-mantissa figure is
arithmetic, not a measurement.

---

## DC-L15 — Every committed showcase still is vertically MIRRORED: all 23 predate the ENC-696 blit fix ✅ *(RETIRED — fixed by ENC-1288)*

**Retired 2026-09-20** by ENC-1288, which recaptured the gallery. Every PNG in
`apps/showcase/stills/` is now a frame taken at `2c03358` (ENC-1316 HEAD) rather than at
`537c995`, and the re-check below is the old one **inverted**: the tool that convicted
`price-line-area` of being mirrored now acquits it, and the archived pre-recapture file still
convicts. Both halves are asserted, because "the mirror is gone" and "the instrument still
detects a mirror" are different claims and only the pair is worth anything.

**How the new stills were taken**, and each clause is a thing the old ones could not say:

- **canvas-only** — `canvas.engine-canvas` → `canvas.toDataURL('image/png')`, so no DOM or SVG
  chrome is composited into any frame (SPEC D10). The old stills were screenshots of
  `.single-canvas-region`, i.e. the canvas *plus* the hand-typed overlay, which is the second
  half of why the mirror survived: the numbers beside the geometry flipped with it.
- **on a named hardware adapter** — `vendor: nvidia, architecture: ampere`,
  `adapter.info.isFallbackAdapter: false` on all 22, recorded per still in
  `apps/showcase/stills/capture-manifest.json` (SPEC D8). `--allow-software` is never passed.
- **at a known point in the replay** — the capture waits for one full pass of the view's own
  transport scrubber (seen ≤5%, then ≥92%) instead of a fixed 10s wait into a ~20s loop.
  Measured 2026-09-20: a 40s *fixed* dwell landed `price-line-area` 30 pixel-columns into a
  fresh loop, 30 of 267 records drawn, and the orientation fit could not be made at all.
- **nothing was flipped** — a vertical flip of a stale artifact would have reproduced 2026-06
  geometry wearing 2026-09 orientation, and silently re-frozen three months of renderer change.
  `apps/showcase/tools/recapture-stills.mjs` drives the running engine.

**The tool had two defects of exactly the shape it exists to catch, and running it over all 22
stills is what exposed them.** Both are fixed here (ENC-1288).

1. **It could not return UPRIGHT.** It read only the **lowest** fill row per column. On a
   mirrored frame that is the value edge; on an upright frame it is the flat baseline, the
   fitted Y has zero variance, and it exits 2 "could not align the still to its records". So it
   could say MIRRORED or CANNOT RUN and **never UPRIGHT** — it was never wrong about a still and
   could never have confirmed one was fixed. It now reads **both** edges and rules on whichever
   varies.
2. **It returned a confident WRONG verdict on `candle-overlays`** — `UPRIGHT`, `r = -0.97`, on
   the 2026-06-11 still that everything else says is mirrored. `'rect4' in manifest.ts` is far
   too weak a gate for "baseline area": candle-overlays' rect4 stream is a **volume** series in
   a second pane, so a "fill run between two edges" spans two panes and means nothing. Two
   refusals now sit in front of the verdict, both computed from numbers the fit was already
   printing and ignoring — the non-value edge must be a flat baseline (±5% of H; it was 441 px
   of 600), and the slope magnitude must be within a factor of 4 of `sy/2*H` (it was **0.00**).

**Of the 22 views, exactly one satisfies this method's premise.** `price-line-area` is the only
rect4 baseline area; the other 21 are refused by name (no `transform.sy`, no `rect4`, too few
records, no flat baseline, or no alignment). That is the honest coverage of this instrument and
it is not the coverage of the recapture — every still was captured the same way, and one of them
can be measured this way.

**Re-check** — the old one, inverted, plus the control that keeps it honest.
```bash
# 1 — no still predates the blit fix any more (d6b5acd, 2026-06-21)
for f in apps/showcase/stills/*.png; do \
  git log -1 --format='%ad' --date=short -- "$f"; done | sort -u   # -> 2026-09-20 (only)

# 2 — the mirror is GONE, measured against the data the capture replayed
python3 apps/showcase/tools/still-orientation.py price-line-area   # exit 0 == upright
# -> value edge: top of the fill run   (baseline edge bottom spans 0 px)
# -> fit       : slope -29.24 px/unit   r = -1.0000   median|resid| = 0.2 px
# -> VERDICT   : UPRIGHT

# 3 — and the instrument can still SEE a mirror (a check never seen to fail is not a check):
#     the archived pre-recapture still, and the new one vertically flipped, both convict.
d=$(mktemp -d); git show 537c995:apps/showcase/stills/price-line-area.png > "$d/old.png"
python3 apps/showcase/tools/still-orientation.py price-line-area --still "$d/old.png"
# -> VERDICT   : MIRRORED  (exit 1; slope +36.40, r = +0.9895)

# 3b — and it refuses the view it used to get WRONG, rather than ruling on it
python3 apps/showcase/tools/still-orientation.py candle-overlays; echo "exit $?"
# -> CANNOT RUN: the bottom edge is not a flat baseline (spans 139 px, tolerance 25 px…)
# -> exit 2

# 4 — every capture names a hardware adapter
python3 -c "import json;m=json.load(open('apps/showcase/stills/capture-manifest.json'));\
print(len(m['stills']),m['adapters'],all(s['adapter']['infoIsFallbackAdapter']=='false' for s in m['stills']))"
# -> 22 ['nvidia/ampere'] True
```

**What is NOT retired.** Nothing here says a still is *scorable*. It says a still is no longer
upside down and now names the machine that drew it. The standing rule that a tier-1 judgement is
made on a fresh canvas-only capture, not on a committed PNG, is SPEC D10's and is unchanged —
a still is a picture of one frame of a loop, and the loop moves.

**Ticket.** Recapture: **ENC-1288** (the SPEC correction was ENC-1276). The original entry
follows verbatim; §H's argument is that a falsification is worth more than a claim.

---

### The original entry, as it stood at `2c03358`

> *Verbatim, including its **Ticket.** line, which names ENC-1276 for the recapture. That
> was true when it was written and stopped being true when ENC-1276 was split: the SPEC
> correction shipped as ENC-1276 (workspace), the recapture as ENC-1288 (DynaCharting),
> because a ticket may not span two repos. The live entry above carries the correct
> pointer; this text is kept unedited.*

**Claim.** The 23 PNGs in `apps/showcase/stills/` were all captured in one commit — `537c995`,
**2026-06-11** — and the Y-orientation fix they needed landed in `d6b5acd`, **2026-06-21**, ten
days later (§R L2, DC-L05). Every one of them is therefore an **upside-down** picture of a
correct render. They are the *only* rendered evidence several documents reason from, and nothing
in the repo says they are stale.

This is not a claim about the renderer. `EngineHost.blitFramebuffer` flips rows today
(`packages/dc-wasm/src/EngineHost.ts:918-934`, regression test `EngineHost.blit.test.ts`) and
the engine's own rect geometry is right — `instructions.json` puts the baseline in `y0` and the
value in `y1`, and `instancedRect@1` fills between them. The stills simply predate the fix.

**Why it bites — it already did.** `specs/2026-09-19-chart-quality-bar/SPEC.md` §1.1 reads
`price-line-area.png` as *"the area is filled on the wrong side of the line… the dark silhouette
is the price series"* and scores the view **tier 0 (Truthful) FAIL**. §5 Q6 then made that a
locked open question. Both are artifacts of the mirror: the green mass **is** the fill, the dark
region **is** the complement, and the whole frame is flipped. §5 Q1 checked the right things —
the blit flip is intact, `sy` is positive — and drew the wrong conclusion, because it compared
the still against *today's* code instead of against the code that produced it. See **§C6**.

The general trap: a mirrored random walk still looks like a random walk, and the axis numbers
beside it are a hand-typed DOM overlay (SPEC §1.3), so **nothing in the frame contradicts the
mirror**. Orientation cannot be eyeballed off these images at all; it has to be measured against
the data the capture replayed.

**Re-check.**
```bash
# 1 — every still is from one pre-fix commit, and the fix came later
git log -1 --format='%h %ad' --date=short -- apps/showcase/stills/   # -> 537c995 2026-06-11
git log -1 --format='%h %ad' --date=short -S 'fbH - 1 - y' \
  -- packages/dc-wasm/src/EngineHost.ts                              # -> d6b5acd 2026-06-21
for f in apps/showcase/stills/*.png; do \
  git log -1 --format='%ad' --date=short -- "$f"; done | sort -u     # -> 2026-06-11 (only)

# 2 — the mirror, measured on price-line-area.png against its own records.json.
#     Fit the green fill's lower boundary against the price each column replayed:
#     view.json's sy=0.121428571 over H=600 predicts -36.43 px/$ upright and
#     +36.43 px/$ mirrored.
python3 apps/showcase/tools/still-orientation.py price-line-area   # exit 1 == mirrored
# -> fit       : slope +36.40 px/unit   r = +0.9895   median|resid| = 0.3 px
# -> predicted : upright -36.43   mirrored +36.43   (sy=0.121428571, H=600)
# -> VERDICT   : MIRRORED

# 3 — the engine itself is correct (this is the control for 2)
bash scripts/tier0.sh          # case C: C2/C3/C4 hold on the presented raster
```

**Working around it.** Do not score, measure or cite a committed still. Treat
`apps/showcase/stills/` as a 2026-06 contact sheet of *what was drawn*, not of *how it looked*;
anything vertical read off one is inverted. For a claim about orientation or fill direction use
`scripts/tier0.sh` (which asserts on the presented raster and ships the mirror as a negative
control). Recapturing the gallery is **ENC-1250's follow-up, not ENC-1250** — it rewrites 23
binary artifacts and needs the capture harness, whose `EMBASSY_REPO` path does not exist on this
machine (`apps/showcase/tools/capture.mjs`); `apps/showcase/stills/README.md` marks the
directory stale until then.

**Ticket.** Recapture + the SPEC correction: **ENC-1276**. **Verified at `2423de6`, 2026-09-19**
— fit measured on both adapters the tier-0 control run used (llvmpipe, and NVIDIA GeForce
RTX 3070 Ti / NVK GA104).

---

# §H — How this file stays true

The previous limitations log failed in a specific, diagnosable way, and this section is the
response to that diagnosis rather than a promise to try harder.

**What went wrong.** It lived in `specs/`, in a different repo from the code. Its author could
not see two fixes that landed fourteen minutes earlier. Nothing in any subsequent PR touched it
or pointed at it. Its entries recorded conclusions but not *procedures*, so falsifying one meant
redoing the original investigation — which nobody did, for 85 days, while its 🔴 top-severity
entry was wrong.

**Seven things this file does differently.**

1. **It is repo-local.** This is the variable that actually predicts survival here, and the
   evidence is in the same git history: `CHART_AUTHORING.md`, at this repo's root, was amended
   by **both** of the last two feature PRs (`6a6f3d4`, `6684a00`) *on the day each landed*. The
   workspace-level limitations file got **one** commit in 85 days. Same authors, same period,
   same discipline — different directory. A doc a contributor has already checked out is a doc
   they can fix in the PR that falsified it.

2. **Every entry carries a `Re-check` command.** If falsifying an entry costs an investigation,
   nobody falsifies it. If it costs one paste, the next person through does it for free. This is
   also an admission gate: **if you cannot write the one-liner, the entry is not ready** — you
   have an impression, not a limitation.

3. **Every entry carries a `Verified at <sha> (<date>)`.** A stale SHA is a visible expiry date,
   which the old file had no equivalent of. The rule: **if your change touches a file an entry's
   `Re-check` names, run it and either restamp the entry or move it to §R.** That rule is
   mechanical, scoped to files you already have open, and is the whole maintenance burden.

4. **Nothing is deleted.** Fixed entries move to §R with the commit that killed them; wrong
   beliefs move to §C. Silently dropping an entry is indistinguishable from forgetting it, and a
   reader who cannot see the log correcting itself has no reason to believe the entries that
   remain.

5. **Pointers live where the limitation is hit**, not only here. This PR installed them rather
   than promising them: `CLAUDE.md` (top, the `ctest` block → DC-L01, the `--png` block →
   DC-L02/DC-L03) and `CHART_AUTHORING.md` (header, §8 and §9 → DC-L04). Adding the pointer is
   part of adding an entry. The DC-L02 evidence is the argument for doing it: 76 of 277 trial
   writeups filed the same by-design behaviour as a bug, because the only record of it was
   somewhere they were not.

6. **Entry ids are stable and greppable.** `DC-L04` can be cited from a code comment, a Linear
   ticket or a PR description without ambiguity, and reusing an id for different content is
   never allowed — retired ids stay retired.

7. **The id is allocated by Linear, not by the author (ENC-1277).** The sequential
   `DC-Lnn` space **`DC-L01`…`DC-L18` is CLOSED**. Every entry added after ENC-1277 is
   **`DC-L-<its ENC ticket number>`** — `DC-L-1277`, `DC-L-1301`. You do not pick it, you do
   not check whether it is free, and there is nothing to race for: Linear already allocated it
   and it is unique for the same reason the ticket id is.

   *Why the old scheme could not be repaired.* Sequential allocation is racy **by
   construction**, and the window is the whole life of a branch — not the moment you look. It
   collided three times in two days, and every one of those authors checked first (one grepped
   every `enc-12*` remote branch, not just `main`):

   | Colliding tickets | Id |
   |---|---|
   | ENC-1252 / ENC-1257 | `DC-L12` |
   | ENC-1250 / ENC-1254 / ENC-1256 | `DC-L14` (three ways) |
   | ENC-1251 / ENC-1253 | `DC-L17` |

   **Twice there was no conflict at all.** Git auto-merged the two entries into different parts
   of the file and left two identical headings coexisting with no marker and no error. And the
   resolution is its own hazard: taking `--ours` wholesale on this file once silently dropped
   ENC-1257's entire `DC-L12`, including the only record that `SvgExporter` does not apply the
   bar-sizing rule. A human reading the diff caught it; nothing else would have.

   *Why the existing eighteen were NOT renumbered.* Device 6 above is the reason — an id is a
   citation target, and 234 of them exist across 35 files in **two repos** (124 in this one, 110
   under the workspace's `specs/`), which by the workspace guardrail is two tickets and two PRs
   with a window where half the citations dangle. Renumbering also cannot reach the citations in
   merged commit messages, PR bodies and Linear comments at all. And it is not even *defined*:
   **ten of the eighteen entries say `Ticket. None`**, and `DC-L01`…`DC-L09` all arrived in a
   single commit (`e95a79d`, ENC-991), so numbering them by their ticket would produce a
   **nine-way collision** — the exact defect being fixed. Entries that are already merged cannot
   collide with anything; only future ones can, and those are the ones the new scheme covers.

   *The separator is load-bearing.* `DC-L-1277`, not `DC-L1277`. Without the hyphen, `grep
   DC-L12` matches `DC-L1277`, and ten of the eighteen legacy ids (`DC-L10`…`DC-L18`) are
   prefixes of some four-digit ticket. A citation lookup that silently returns an extra entry —
   or a gate that counts one — is the same class of quiet wrong answer as everything else in
   this file.

   *And it is checked, not merely written down.* `scripts/check-limitation-ids.sh` fails when
   two entries share an id, when an id that existed in `origin/main` has vanished (the `--ours`
   drop), or when a heading's id is malformed. `scripts/limitation-ids.test.ts` runs it inside
   **`pnpm test`** — the only gate in this repo that needs no Dawn, no GPU and no build, so it
   is the only one everybody actually runs. `ctest` was the alternative and DC-L01 disqualifies
   it. Paste it any time:

   ```bash
   bash scripts/check-limitation-ids.sh   # 0 clean, 1 violation, 2 could-not-run
   ```

**Adding an entry** — a checklist, not a ceremony:

- [ ] Verify it against current `main` yourself. Someone else's earlier assessment is a lead,
      not evidence.
- [ ] Write the `Re-check` command and **run it**. Paste the output you actually got.
- [ ] Stamp `Verified at <sha>, <date>`.
- [ ] Give it the id `DC-L-<your ENC ticket number>` (device 7 — do **not** pick the next free
      `DC-Lnn`; that space is closed), a severity, and a ticket — or say "None", explicitly.
- [ ] Run `bash scripts/check-limitation-ids.sh`. `pnpm test` runs it too, so a bad id fails
      the gate whether or not you remember.
- [ ] Say what the **workaround** is. An entry with no workaround and no ticket is a complaint.
- [ ] Add a pointer from wherever someone would hit it.

**Retiring an entry:** move the row to §R with the fixing commit and ticket, and if a residual
survives, open the new entry and link them in both directions (DC-L05 and DC-L06 are the worked
examples). If the entry was not merely fixed but *wrong*, it belongs in §C as well — that is the
case the old L4 taught us.

**Severity.** 🔴 will silently produce a wrong result or a false green. 🟠 will cost you an
afternoon. 🟡 is a sharp edge you should know about before you hit it.
