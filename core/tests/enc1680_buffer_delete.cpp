// ENC-1680: deleting a buffer must take its ingest bytes (and its maxBytes cap)
// with it, and must reach the render-side CpuBufferStore a host mirrors them
// into.
//
// Before the fix, `CommandProcessor::cmdDelete` on a Buffer called only
// `Scene::deleteBuffer`, so the IngestProcessor kept that id's bytes. Recipes
// reuse constant ids, so a later `createBuffer` with the same id started with
// the deleted buffer's data: customer-layer's second price-line view inherited
// the first view's index buffer 2300000 (21152 B of indices against 14176 B of
// vertices) and drew nothing (ENC-1620 worked around it with a
// `bufferKeepLast {bytes:0}` before every delete).
//
// The render store half: the wasm host's syncAllBuffers() copies only NON-empty
// ingest buffers into its CpuBufferStore, so an emptied or deleted buffer kept
// its old bytes there. `RenderMirror` below is that host's mirroring, verbatim:
// data batches re-mirror the touched ids, a render copies every non-empty
// buffer, and the ENC-1680 hook re-mirrors anything a command changed.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include "dc_check.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr dc::Id BUF = 2300000;  // the id customer-layer's price line reuses

void writeU32LE(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int s = 0; s < 32; s += 8) out.push_back(static_cast<std::uint8_t>(v >> s));
}

std::vector<std::uint8_t> appendBatch(dc::Id id, std::uint32_t len, std::uint8_t fill) {
  std::vector<std::uint8_t> b;
  b.push_back(1);  // OP_APPEND
  writeU32LE(b, static_cast<std::uint32_t>(id));
  writeU32LE(b, 0);
  writeU32LE(b, len);
  b.insert(b.end(), len, fill);
  return b;
}

struct Engine {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::IngestProcessor ingest;
  dc::CpuBufferStore store;
  int hookCalls = 0;

  Engine() {
    cp.setIngestProcessor(&ingest);
    cp.setBufferBytesChangedHook([this](dc::Id id) {
      ++hookCalls;
      mirror(id);
    });
  }

  void mirror(dc::Id id) {
    const auto* d = ingest.getBufferData(id);
    auto n = ingest.getBufferSize(id);
    if (d && n > 0) store.setCpuData(id, d, n);
    else store.setCpuData(id, nullptr, 0);
  }

  // dc_engine_host.cpp applyDataBatch
  void batch(dc::Id id, std::uint32_t len, std::uint8_t fill) {
    auto b = appendBatch(id, len, fill);
    auto r = ingest.processBatch(b.data(), static_cast<std::uint32_t>(b.size()));
    for (dc::Id t : r.touchedBufferIds) mirror(t);
  }

  // dc_engine_host.cpp syncAllBuffers (runs before every render)
  void syncAll() {
    for (dc::Id id : scene.bufferIds()) {
      const auto* d = ingest.getBufferData(id);
      auto n = ingest.getBufferSize(id);
      if (d && n > 0) store.setCpuData(id, d, n);
    }
  }

  bool ok(const std::string& json) { return cp.applyJsonText(json).ok; }
  bool create(dc::Id id) {
    return ok(R"({"cmd":"createBuffer","id":)" + std::to_string(id) + R"(,"byteLength":0})");
  }
  bool del(dc::Id id) { return ok(R"({"cmd":"delete","id":)" + std::to_string(id) + "}"); }
};

// The ticket's acceptance criterion, extended per its comment: after delete and
// recreate the buffer is empty in the ingest store AND in the render store, and
// carries no cap.
void deleteThenRecreateStartsEmpty() {
  Engine e;
  DC_CHECK(e.create(BUF));
  DC_CHECK(e.ok(R"({"cmd":"bufferSetMaxBytes","bufferId":2300000,"maxBytes":64})"));
  e.batch(BUF, 48, 0xAB);
  e.syncAll();
  DC_CHECK(e.ingest.getBufferSize(BUF) == 48);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 48);
  const auto verBefore = e.store.getCpuDataVersion(BUF);

  DC_CHECK(e.del(BUF));
  DC_CHECK(!e.ingest.hasBuffer(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 0);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 0);
  // The render store is zeroed with a version BUMP, never an erase: a backend's
  // GPU cache keyed on (geometry, version) must see the change.
  DC_CHECK(e.store.getCpuDataVersion(BUF) > verBefore);

  DC_CHECK(e.create(BUF));
  e.syncAll();
  DC_CHECK(e.ingest.getBufferSize(BUF) == 0);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 0);
  DC_CHECK(e.ingest.getMaxBytes(BUF) == dc::IngestProcessor::DEFAULT_MAX_BYTES);

  // And the recreated buffer takes fresh data normally.
  e.batch(BUF, 16, 0xCD);
  e.syncAll();
  DC_CHECK(e.ingest.getBufferSize(BUF) == 16);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 16);
  DC_CHECK(e.store.getCpuData(BUF)[0] == 0xCD);
  std::printf("delete -> recreate: ingest 0 B, store 0 B, cap default  OK\n");
}

// keepLast {bytes:0} (the ENC-1620 workaround) used to empty ingest but leave
// the render store holding the old bytes.
void keepLastZeroReachesStore() {
  Engine e;
  DC_CHECK(e.create(BUF));
  e.batch(BUF, 32, 0x11);
  e.syncAll();
  DC_CHECK(e.ok(R"({"cmd":"bufferKeepLast","bufferId":2300000,"bytes":0})"));
  e.syncAll();
  DC_CHECK(e.ingest.getBufferSize(BUF) == 0);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 0);

  e.batch(BUF, 32, 0x22);
  DC_CHECK(e.ok(R"({"cmd":"bufferEvictFront","bufferId":2300000,"bytes":8})"));
  DC_CHECK(e.store.getCpuDataSize(BUF) == 24);
  std::printf("keepLast 0 / evictFront reach the render store  OK\n");
}

