#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/text/GlyphAtlas.hpp"
#include "dc/metadata/AnnotationStore.hpp"
#include "dc/event/EventBus.hpp"

#include "dc/pipelines/PipelineCatalog.hpp"
#include "dc/scene/Geometry.hpp"

#include <algorithm>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <string>
#include <vector>

namespace dc {

CommandProcessor::CommandProcessor(Scene& scene, ResourceRegistry& registry)
  : activeScene_(scene)
  , activeReg_(registry) {}

void CommandProcessor::setIngestProcessor(IngestProcessor* ingest) {
  ingest_ = ingest;
}

void CommandProcessor::setBufferBytesChangedHook(std::function<void(Id)> hook) {
  bufferBytesChanged_ = std::move(hook);
}

void CommandProcessor::notifyBufferBytesChanged(Id id) {
  if (bufferBytesChanged_) bufferBytesChanged_(id);
}

// ENC-1680: a deleted buffer's ingest entry (bytes + maxBytes cap) must go with
// it. Recipes reuse constant ids, so without this a recreated id started with
// the previous owner's bytes — customer-layer's second price-line view drew
// nothing because buffer 2300000 still held the first view's indices.
void CommandProcessor::dropDeletedBuffer(Id id) {
  if (ingest_) ingest_->removeBuffer(id);
  notifyBufferBytesChanged(id);
}

void CommandProcessor::rollBackRecreatedBuffers() {
  std::vector<std::pair<Id, IngestProcessor::BufferSnapshot>> recreated;
  recreated.swap(recreatedInFrame_);
  for (auto& [id, snap] : recreated) {
    if (ingest_) ingest_->restoreBuffer(id, std::move(snap));
    notifyBufferBytesChanged(id);
  }
}

void CommandProcessor::setGlyphAtlas(GlyphAtlas* atlas) {
  atlas_ = atlas;
}

void CommandProcessor::setAnnotationStore(AnnotationStore* store) {
  annotationStore_ = store;
}

void CommandProcessor::setEventBus(EventBus* bus) {
  eventBus_ = bus;
}

CmdResult CommandProcessor::fail(const std::string& code,
                                 const std::string& message,
                                 const std::string& detailsJson) {
  CmdResult r;
  r.ok = false;
  r.err.code = code;
  r.err.message = message;
  r.err.details = detailsJson.empty() ? "{}" : detailsJson;
  r.createdId = 0;
  return r;
}

const rapidjson::Value* CommandProcessor::getMember(const rapidjson::Value& obj, const char* key) {
  if (!obj.IsObject()) return nullptr;
  auto it = obj.FindMember(key);
  if (it == obj.MemberEnd()) return nullptr;
  return &it->value;
}

std::string CommandProcessor::getStringOrEmpty(const rapidjson::Value& obj, const char* key) {
  const auto* v = getMember(obj, key);
  if (!v) return {};
  if (v->IsString()) return v->GetString();
  return {};
}

Id CommandProcessor::getIdOrZero(const rapidjson::Value& obj, const char* key) {
  const auto* v = getMember(obj, key);
  if (!v) return 0;

  if (v->IsUint64()) return static_cast<Id>(v->GetUint64());
  if (v->IsInt64() && v->GetInt64() > 0) return static_cast<Id>(v->GetInt64());
  if (v->IsString()) return parseIdString(v->GetString());
  return 0;
}

std::uint64_t CommandProcessor::getU64OrZero(const rapidjson::Value& obj, const char* key) {
  const auto* v = getMember(obj, key);
  if (!v) return 0;
  if (v->IsUint64()) return v->GetUint64();
  if (v->IsInt64() && v->GetInt64() > 0) return static_cast<std::uint64_t>(v->GetInt64());
  return 0;
}

Scene& CommandProcessor::curScene() {
  return inFrame_ ? pendingScene_ : activeScene_;
}
ResourceRegistry& CommandProcessor::curReg() {
  return inFrame_ ? pendingReg_ : activeReg_;
}
const Scene& CommandProcessor::curScene() const {
  return inFrame_ ? pendingScene_ : activeScene_;
}
const ResourceRegistry& CommandProcessor::curReg() const {
  return inFrame_ ? pendingReg_ : activeReg_;
}

CmdResult CommandProcessor::rejectIfFrameFailed(const char* cmdName) const {
  if (inFrame_ && frameFailed_) {
    return fail("FRAME_REJECTED",
                std::string(cmdName) + ": frame already failed; no further commands accepted until commitFrame",
                std::string(R"({"pendingFrameId":)") + std::to_string(pendingFrameId_) + "}");
  }
  CmdResult ok;
  ok.ok = true;
  ok.createdId = 0;
  return ok;
}

CmdResult CommandProcessor::applyJsonText(const std::string& jsonText) {
  rapidjson::Document d;
  d.Parse(jsonText.c_str());

  if (d.HasParseError() || !d.IsObject()) {
    return fail("BAD_COMMAND", "CommandProcessor: invalid JSON object");
  }

  return applyJson(d);
}

CmdResult CommandProcessor::applyJson(const rapidjson::Value& obj) {
  const auto* cmdV = getMember(obj, "cmd");
  if (!cmdV || !cmdV->IsString()) {
    return fail("BAD_COMMAND", "Missing string field: cmd");
  }

  const std::string cmd = cmdV->GetString();

  // Always allow these (even if a frame already failed).
  if (cmd == "hello") return cmdHello(obj);
  if (cmd == "beginFrame") return cmdBeginFrame(obj);
  if (cmd == "commitFrame") return cmdCommitFrame(obj);

  // If a command fails inside a frame, reject subsequent commands to avoid “half-built” pending edits.
  // (Still no partial commit either way, but this keeps behavior strict + simple.)
  if (inFrame_ && frameFailed_) {
    return fail("FRAME_REJECTED",
                "frame already failed; only commitFrame is allowed",
                std::string(R"({"pendingFrameId":)") + std::to_string(pendingFrameId_) + "}");
  }

  CmdResult r;

  if (cmd == "createPane") r = cmdCreatePane(obj);
  else if (cmd == "createLayer") r = cmdCreateLayer(obj);
  else if (cmd == "createDrawItem") r = cmdCreateDrawItem(obj);
  else if (cmd == "delete") r = cmdDelete(obj);
  else if (cmd == "createBuffer") r = cmdCreateBuffer(obj);
  else if (cmd == "createGeometry") r = cmdCreateGeometry(obj);
  else if (cmd == "bindDrawItem") r = cmdBindDrawItem(obj);
  else if (cmd == "createTransform") r = cmdCreateTransform(obj);
  else if (cmd == "setTransform") r = cmdSetTransform(obj);
  else if (cmd == "attachTransform") r = cmdAttachTransform(obj);
  else if (cmd == "bufferSetMaxBytes") r = cmdBufferSetMaxBytes(obj);
  else if (cmd == "bufferEvictFront") r = cmdBufferEvictFront(obj);
  else if (cmd == "bufferKeepLast") r = cmdBufferKeepLast(obj);
  else if (cmd == "setDrawItemPipeline") r = cmdSetDrawItemPipeline(obj);
  else if (cmd == "setGeometryVertexCount") r = cmdSetGeometryVertexCount(obj);
  else if (cmd == "setGeometryBuffer") r = cmdSetGeometryBuffer(obj);
  else if (cmd == "ensureGlyphs") r = cmdEnsureGlyphs(obj);
  else if (cmd == "setDrawItemColor") r = cmdSetDrawItemColor(obj);
  else if (cmd == "setDrawItemStyle") r = cmdSetDrawItemStyle(obj);
  else if (cmd == "setPaneRegion") r = cmdSetPaneRegion(obj);
  else if (cmd == "setPaneClearColor") r = cmdSetPaneClearColor(obj);
  else if (cmd == "setGeometryBounds") r = cmdSetGeometryBounds(obj);
  else if (cmd == "setDrawItemVisible") r = cmdSetDrawItemVisible(obj);
  else if (cmd == "setGeometryIndexBuffer") r = cmdSetGeometryIndexBuffer(obj);
  else if (cmd == "setGeometryIndexCount") r = cmdSetGeometryIndexCount(obj);
  else if (cmd == "setDrawItemTexture") r = cmdSetDrawItemTexture(obj);
  else if (cmd == "setDrawItemAnchor") r = cmdSetDrawItemAnchor(obj);
  else if (cmd == "setAnnotation") r = cmdSetAnnotation(obj);
  else if (cmd == "removeAnnotation") r = cmdRemoveAnnotation(obj);
  else if (cmd == "setDrawItemGradient") r = cmdSetDrawItemGradient(obj);
  else {
    r = fail("UNKNOWN_COMMAND",
             "Unknown cmd",
             std::string(R"({"cmd":")") + cmd + R"("})");
  }

  // Transaction semantics: if we're in a frame and a command fails, mark frameFailed_.
  if (inFrame_ && !r.ok) {
    frameFailed_ = true;
  }

  return r;
}

// -------------------- D1.3 handlers --------------------

CmdResult CommandProcessor::cmdHello(const rapidjson::Value&) {
  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

CmdResult CommandProcessor::cmdBeginFrame(const rapidjson::Value& obj) {
  if (inFrame_) {
    return fail("BAD_COMMAND", "beginFrame: already in frame");
  }

  std::uint64_t requested = getU64OrZero(obj, "frameId");
  if (requested == 0) {
    requested = activeFrameId_ + 1;
  }

  // Snapshot active -> pending (transaction start)
  pendingScene_ = activeScene_;
  pendingReg_   = activeReg_;

  inFrame_ = true;
  frameFailed_ = false;
  pendingFrameId_ = requested;
  pendingDeletedBuffers_.clear();
  recreatedInFrame_.clear();

  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

CmdResult CommandProcessor::cmdCommitFrame(const rapidjson::Value& obj) {
  if (!inFrame_) {
    return fail("BAD_COMMAND", "commitFrame: not in frame");
  }

  std::uint64_t requested = getU64OrZero(obj, "frameId");
  if (requested != 0 && requested != pendingFrameId_) {
    // Frame id mismatch: do not commit.
    inFrame_ = false; // end frame (transaction closed)
    frameFailed_ = true;
    pendingDeletedBuffers_.clear();
    rollBackRecreatedBuffers();
    return fail("FRAME_REJECTED",
                "commitFrame: frameId mismatch",
                std::string(R"({"pendingFrameId":)") + std::to_string(pendingFrameId_) +
                  R"(,"commitFrameId":)" + std::to_string(requested) + "}");
  }

  if (frameFailed_) {
    inFrame_ = false; // end frame without commit
    pendingDeletedBuffers_.clear();
    rollBackRecreatedBuffers();
    return fail("FRAME_REJECTED",
                "commitFrame: frame failed; nothing committed",
                std::string(R"({"pendingFrameId":)") + std::to_string(pendingFrameId_) + "}");
  }

  // Atomic swap (single-threaded semantics here): pending -> active
  activeScene_ = pendingScene_;
  activeReg_   = pendingReg_;
  activeFrameId_ = pendingFrameId_;

  inFrame_ = false;

  // ENC-1680: the deletes are now real — drop their ingest bytes.
  std::vector<Id> deletedBuffers;
  deletedBuffers.swap(pendingDeletedBuffers_);
  for (Id bid : deletedBuffers) dropDeletedBuffer(bid);
  recreatedInFrame_.clear();  // committed: the old state is gone for good

  // D42: emit FrameCommitted
  if (eventBus_) {
    EventData ev;
    ev.type = EventType::FrameCommitted;
    ev.payload[0] = static_cast<double>(activeFrameId_);
    eventBus_->emit(ev);
  }

  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

CmdResult CommandProcessor::cmdCreatePane(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  Id id = getIdOrZero(obj, "id");
  if (id != 0) {
    if (!reg.reserve(id, ResourceKind::Pane)) {
      return fail("ID_TAKEN", "createPane: id already exists");
    }
  } else {
    id = reg.allocate(ResourceKind::Pane);
  }

  Pane p;
  p.id = id;
  p.name = getStringOrEmpty(obj, "name");
  scene.addPane(std::move(p));

  CmdResult r;
  r.ok = true;
  r.createdId = id;
  return r;
}

CmdResult CommandProcessor::cmdCreateLayer(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  const Id paneId = getIdOrZero(obj, "paneId");
  if (paneId == 0 || !scene.hasPane(paneId)) {
    return fail("VALIDATION_INVALID_PARENT",
                "createLayer: invalid paneId",
                std::string(R"({"field":"paneId","paneId":)") + std::to_string(paneId) + "}");
  }

  Id id = getIdOrZero(obj, "id");
  if (id != 0) {
    if (!reg.reserve(id, ResourceKind::Layer)) {
      return fail("ID_TAKEN", "createLayer: id already exists");
    }
  } else {
    id = reg.allocate(ResourceKind::Layer);
  }

  Layer l;
  l.id = id;
  l.paneId = paneId;
  l.name = getStringOrEmpty(obj, "name");
  scene.addLayer(std::move(l));

  CmdResult r;
  r.ok = true;
  r.createdId = id;
  return r;
}

CmdResult CommandProcessor::cmdCreateDrawItem(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  const Id layerId = getIdOrZero(obj, "layerId");
  if (layerId == 0 || !scene.hasLayer(layerId)) {
    return fail("VALIDATION_INVALID_PARENT",
                "createDrawItem: invalid layerId",
                std::string(R"({"field":"layerId","layerId":)") + std::to_string(layerId) + "}");
  }

  Id id = getIdOrZero(obj, "id");
  if (id != 0) {
    if (!reg.reserve(id, ResourceKind::DrawItem)) {
      return fail("ID_TAKEN", "createDrawItem: id already exists");
    }
  } else {
    id = reg.allocate(ResourceKind::DrawItem);
  }

  DrawItem d;
  d.id = id;
  d.layerId = layerId;
  d.name = getStringOrEmpty(obj, "name");
  scene.addDrawItem(std::move(d));

  CmdResult r;
  r.ok = true;
  r.createdId = id;
  return r;
}

CmdResult CommandProcessor::cmdDelete(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  const Id id = getIdOrZero(obj, "id");
  if (id == 0) {
    return fail("BAD_COMMAND", "delete: missing/invalid id");
  }

  if (!reg.exists(id)) {
    return fail("NOT_FOUND",
                "delete: id does not exist",
                std::string(R"({"id":)") + std::to_string(id) + "}");
  }

  const auto kind = reg.kindOf(id);

  std::vector<Id> deleted;
  switch (kind) {
    case ResourceKind::Pane:
      deleted = scene.deletePane(id);
      break;
    case ResourceKind::Layer:
      deleted = scene.deleteLayer(id);
      break;
    case ResourceKind::DrawItem:
      deleted = scene.deleteDrawItem(id);
      break;
    case ResourceKind::Buffer:
      deleted = scene.deleteBuffer(id);
      break;
    case ResourceKind::Geometry:
      deleted = scene.deleteGeometry(id);
      break;
    case ResourceKind::Transform:
      deleted = scene.deleteTransform(id);
      break;
    default:
      deleted.clear();
      break;
  }

  if (deleted.empty()) {
    return fail("DELETE_FAILED",
                "delete: failed",
                std::string(R"({"id":)") + std::to_string(id) + "}");
  }

  for (Id did : deleted) {
    const bool wasBuffer = reg.kindOf(did) == ResourceKind::Buffer;
    reg.release(did);
    if (wasBuffer) {
      if (inFrame_) pendingDeletedBuffers_.push_back(did);
      else dropDeletedBuffer(did);
    }
  }

  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

// -------------------- triSolid plumbing --------------------

CmdResult CommandProcessor::cmdCreateBuffer(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  const auto* bl = getMember(obj, "byteLength");
  if (!bl || !bl->IsUint()) {
    return fail("BAD_COMMAND", "createBuffer: missing uint byteLength");
  }

  Id id = getIdOrZero(obj, "id");
  if (id != 0) {
    if (!reg.reserve(id, ResourceKind::Buffer)) {
      return fail("ID_TAKEN", "createBuffer: id already exists");
    }
  } else {
    id = reg.allocate(ResourceKind::Buffer);
  }

  // ENC-1680: deleted and recreated inside one frame — the new buffer must not
  // see the old bytes even before commit, and commit must not then wipe bytes
  // that arrive for the NEW buffer. Drop now (keeping a snapshot in case the
  // frame is rejected) and stop tracking it as a pending delete.
  if (inFrame_) {
    auto it = std::find(pendingDeletedBuffers_.begin(),
                        pendingDeletedBuffers_.end(), id);
    if (it != pendingDeletedBuffers_.end()) {
      pendingDeletedBuffers_.erase(it);
      IngestProcessor::BufferSnapshot snap;
      if (ingest_) snap = ingest_->takeBuffer(id);
      recreatedInFrame_.emplace_back(id, std::move(snap));
      notifyBufferBytesChanged(id);
    }
  }

  Buffer b;
  b.id = id;
  b.byteLength = bl->GetUint();
  scene.addBuffer(std::move(b));

  CmdResult r;
  r.ok = true;
  r.createdId = id;
  return r;
}

CmdResult CommandProcessor::cmdCreateGeometry(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  const Id vb = getIdOrZero(obj, "vertexBufferId");
  if (vb == 0 || !scene.hasBuffer(vb)) {
    return fail("MISSING_BUFFER",
                "createGeometry: invalid vertexBufferId",
                std::string(R"({"field":"vertexBufferId","vertexBufferId":)") + std::to_string(vb) + "}");
  }

  const auto* vc = getMember(obj, "vertexCount");
  if (!vc || !vc->IsUint()) {
    return fail("BAD_COMMAND", "createGeometry: missing uint vertexCount");
  }

  VertexFormat fmt = VertexFormat::Pos2_Clip;
  if (const auto* f = getMember(obj, "format"); f && f->IsString()) {
    const std::string s = f->GetString();
    if (s == "pos2_clip")     fmt = VertexFormat::Pos2_Clip;
    else if (s == "rect4")    fmt = VertexFormat::Rect4;
    else if (s == "candle6")  fmt = VertexFormat::Candle6;
    else if (s == "glyph8")   fmt = VertexFormat::Glyph8;
    else if (s == "pos2_alpha")  fmt = VertexFormat::Pos2Alpha;
    else if (s == "pos2_color4") fmt = VertexFormat::Pos2Color4;
    else if (s == "pos2_uv4")   fmt = VertexFormat::Pos2Uv4;
    else if (s == "rect4_color") fmt = VertexFormat::Rect4Color;
    else if (s == "point4_color") fmt = VertexFormat::Point4Color;
    else {
      return fail("UNSUPPORTED_VERTEX_FORMAT",
                  "createGeometry: unknown format",
                  std::string(R"({"format":")") + s + R"("})");
    }
  }

  Id id = getIdOrZero(obj, "id");
  if (id != 0) {
    if (!reg.reserve(id, ResourceKind::Geometry)) {
      return fail("ID_TAKEN", "createGeometry: id already exists");
    }
  } else {
    id = reg.allocate(ResourceKind::Geometry);
  }

  Geometry g;
  g.id = id;
  g.vertexBufferId = vb;
  g.format = fmt;
  g.vertexCount = vc->GetUint();

  // Optional index buffer (D26)
  Id ib = getIdOrZero(obj, "indexBufferId");
  if (ib != 0) {
    if (!scene.hasBuffer(ib)) {
      return fail("MISSING_BUFFER",
                  "createGeometry: invalid indexBufferId",
                  std::string(R"({"field":"indexBufferId","indexBufferId":)") + std::to_string(ib) + "}");
    }
    g.indexBufferId = ib;
  }
  if (const auto* ic = getMember(obj, "indexCount"); ic && ic->IsUint()) {
    g.indexCount = ic->GetUint();
  }

  scene.addGeometry(std::move(g));

  CmdResult r;
  r.ok = true;
  r.createdId = id;
  return r;
}

CmdResult CommandProcessor::cmdBindDrawItem(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "bindDrawItem: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM",
                "bindDrawItem: drawItemId does not exist",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  const std::string pipeline = getStringOrEmpty(obj, "pipeline");
  if (pipeline.empty()) {
    return fail("BAD_COMMAND", "bindDrawItem: missing pipeline");
  }

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId == 0) {
    return fail("BAD_COMMAND", "bindDrawItem: missing geometryId");
  }

  di->pipeline = pipeline;
  di->geometryId = geomId;

  // Core validation required by deliverable
  return validateDrawItem(*di);
}

CmdResult CommandProcessor::validateDrawItem(const DrawItem& di) const {
  const PipelineSpec* spec = catalog_.find(di.pipeline);
  if (!spec) {
    return fail("UNKNOWN_PIPELINE",
                "drawItem pipeline not found",
                std::string(R"({"pipeline":")") + di.pipeline + R"("})");
  }

  if (di.geometryId == 0) {
    return fail("VALIDATION_MISSING_GEOMETRY",
                "drawItem must bind geometryId",
                std::string(R"({"drawItemId":)") + std::to_string(di.id) + "}");
  }

  const Geometry* g = curScene().getGeometry(di.geometryId);
  if (!g) {
    return fail("VALIDATION_BAD_GEOMETRY",
                "drawItem geometryId does not exist",
                std::string(R"({"geometryId":)") + std::to_string(di.geometryId) + "}");
  }

  const Buffer* b = curScene().getBuffer(g->vertexBufferId);
  if (!b) {
    return fail("VALIDATION_MISSING_BUFFER",
                "geometry must reference an existing vertexBufferId",
                std::string(R"({"vertexBufferId":)") + std::to_string(g->vertexBufferId) + "}");
  }

  if (g->format != spec->requiredVertexFormat) {
    return fail("VALIDATION_VERTEX_FORMAT_MISMATCH",
                "geometry vertex format does not match pipeline requirement",
                std::string(R"({"pipeline":")") + di.pipeline +
                  R"(","required":")" + toString(spec->requiredVertexFormat) +
                  R"(","got":")" + toString(g->format) + R"("})");
  }

  // Pipeline-aware vertex count validation
  bool vcOk = true;
  std::string vcMsg;
  switch (spec->drawMode) {
    case DrawMode::Triangles:
      vcOk = (g->vertexCount % 3u) == 0u;
      vcMsg = "vertexCount must be multiple of 3 for triangle pipelines";
      break;
    case DrawMode::Lines:
      vcOk = (g->vertexCount % 2u) == 0u;
      vcMsg = "vertexCount must be multiple of 2 for line pipelines";
      break;
    case DrawMode::Points:
    case DrawMode::InstancedTriangles:
      vcOk = g->vertexCount >= 1u;
      vcMsg = "vertexCount must be >= 1";
      break;
  }
  if (!vcOk) {
    return fail("VALIDATION_BAD_VERTEX_COUNT", vcMsg,
                std::string(R"({"vertexCount":)") + std::to_string(g->vertexCount) + "}");
  }

  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

// -------------------- Transforms --------------------

float CommandProcessor::getFloatOr(const rapidjson::Value& obj, const char* key, float def) {
  const auto* v = getMember(obj, key);
  if (!v) return def;
  if (v->IsFloat() || v->IsDouble()) return static_cast<float>(v->GetDouble());
  if (v->IsInt()) return static_cast<float>(v->GetInt());
  return def;
}

CmdResult CommandProcessor::cmdCreateTransform(const rapidjson::Value& obj) {
  Scene& scene = curScene();
  ResourceRegistry& reg = curReg();

  Id id = getIdOrZero(obj, "id");
  if (id != 0) {
    if (!reg.reserve(id, ResourceKind::Transform)) {
      return fail("ID_TAKEN", "createTransform: id already exists");
    }
  } else {
    id = reg.allocate(ResourceKind::Transform);
  }

  Transform t;
  t.id = id;
  // identity params by default
  recomputeMat3(t);
  scene.addTransform(std::move(t));

  CmdResult r;
  r.ok = true;
  r.createdId = id;
  return r;
}

CmdResult CommandProcessor::cmdSetTransform(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id id = getIdOrZero(obj, "id");
  if (id == 0) {
    return fail("BAD_COMMAND", "setTransform: missing/invalid id");
  }

  Transform* t = scene.getTransformMutable(id);
  if (!t) {
    return fail("NOT_FOUND", "setTransform: transform not found",
                std::string(R"({"id":)") + std::to_string(id) + "}");
  }

  // Merge only provided fields
  t->params.tx = getFloatOr(obj, "tx", t->params.tx);
  t->params.ty = getFloatOr(obj, "ty", t->params.ty);
  t->params.sx = getFloatOr(obj, "sx", t->params.sx);
  t->params.sy = getFloatOr(obj, "sy", t->params.sy);
  recomputeMat3(*t);

  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

CmdResult CommandProcessor::cmdAttachTransform(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "attachTransform: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "attachTransform: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  const Id transformId = getIdOrZero(obj, "transformId");
  // 0 = detach
  if (transformId != 0 && !scene.hasTransform(transformId)) {
    return fail("NOT_FOUND", "attachTransform: transformId not found",
                std::string(R"({"transformId":)") + std::to_string(transformId) + "}");
  }

  di->transformId = transformId;

  CmdResult r;
  r.ok = true;
  r.createdId = 0;
  return r;
}

// -------------------- Buffer cache commands --------------------

CmdResult CommandProcessor::cmdBufferSetMaxBytes(const rapidjson::Value& obj) {
  if (!ingest_) {
    return fail("NO_INGEST", "bufferSetMaxBytes: no IngestProcessor attached");
  }
  const Id bufferId = getIdOrZero(obj, "bufferId");
  if (bufferId == 0) {
    return fail("BAD_COMMAND", "bufferSetMaxBytes: missing/invalid bufferId");
  }
  const auto* mb = getMember(obj, "maxBytes");
  if (!mb || !mb->IsUint()) {
    return fail("BAD_COMMAND", "bufferSetMaxBytes: missing uint maxBytes");
  }
  // ENC-1680: re-mirror only when ingest bytes actually changed. setMaxBytes
  // can create an EMPTY entry, and zeroing a store-only buffer (textSDF glyphs
  // are written straight into the render store) would erase it.
  const std::uint32_t before = ingest_->getBufferSize(bufferId);
  ingest_->setMaxBytes(bufferId, mb->GetUint());
  if (ingest_->getBufferSize(bufferId) != before) notifyBufferBytesChanged(bufferId);

  // D42: emit DataChanged
  if (eventBus_) {
    EventData ev;
    ev.type = EventType::DataChanged;
    ev.targetId = bufferId;
    eventBus_->emit(ev);
  }

  CmdResult r;
  r.ok = true;
  return r;
}

CmdResult CommandProcessor::cmdBufferEvictFront(const rapidjson::Value& obj) {
  if (!ingest_) {
    return fail("NO_INGEST", "bufferEvictFront: no IngestProcessor attached");
  }
  const Id bufferId = getIdOrZero(obj, "bufferId");
  if (bufferId == 0) {
    return fail("BAD_COMMAND", "bufferEvictFront: missing/invalid bufferId");
  }
  const auto* b = getMember(obj, "bytes");
  if (!b || !b->IsUint()) {
    return fail("BAD_COMMAND", "bufferEvictFront: missing uint bytes");
  }
  const std::uint32_t before = ingest_->getBufferSize(bufferId);  // ENC-1680
  ingest_->evictFront(bufferId, b->GetUint());
  if (ingest_->getBufferSize(bufferId) != before) notifyBufferBytesChanged(bufferId);

  // D42: emit DataChanged
  if (eventBus_) {
    EventData ev;
    ev.type = EventType::DataChanged;
    ev.targetId = bufferId;
    eventBus_->emit(ev);
  }

  CmdResult r;
  r.ok = true;
  return r;
}

CmdResult CommandProcessor::cmdBufferKeepLast(const rapidjson::Value& obj) {
  if (!ingest_) {
    return fail("NO_INGEST", "bufferKeepLast: no IngestProcessor attached");
  }
  const Id bufferId = getIdOrZero(obj, "bufferId");
  if (bufferId == 0) {
    return fail("BAD_COMMAND", "bufferKeepLast: missing/invalid bufferId");
  }
  const auto* b = getMember(obj, "bytes");
  if (!b || !b->IsUint()) {
    return fail("BAD_COMMAND", "bufferKeepLast: missing uint bytes");
  }
  const std::uint32_t before = ingest_->getBufferSize(bufferId);  // ENC-1680
  ingest_->keepLast(bufferId, b->GetUint());
  if (ingest_->getBufferSize(bufferId) != before) notifyBufferBytesChanged(bufferId);

  // D42: emit DataChanged
  if (eventBus_) {
    EventData ev;
    ev.type = EventType::DataChanged;
    ev.targetId = bufferId;
    eventBus_->emit(ev);
  }

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Draw item mutation --------------------

CmdResult CommandProcessor::cmdSetDrawItemPipeline(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemPipeline: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemPipeline: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  const std::string pipeline = getStringOrEmpty(obj, "pipeline");
  if (!pipeline.empty()) {
    di->pipeline = pipeline;
  }

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId != 0) {
    di->geometryId = geomId;
  }

  if (!di->pipeline.empty() && di->geometryId != 0) {
    return validateDrawItem(*di);
  }

  CmdResult r;
  r.ok = true;
  return r;
}

CmdResult CommandProcessor::cmdSetGeometryVertexCount(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId == 0) {
    return fail("BAD_COMMAND", "setGeometryVertexCount: missing/invalid geometryId");
  }

  Geometry* g = scene.getGeometryMutable(geomId);
  if (!g) {
    return fail("NOT_FOUND", "setGeometryVertexCount: geometryId not found",
                std::string(R"({"geometryId":)") + std::to_string(geomId) + "}");
  }

  const auto* vc = getMember(obj, "vertexCount");
  if (!vc || !vc->IsUint()) {
    return fail("BAD_COMMAND", "setGeometryVertexCount: missing uint vertexCount");
  }

  g->vertexCount = vc->GetUint();

  CmdResult r;
  r.ok = true;
  return r;
}

CmdResult CommandProcessor::cmdSetGeometryBuffer(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId == 0) {
    return fail("BAD_COMMAND", "setGeometryBuffer: missing/invalid geometryId");
  }

  Geometry* g = scene.getGeometryMutable(geomId);
  if (!g) {
    return fail("NOT_FOUND", "setGeometryBuffer: geometryId not found",
                std::string(R"({"geometryId":)") + std::to_string(geomId) + "}");
  }

  const Id vb = getIdOrZero(obj, "vertexBufferId");
  if (vb == 0 || !scene.hasBuffer(vb)) {
    return fail("MISSING_BUFFER", "setGeometryBuffer: invalid vertexBufferId",
                std::string(R"({"vertexBufferId":)") + std::to_string(vb) + "}");
  }

  g->vertexBufferId = vb;

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Glyph atlas commands --------------------

CmdResult CommandProcessor::cmdEnsureGlyphs(const rapidjson::Value& obj) {
  if (!atlas_) {
    return fail("NO_ATLAS", "ensureGlyphs: no GlyphAtlas attached");
  }

  const std::string text = getStringOrEmpty(obj, "text");
  if (text.empty()) {
    return fail("BAD_COMMAND", "ensureGlyphs: missing/empty text field");
  }

  // Extract unique codepoints (ASCII for now)
  std::vector<std::uint32_t> cps;
  for (unsigned char ch : text) {
    cps.push_back(static_cast<std::uint32_t>(ch));
  }

  atlas_->ensureGlyphs(cps.data(), static_cast<std::uint32_t>(cps.size()));

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Draw item color --------------------

CmdResult CommandProcessor::cmdSetDrawItemColor(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemColor: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemColor: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  di->color[0] = getFloatOr(obj, "r", di->color[0]);
  di->color[1] = getFloatOr(obj, "g", di->color[1]);
  di->color[2] = getFloatOr(obj, "b", di->color[2]);
  di->color[3] = getFloatOr(obj, "a", di->color[3]);

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Pane region --------------------

CmdResult CommandProcessor::cmdSetPaneRegion(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id id = getIdOrZero(obj, "id");
  if (id == 0) {
    return fail("BAD_COMMAND", "setPaneRegion: missing/invalid id");
  }

  Pane* pane = scene.getPaneMutable(id);
  if (!pane) {
    return fail("NOT_FOUND", "setPaneRegion: pane not found",
                std::string(R"({"id":)") + std::to_string(id) + "}");
  }

  pane->region.clipYMin = getFloatOr(obj, "clipYMin", pane->region.clipYMin);
  pane->region.clipYMax = getFloatOr(obj, "clipYMax", pane->region.clipYMax);
  pane->region.clipXMin = getFloatOr(obj, "clipXMin", pane->region.clipXMin);
  pane->region.clipXMax = getFloatOr(obj, "clipXMax", pane->region.clipXMax);

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Draw item style (D10.1) --------------------

CmdResult CommandProcessor::cmdSetDrawItemStyle(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemStyle: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemStyle: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  // Merge only provided fields. The primary color accepts both the short
  // r/g/b/a keys and the colorR/colorG/colorB/colorA form (mirroring the
  // colorUp*/colorDown* candle keys below), so a caller that uses the explicit
  // "color*" naming for all three colors reaches di->color too.
  di->color[0] = getFloatOr(obj, "r", getFloatOr(obj, "colorR", di->color[0]));
  di->color[1] = getFloatOr(obj, "g", getFloatOr(obj, "colorG", di->color[1]));
  di->color[2] = getFloatOr(obj, "b", getFloatOr(obj, "colorB", di->color[2]));
  di->color[3] = getFloatOr(obj, "a", getFloatOr(obj, "colorA", di->color[3]));

  di->colorUp[0] = getFloatOr(obj, "colorUpR", di->colorUp[0]);
  di->colorUp[1] = getFloatOr(obj, "colorUpG", di->colorUp[1]);
  di->colorUp[2] = getFloatOr(obj, "colorUpB", di->colorUp[2]);
  di->colorUp[3] = getFloatOr(obj, "colorUpA", di->colorUp[3]);

  di->colorDown[0] = getFloatOr(obj, "colorDownR", di->colorDown[0]);
  di->colorDown[1] = getFloatOr(obj, "colorDownG", di->colorDown[1]);
  di->colorDown[2] = getFloatOr(obj, "colorDownB", di->colorDown[2]);
  di->colorDown[3] = getFloatOr(obj, "colorDownA", di->colorDown[3]);

  di->pointSize = getFloatOr(obj, "pointSize", di->pointSize);
  di->lineWidth = getFloatOr(obj, "lineWidth", di->lineWidth);

  // D28 visual primitives
  di->dashLength   = getFloatOr(obj, "dashLength",   di->dashLength);
  di->gapLength    = getFloatOr(obj, "gapLength",    di->gapLength);
  di->cornerRadius = getFloatOr(obj, "cornerRadius", di->cornerRadius);

  // D29.1: blend mode
  if (const auto* bm = getMember(obj, "blendMode"); bm && bm->IsString()) {
    const std::string s = bm->GetString();
    if (s == "normal")        di->blendMode = BlendMode::Normal;
    else if (s == "additive") di->blendMode = BlendMode::Additive;
    else if (s == "multiply") di->blendMode = BlendMode::Multiply;
    else if (s == "screen")   di->blendMode = BlendMode::Screen;
  }

  // D29.2: clipping masks
  if (const auto* cs = getMember(obj, "isClipSource"); cs && cs->IsBool()) {
    di->isClipSource = cs->GetBool();
  }
  if (const auto* cm = getMember(obj, "useClipMask"); cm && cm->IsBool()) {
    di->useClipMask = cm->GetBool();
  }

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Pane clear color (D10.4) --------------------

CmdResult CommandProcessor::cmdSetPaneClearColor(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id id = getIdOrZero(obj, "id");
  if (id == 0) {
    return fail("BAD_COMMAND", "setPaneClearColor: missing/invalid id");
  }

  Pane* pane = scene.getPaneMutable(id);
  if (!pane) {
    return fail("NOT_FOUND", "setPaneClearColor: pane not found",
                std::string(R"({"id":)") + std::to_string(id) + "}");
  }

  // D77: optional "enabled" field to disable clear color
  if (const auto* en = getMember(obj, "enabled"); en && en->IsBool() && !en->GetBool()) {
    pane->hasClearColor = false;
  } else {
    pane->clearColor[0] = getFloatOr(obj, "r", pane->clearColor[0]);
    pane->clearColor[1] = getFloatOr(obj, "g", pane->clearColor[1]);
    pane->clearColor[2] = getFloatOr(obj, "b", pane->clearColor[2]);
    pane->clearColor[3] = getFloatOr(obj, "a", pane->clearColor[3]);
    pane->hasClearColor = true;
  }

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Geometry bounds (D10.5) --------------------

CmdResult CommandProcessor::cmdSetGeometryBounds(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId == 0) {
    return fail("BAD_COMMAND", "setGeometryBounds: missing/invalid geometryId");
  }

  Geometry* g = scene.getGeometryMutable(geomId);
  if (!g) {
    return fail("NOT_FOUND", "setGeometryBounds: geometryId not found",
                std::string(R"({"geometryId":)") + std::to_string(geomId) + "}");
  }

  g->boundsMin[0] = getFloatOr(obj, "minX", g->boundsMin[0]);
  g->boundsMin[1] = getFloatOr(obj, "minY", g->boundsMin[1]);
  g->boundsMax[0] = getFloatOr(obj, "maxX", g->boundsMax[0]);
  g->boundsMax[1] = getFloatOr(obj, "maxY", g->boundsMax[1]);
  g->boundsValid = true;

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- DrawItem visibility (D14.2) --------------------

CmdResult CommandProcessor::cmdSetDrawItemVisible(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemVisible: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemVisible: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  const auto* v = getMember(obj, "visible");
  if (!v || !v->IsBool()) {
    return fail("BAD_COMMAND", "setDrawItemVisible: missing bool visible");
  }

  di->visible = v->GetBool();

  // D42: emit DrawItemVisibilityChanged
  if (eventBus_) {
    EventData ev;
    ev.type = EventType::DrawItemVisibilityChanged;
    ev.targetId = drawItemId;
    ev.payload[0] = di->visible ? 1.0 : 0.0;
    eventBus_->emit(ev);
  }

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Geometry index buffer (D26) --------------------

CmdResult CommandProcessor::cmdSetGeometryIndexBuffer(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId == 0) {
    return fail("BAD_COMMAND", "setGeometryIndexBuffer: missing/invalid geometryId");
  }

  Geometry* g = scene.getGeometryMutable(geomId);
  if (!g) {
    return fail("NOT_FOUND", "setGeometryIndexBuffer: geometryId not found",
                std::string(R"({"geometryId":)") + std::to_string(geomId) + "}");
  }

  const Id ib = getIdOrZero(obj, "indexBufferId");
  if (ib != 0 && !scene.hasBuffer(ib)) {
    return fail("MISSING_BUFFER", "setGeometryIndexBuffer: invalid indexBufferId",
                std::string(R"({"indexBufferId":)") + std::to_string(ib) + "}");
  }

  g->indexBufferId = ib; // 0 = detach

  CmdResult r;
  r.ok = true;
  return r;
}

CmdResult CommandProcessor::cmdSetGeometryIndexCount(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id geomId = getIdOrZero(obj, "geometryId");
  if (geomId == 0) {
    return fail("BAD_COMMAND", "setGeometryIndexCount: missing/invalid geometryId");
  }

  Geometry* g = scene.getGeometryMutable(geomId);
  if (!g) {
    return fail("NOT_FOUND", "setGeometryIndexCount: geometryId not found",
                std::string(R"({"geometryId":)") + std::to_string(geomId) + "}");
  }

  const auto* ic = getMember(obj, "indexCount");
  if (!ic || !ic->IsUint()) {
    return fail("BAD_COMMAND", "setGeometryIndexCount: missing uint indexCount");
  }

  g->indexCount = ic->GetUint();

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Draw item texture (D36) --------------------

CmdResult CommandProcessor::cmdSetDrawItemTexture(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemTexture: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemTexture: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  const auto* tid = getMember(obj, "textureId");
  if (!tid || !tid->IsUint()) {
    return fail("BAD_COMMAND", "setDrawItemTexture: missing uint textureId");
  }

  di->textureId = tid->GetUint();

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Draw item anchor (D37) --------------------

CmdResult CommandProcessor::cmdSetDrawItemAnchor(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemAnchor: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemAnchor: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  // Parse anchor point string
  const std::string anchor = getStringOrEmpty(obj, "anchor");
  if (!anchor.empty()) {
    std::uint8_t ap = 0;
    if (anchor == "topLeft")           ap = 0;
    else if (anchor == "topCenter")    ap = 1;
    else if (anchor == "topRight")     ap = 2;
    else if (anchor == "middleLeft")   ap = 3;
    else if (anchor == "center")       ap = 4;
    else if (anchor == "middleRight")  ap = 5;
    else if (anchor == "bottomLeft")   ap = 6;
    else if (anchor == "bottomCenter") ap = 7;
    else if (anchor == "bottomRight")  ap = 8;
    di->anchorPoint = ap;
    di->hasAnchor = true;
  }

  di->anchorOffsetX = getFloatOr(obj, "offsetX", di->anchorOffsetX);
  di->anchorOffsetY = getFloatOr(obj, "offsetY", di->anchorOffsetY);

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Annotations (D40) --------------------

CmdResult CommandProcessor::cmdSetAnnotation(const rapidjson::Value& obj) {
  if (!annotationStore_) {
    return fail("NO_ANNOTATION_STORE", "setAnnotation: no AnnotationStore attached");
  }

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setAnnotation: missing/invalid drawItemId");
  }

  const std::string role = getStringOrEmpty(obj, "role");
  const std::string label = getStringOrEmpty(obj, "label");
  const std::string value = getStringOrEmpty(obj, "value");

  annotationStore_->set(drawItemId, role, label, value);

  CmdResult r;
  r.ok = true;
  return r;
}

CmdResult CommandProcessor::cmdRemoveAnnotation(const rapidjson::Value& obj) {
  if (!annotationStore_) {
    return fail("NO_ANNOTATION_STORE", "removeAnnotation: no AnnotationStore attached");
  }

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "removeAnnotation: missing/invalid drawItemId");
  }

  annotationStore_->remove(drawItemId);

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Draw item gradient (D46) --------------------

CmdResult CommandProcessor::cmdSetDrawItemGradient(const rapidjson::Value& obj) {
  Scene& scene = curScene();

  const Id drawItemId = getIdOrZero(obj, "drawItemId");
  if (drawItemId == 0) {
    return fail("BAD_COMMAND", "setDrawItemGradient: missing/invalid drawItemId");
  }

  DrawItem* di = scene.getDrawItemMutable(drawItemId);
  if (!di) {
    return fail("MISSING_DRAWITEM", "setDrawItemGradient: drawItemId not found",
                std::string(R"({"drawItemId":)") + std::to_string(drawItemId) + "}");
  }

  // Parse gradient type
  const std::string typeStr = getStringOrEmpty(obj, "type");
  if (!typeStr.empty()) {
    if (typeStr == "none")         di->gradientType = 0;
    else if (typeStr == "linear")  di->gradientType = 1;
    else if (typeStr == "radial")  di->gradientType = 2;
  }

  di->gradientAngle = getFloatOr(obj, "angle", di->gradientAngle);

  // Parse color0
  if (const auto* c0 = getMember(obj, "color0"); c0 && c0->IsObject()) {
    di->gradientColor0[0] = getFloatOr(*c0, "r", di->gradientColor0[0]);
    di->gradientColor0[1] = getFloatOr(*c0, "g", di->gradientColor0[1]);
    di->gradientColor0[2] = getFloatOr(*c0, "b", di->gradientColor0[2]);
    di->gradientColor0[3] = getFloatOr(*c0, "a", di->gradientColor0[3]);
  }

  // Parse color1
  if (const auto* c1 = getMember(obj, "color1"); c1 && c1->IsObject()) {
    di->gradientColor1[0] = getFloatOr(*c1, "r", di->gradientColor1[0]);
    di->gradientColor1[1] = getFloatOr(*c1, "g", di->gradientColor1[1]);
    di->gradientColor1[2] = getFloatOr(*c1, "b", di->gradientColor1[2]);
    di->gradientColor1[3] = getFloatOr(*c1, "a", di->gradientColor1[3]);
  }

  // Parse center
  if (const auto* ctr = getMember(obj, "center"); ctr && ctr->IsObject()) {
    di->gradientCenter[0] = getFloatOr(*ctr, "x", di->gradientCenter[0]);
    di->gradientCenter[1] = getFloatOr(*ctr, "y", di->gradientCenter[1]);
  }

  di->gradientRadius = getFloatOr(obj, "radius", di->gradientRadius);

  CmdResult r;
  r.ok = true;
  return r;
}

// -------------------- Query --------------------

std::string CommandProcessor::listResourcesJson() const {
  // Important: list ACTIVE resources (renderer-visible), even if we're in a pending frame.
  rapidjson::StringBuffer sb;
  rapidjson::Writer<rapidjson::StringBuffer> w(sb);

  w.StartObject();

  w.Key("panes");
  w.StartArray();
  for (Id id : activeReg_.list(ResourceKind::Pane)) w.Uint64(id);
  w.EndArray();

  w.Key("layers");
  w.StartArray();
  for (Id id : activeReg_.list(ResourceKind::Layer)) w.Uint64(id);
  w.EndArray();

  w.Key("drawItems");
  w.StartArray();
  for (Id id : activeReg_.list(ResourceKind::DrawItem)) w.Uint64(id);
  w.EndArray();

  w.Key("buffers");
  w.StartArray();
  for (Id id : activeReg_.list(ResourceKind::Buffer)) w.Uint64(id);
  w.EndArray();

  w.Key("geometries");
  w.StartArray();
  for (Id id : activeReg_.list(ResourceKind::Geometry)) w.Uint64(id);
  w.EndArray();

  w.Key("transforms");
  w.StartArray();
  for (Id id : activeReg_.list(ResourceKind::Transform)) w.Uint64(id);
  w.EndArray();

  w.Key("activeFrameId");
  w.Uint64(activeFrameId_);

  w.Key("inFrame");
  w.Bool(inFrame_);

  w.Key("pendingFrameId");
  w.Uint64(inFrame_ ? pendingFrameId_ : 0);

  w.Key("frameFailed");
  w.Bool(inFrame_ ? frameFailed_ : false);

  w.EndObject();

  return sb.GetString();
}

} // namespace dc
