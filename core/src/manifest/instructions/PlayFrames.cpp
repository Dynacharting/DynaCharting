// ENC-1795 — the `play` section and `play.frames@1` (category play): a view
// that plays frames along a declared time key (chart-fill SPEC
// specs/2026-12-01-chart-fill/SPEC.md D-z, Nick 2026-12-01 16:10Z, option A).
//
// A scrubbable view declares time as a KEY of its stream, bucketed at the frame
// rate (the key's compact step is one frame). This unit names the source and that
// key. The host binding then draws one frame at a time: the per-key merged state
// (ENC-1784, the higher watermark wins) of the rows whose key value is the
// frame's. Nothing else changes: the fill path, the merge and the region form are
// the same as for any keyed view — a region reply that fills earlier frames is
// merged like any other and those frames show it when played (one region form).
//
// The engine reads no clock (D-f). A frame moves only on data (until the host
// moves it, the view shows the newest frame held) or on a host input: seek,
// step, live (ManifestSceneBinding::setPlayInput). Pacing — how often a host
// steps — is the host's.
#include "Builtins.hpp"

#include <cstdio>
#include <cstdlib>

namespace dc {
namespace detail {

namespace {

ManifestResult finalizePlay(ManifestModel& m) {
  if (!m.play.declared) return {};
  // discover.bound@1 evicts rows of the source it bounds; a played source holds
  // every frame's merged state apart from the frame it draws, and eviction is
  // not defined over that state (LIMITATIONS.md DC-L-1795).
  if (const auto* d = m.findDiscover(m.play.sourceId); d && d->bounded) {
    return {ManifestStatus::BadParam,
            "play: " + d->boundPath + " evicts rows of source '" + m.play.sourceId +
                "', which " + m.play.instruction +
                " plays; a played source keeps every frame it has merged (drop the "
                "bound)",
            m.play.sourceId, "play"};
  }
  return {};
}

}  // namespace

void registerPlaySection(InstructionRegistry& r) {
  SectionDef s;
  s.key = "play";
  s.shape = SectionShape::Single;
  s.category = InstructionCategory::Play;
  s.prefix = "play";
  s.required = false;
  s.order = 70;  // after `discover` (60): the finalize reads its bounds
  s.unknownStatus = ManifestStatus::UnknownInstruction;
  s.finalize = finalizePlay;
  s.doc =
      "Play (optional): the view draws one frame at a time along a declared key "
      "of a KEYED stream (time, bucketed at the frame rate). Absent: every row "
      "held is drawn.";
  std::string err;
  if (!r.addSection(std::move(s), &err)) {
    std::fprintf(stderr, "dc: play section registration failed: %s\n", err.c_str());
    std::abort();
  }
}

void registerPlayFramesV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "play.frames";
  d.major = 1;
  d.category = InstructionCategory::Play;
  d.params = {
      ParamSpec::of("source", kParamString,
                    "The source.stream@1 source to play (its `id`). It must be KEYED "
                    "(it lists `keys`).")
          .reqId(),
      ParamSpec::of("key", kParamString,
                    "The stream key frames are played along: time, bucketed at the "
                    "frame rate. The stream's schema must declare it ORDERED with a "
                    "compact form; one compact step is one frame.")
          .reqId(),
  };
  d.references = {{"source", InstructionCategory::Data}};
  d.doc =
      "Play frames along a declared key. The view draws ONE frame at a time: the "
      "merged per-key state (the higher watermark wins) of the rows whose `key` "
      "value is the frame's, base + n * step for frame n. Every other key maps to "
      "space as the marks say. Frames are the key's compact steps, so a step with "
      "no rows is an empty frame. The engine reads no clock: until the host moves "
      "it the view shows the newest frame held, following the data; the host "
      "plays and scrubs with setPlayInput ({\"op\":\"step\",\"by\":k}, "
      "{\"op\":\"seek\",\"frame\":n}, {\"op\":\"live\"}) and reads playState. "
      "Records merged into any frame — live, or a region reply filling earlier "
      "frames — are what that frame shows when played. The fill path and the "
      "region form are unchanged (chart-fill SPEC D-z).";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-play-frames",
"data":{"sources":[{"id":"book","type":"stream","stream":"depth",
  "keys":["time","price","level"],"fields":["size"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[99,101],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"cells","type":"point","from":"book",
  "encoding":{"x":{"scale":"sx","field":"price"},"y":{"scale":"sy","field":"size"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":10}],
"follow":{"type":"follow.live@1"},
"play":{"type":"play.frames@1","source":"book","key":"time"}})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) -> ManifestResult {
    if (m.play.declared) {  // the section is Single; guards a List registration
      return {ManifestStatus::BadParam,
              n.where + ": the manifest already plays source '" + m.play.sourceId +
                  "'; a view plays one source"};
    }
    const std::string id = n.json["source"].GetString();
    const ManifestModel::Source* s = m.source(id);
    if (!s) {
      return {ManifestStatus::DanglingRef,
              n.where + ": source '" + id + "' is not a declared data source", id,
              "source"};
    }
    if (!s->keyed()) {
      return {ManifestStatus::BadParam,
              n.where + ": source '" + id +
                  "' is not KEYED (a source.stream@1 listing `keys`); frames are "
                  "played along a key of its stream",
              id, "source"};
    }
    m.play.declared = true;
    m.play.instruction = n.def.key();
    m.play.path = "play";
    m.play.sourceId = id;
    m.play.key = n.json["key"].GetString();
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