// A buffer written only into the render store (textSDF glyph runs) has no
// ingest entry; cache commands on it must not zero it.
void storeOnlyBufferUntouched() {
  Engine e;
  DC_CHECK(e.create(BUF));
  const float glyphs[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  e.store.setCpuData(BUF, glyphs, sizeof(glyphs));
  DC_CHECK(e.ok(R"({"cmd":"bufferKeepLast","bufferId":2300000,"bytes":0})"));
  DC_CHECK(e.ok(R"({"cmd":"bufferSetMaxBytes","bufferId":2300000,"maxBytes":4})"));
  // setMaxBytes has now created an EMPTY ingest entry; cache commands after it
  // must still leave the glyphs alone (review finding on the first cut).
  DC_CHECK(e.ok(R"({"cmd":"bufferKeepLast","bufferId":2300000,"bytes":0})"));
  DC_CHECK(e.ok(R"({"cmd":"bufferEvictFront","bufferId":2300000,"bytes":4})"));
  DC_CHECK(e.hookCalls == 0);
  DC_CHECK(e.store.getCpuDataSize(BUF) == sizeof(glyphs));
  std::printf("store-only buffer untouched by cache commands  OK\n");
}

// Inside beginFrame/commitFrame the delete is provisional: a rejected frame
// keeps the buffer, so it must keep the bytes too.
void rejectedFrameKeepsBytes() {
  Engine e;
  DC_CHECK(e.create(BUF));
  e.batch(BUF, 40, 0x33);
  DC_CHECK(e.ok(R"({"cmd":"beginFrame","frameId":7})"));
  DC_CHECK(e.del(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 40);  // not yet
  DC_CHECK(!e.ok(R"({"cmd":"commitFrame","frameId":8})"));  // mismatch: rejected
  DC_CHECK(e.scene.hasBuffer(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 40);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 40);

  DC_CHECK(e.ok(R"({"cmd":"beginFrame","frameId":9})"));
  DC_CHECK(e.del(BUF));
  DC_CHECK(e.ok(R"({"cmd":"commitFrame","frameId":9})"));
  DC_CHECK(!e.scene.hasBuffer(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 0);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 0);
  std::printf("frame: rejected delete keeps bytes, committed delete drops them  OK\n");
}

// Delete + recreate inside one frame, with data for the NEW buffer arriving
// before commit: the new bytes survive, the old ones never show.
void recreateInsideFrame() {
  Engine e;
  DC_CHECK(e.create(BUF));
  e.batch(BUF, 40, 0x44);
  DC_CHECK(e.ok(R"({"cmd":"beginFrame","frameId":3})"));
  DC_CHECK(e.del(BUF));
  DC_CHECK(e.create(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 0);
  e.batch(BUF, 12, 0x55);
  DC_CHECK(e.ok(R"({"cmd":"commitFrame","frameId":3})"));
  e.syncAll();
  DC_CHECK(e.ingest.getBufferSize(BUF) == 12);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 12);
  DC_CHECK(e.store.getCpuData(BUF)[0] == 0x55);
  std::printf("frame: delete + recreate keeps only the new bytes  OK\n");
}

// Delete + recreate inside a frame that is then REJECTED: the rollback restores
// the old buffer, so its bytes and cap must come back too (review finding).
void recreateInsideRejectedFrame() {
  Engine e;
  DC_CHECK(e.create(BUF));
  DC_CHECK(e.ok(R"({"cmd":"bufferSetMaxBytes","bufferId":2300000,"maxBytes":64})"));
  e.batch(BUF, 40, 0x66);
  DC_CHECK(e.ok(R"({"cmd":"beginFrame","frameId":3})"));
  DC_CHECK(e.del(BUF));
  DC_CHECK(e.create(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 0);
  DC_CHECK(!e.ok(R"({"cmd":"commitFrame","frameId":4})"));  // rejected
  e.syncAll();
  DC_CHECK(e.scene.hasBuffer(BUF));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 40);
  DC_CHECK(e.ingest.getMaxBytes(BUF) == 64);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 40);
  DC_CHECK(e.store.getCpuData(BUF)[0] == 0x66);

  // Same, rejected because a later command in the frame failed.
  DC_CHECK(e.ok(R"({"cmd":"beginFrame","frameId":5})"));
  DC_CHECK(e.del(BUF));
  DC_CHECK(e.create(BUF));
  DC_CHECK(!e.ok(R"({"cmd":"delete","id":999})"));  // fails -> frame failed
  DC_CHECK(!e.ok(R"({"cmd":"commitFrame","frameId":5})"));
  DC_CHECK(e.ingest.getBufferSize(BUF) == 40);
  DC_CHECK(e.store.getCpuDataSize(BUF) == 40);
  std::printf("frame: rejected delete + recreate restores old bytes and cap  OK\n");
}

}  // namespace

int main() {
  deleteThenRecreateStartsEmpty();
  keepLastZeroReachesStore();
  storeOnlyBufferUntouched();
  rejectedFrameKeepsBytes();
  recreateInsideFrame();
  recreateInsideRejectedFrame();
  std::printf("ENC-1680 PASS\n");
  return 0;
}
