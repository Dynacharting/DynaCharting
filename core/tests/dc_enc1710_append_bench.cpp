// ENC-1710 — per-append cost as the table grows: incremental (Manifest::update
// through ManifestSceneBinding::ingestColumns, what the wasm host runs) against
// the pre-ENC-1710 per-frame step (one full Manifest::build over the same
// columns — a LOWER bound on the old ingest, which also deleted and re-created
// every scene object and re-copied every byte into the render store).
//
//   dc_enc1710_append_bench                  # N = 1e3, 1e4, 1e5; prints the table
//   dc_enc1710_append_bench --assert-flat    # also fail if incremental µs/append
//                                            #   at 1e5 is > 3x that at 1e3
//
// What ctest asserts is deterministic: the bytes an append touches (the render
// store's pending upload, enc1710_probe_store.hpp) are identical at every N and
// equal to one record per mark. Wall-clock is printed, and asserted only under
// --assert-flat, because a timing bound under `ctest -j` is a flake generator.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"
#include "enc1710_probe_store.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

const char* kView = R"JSON(
{
  "version": "dc-manifest/1", "id": "enc1710-bench",
  "data": { "sources": [{ "id": "s", "columns": {
      "t": {"dtype":"timestamp"},
      "open": {"dtype":"f32"}, "high": {"dtype":"f32"},
      "low": {"dtype":"f32"},  "close": {"dtype":"f32"} } }] },
  "scales": [
    { "id":"xt","type":"time","domain":[1700000000000, 1700200000000],"range":"width" },
    { "id":"yp","type":"linear","range":"height" }
  ],
  "fit": [ {"type":"fit.fixed@1","scale":"yp","min":0,"max":200} ],
  "marks": [
    { "id":"candles","type":"candle","from":"s","pipeline":"instancedCandle@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},
        "yOpen":{"scale":"yp","field":"open"},"yClose":{"scale":"yp","field":"close"},
        "yHigh":{"scale":"yp","field":"high"},"yLow":{"scale":"yp","field":"low"},
        "width":{"value":0.002} } },
    { "id":"close","type":"line","from":"s","pipeline":"lineAA@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},"y":{"scale":"yp","field":"close"} } }
  ]
}
)JSON";

using Cols = std::vector<dc::ManifestSceneBinding::ColumnValues>;

Cols rows(std::size_t from, std::size_t n) {
  Cols c{{"t", {}}, {"open", {}}, {"high", {}}, {"low", {}}, {"close", {}}};
  for (std::size_t k = 0; k < n; ++k) {
    const double i = static_cast<double>(from + k);
    const double o = 100.0 + 40.0 * std::sin(0.001 * i), cl = o + 2.0 * std::cos(i);
    c[0].values.push_back(1700000000000.0 + 1000.0 * i);
    c[1].values.push_back(o);
    c[2].values.push_back(std::max(o, cl) + 1.0);
    c[3].values.push_back(std::min(o, cl) - 1.0);
    c[4].values.push_back(cl);
  }
  return c;
}

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  enc1710::ProbeStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
};

using Clock = std::chrono::steady_clock;
double usSince(Clock::time_point t0) {
  return std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
}

struct Row {
  std::size_t n{0};
  double incUs{0}, fullUs{0};
  std::uint64_t touched{0};
  std::uint64_t device{0};  // what uploadDirty would push (DC-L-1710 (2))
  bool ok{false};
};

Row measure(std::size_t n, int appends, int fullReps) {
  Row out;
  out.n = n;
  Host h;
  if (!h.mb.load(kView).ok() || !h.mb.ingestColumns("s", rows(0, n)).ok()) return out;

  // Incremental: `appends` one-row appends, each timed end to end through the
  // binding (ingest convert + update + scene sync).
  std::uint64_t touched = 0;
  bool allTail = true;
  double total = 0;
  for (int a = 0; a < appends; ++a) {
    Cols c = rows(n + a, 1);  // built outside the timed region
    h.store.settle();
    const auto t0 = Clock::now();
    const bool ok = h.mb.ingestColumns("s", c).ok();
    total += usSince(t0);
    if (!ok) return out;
    std::uint64_t t = 0, d = 0;
    for (const auto& cm : h.mb.manifest()->compiledMarks()) {
      allTail &= !cm.repacked;
      t += h.store.touched(cm.result.geometry.vertexBufferId);
      d += h.store.deviceUpload(cm.result.geometry.vertexBufferId);
    }
    if (a == 0) touched = t;
    out.device = d;
    allTail &= (t == touched);
  }
  out.incUs = total / appends;
  out.touched = touched;

  // The old per-frame step over the same columns: a full build.
  dc::Manifest ref;
  ref.load(kView);
  const auto src = h.mb.columnSource();
  double fullTotal = 0;
  for (int r = 0; r < fullReps; ++r) {
    const auto t0 = Clock::now();
    if (!ref.build(src, dc::ManifestSceneBinding::kIdBase + 16).ok()) return out;
    fullTotal += usSince(t0);
  }
  out.fullUs = fullTotal / fullReps;
  out.ok = allTail;
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  bool assertFlat = false;
  for (int i = 1; i < argc; ++i)
    if (std::strcmp(argv[i], "--assert-flat") == 0) assertFlat = true;

  std::printf("=== ENC-1710 append bench (candle + lineAA, 1-row appends) ===\n");
  std::printf("%10s  %18s  %18s  %14s  %16s\n", "N rows", "incremental us/app",
              "full build us/app", "bytes/append", "device upload B");
  std::vector<Row> rs;
  for (std::size_t n : {1000u, 10000u, 100000u}) {
    Row r = measure(n, 400, n >= 100000 ? 10 : 50);
    rs.push_back(r);
    std::printf("%10zu  %18.2f  %18.1f  %14llu  %16llu%s\n", r.n, r.incUs, r.fullUs,
                static_cast<unsigned long long>(r.touched),
                static_cast<unsigned long long>(r.device),
                r.ok ? "" : "  <-- NOT a pure tail append");
  }

  int fail = 0;
  for (const Row& r : rs) {
    // One candle record (24B) + one lineAA segment (16B) per one-row append.
    if (!r.ok || r.touched != 24u + 16u) {
      std::printf("FAIL: N=%zu touched %llu bytes per append, want 40\n", r.n,
                  static_cast<unsigned long long>(r.touched));
      ++fail;
    }
  }
  std::printf("(device upload B: what CpuBufferStore::uploadDirty would push for the last\n"
              " append. It is the WHOLE buffer, not bytes/append, because a growing\n"
              " buffer always outgrows its exact-size device capacity: LIMITATIONS.md\n"
              " DC-L-1710 (2). CPU encode is O(delta); the device upload is not, yet.)\n");
  if (assertFlat && rs.back().incUs > 3.0 * rs.front().incUs) {
    std::printf("FAIL: incremental cost not flat: %.2f us at 1e5 vs %.2f us at 1e3\n",
                rs.back().incUs, rs.front().incUs);
    ++fail;
  }
  std::printf(fail ? "ENC-1710 bench FAILED\n" : "ENC-1710 bench OK\n");
  return fail ? 1 : 0;
}
