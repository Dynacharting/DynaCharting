// ENC-1691 — the common v0 mark parse. See MarkV0.hpp.
#include "MarkV0.hpp"

namespace dc {
namespace detail {

namespace {

// The §6.2 channel vocabulary, mapped onto the Phase-1 Channel enum. The candle
// uses yOpen/yClose/yHigh/yLow for OHLC; `width`/`size` are the candle/bar half
// extent (Channel::Size). Plain open/high/low/close are accepted as aliases.
struct ChannelKey {
  const char* key;
  Channel channel;
};
const ChannelKey kChannelKeys[] = {
    {"x", Channel::X},         {"y", Channel::Y},         {"x2", Channel::X2},
    {"y2", Channel::Y2},       {"yOpen", Channel::Open},  {"open", Channel::Open},
    {"yHigh", Channel::High},  {"high", Channel::High},   {"yLow", Channel::Low},
    {"low", Channel::Low},     {"yClose", Channel::Close}, {"close", Channel::Close},
    {"width", Channel::Size},  {"size", Channel::Size},
};

bool channelOf(const std::string& key, Channel& out) {
  for (const auto& ck : kChannelKeys)
    if (key == ck.key) { out = ck.channel; return true; }
  return false;
}

// Parse a "#rrggbb" (or "#rrggbbaa") hex color into 0..1 RGBA.
bool parseHexColor(const std::string& s, Rgba& out) {
  if (s.size() != 7 && s.size() != 9) return false;
  if (s[0] != '#') return false;
  auto hx = [](char c, int& v) -> bool {
    if (c >= '0' && c <= '9') { v = c - '0'; return true; }
    if (c >= 'a' && c <= 'f') { v = c - 'a' + 10; return true; }
    if (c >= 'A' && c <= 'F') { v = c - 'A' + 10; return true; }
    return false;
  };
  auto byte = [&](std::size_t i, float& dst) -> bool {
    int hi = 0, lo = 0;
    if (!hx(s[i], hi) || !hx(s[i + 1], lo)) return false;
    dst = static_cast<float>(hi * 16 + lo) / 255.0f;
    return true;
  };
  Rgba c;
  c.a = 1.0f;
  if (!byte(1, c.r) || !byte(3, c.g) || !byte(5, c.b)) return false;
  if (s.size() == 9 && !byte(7, c.a)) return false;
  out = c;
  return true;
}

std::string str(const rapidjson::Value& obj, const char* key) {
  auto it = obj.FindMember(key);
  return it != obj.MemberEnd() ? std::string(it->value.GetString()) : std::string();
}

}  // namespace

std::vector<ParamSpec> v0MarkParams() {
  std::vector<std::string> keys;
  for (const auto& ck : kChannelKeys) keys.push_back(ck.key);
  keys.push_back("color");

  ParamSpec binding =
      ParamSpec::of("binding", kParamObject,
                    "A channel binding: { scale?, field } | { value } ; for "
                    "`color`: { value: \"#rrggbb\" } or, on a candle, "
                    "{ condition: { value: up }, value: down }.")
          .record({
              ParamSpec::of("field", kParamString,
                            "A column of the mark's source."),
              ParamSpec::of("scale", kParamString,
                            "A scale id; omitted => identity."),
              ParamSpec::of("value", kParamNumber | kParamString,
                            "A constant: a number for a position/size channel, a "
                            "hex string for `color`."),
              ParamSpec::of("condition", kParamObject,
                            "`color` only: the up colour of a candle.")
                  .record({ParamSpec::of("value", kParamString, "Hex colour.")
                               .req()}),
          });

  return {
      ParamSpec::of("id", kParamString, "The mark id.").reqId(),
      ParamSpec::of("from", kParamString, "The source id the mark draws from.")
          .reqId(),
      ParamSpec::of("pipeline", kParamString,
                    "Optional pin of the mark's pipeline; must be the mark's own "
                    "(a line may pin `line2d@1` to opt out of `lineAA@1`)."),
      ParamSpec::of("encoding", kParamObject,
                    "Channel -> binding. The key set is closed; an unknown key "
                    "is an error.")
          .req()
          .map(std::move(binding), std::move(keys)),
  };
}

ManifestResult applyV0Mark(const InstructionNode& node, ManifestModel& m,
                           Mark mark) {
  const auto& v = node.json;
  ManifestModel::MarkEntry decl;
  decl.id = v["id"].GetString();
  decl.instruction = node.def.key();
  decl.mark = mark;

  // §6.1 #1: the `from` data ref must resolve.
  decl.from = v["from"].GetString();
  const ManifestModel::Source* src = m.source(decl.from);
  if (!src) {
    return {ManifestStatus::DanglingRef,
            node.where + ": from '" + decl.from +
                "' does not resolve to a data source or transform"};
  }
  decl.tableId = src->tableId;
  // §6.1 #4 streaming-class coherence: the producing transform says when a mark
  // drawing from it cannot render every frame. A warning, not a failure.
  if (!src->cadenceNote.empty()) {
    m.notes.push_back({decl.id, "marks['" + decl.id + "'].from",
                       "mark '" + decl.id + "' draws from " + src->cadenceNote +
                           ": the mark cannot render perFrame off it — "
                           "DOWNGRADED to the producer's cadence"});
  }

  // pipeline: explicit key, else the mark's default. ENC-993: a line DEFAULTS to
  // lineAA@1, so a manifest pinning "line2d@1" opts out and must resolve to it.
  const std::string pipelineReq = str(v, "pipeline");
  if (mark == Mark::Line) {
    if (pipelineReq.rfind("line2d", 0) == 0)
      decl.lineStyle = LineStyle::Line2d;
    else if (pipelineReq.rfind("lineAA", 0) == 0)
      decl.lineStyle = LineStyle::LineAA;
  }
  const MarkSpec spec = markSpecOf(decl.mark, decl.lineStyle);
  decl.pipeline = spec.pipeline;
  if (!pipelineReq.empty() && pipelineReq != spec.pipeline) {
    // The mark<->pipeline mapping is fixed (RESEARCH §4.3).
    return {ManifestStatus::UnknownPipeline,
            node.where + " uses pipeline '" + spec.pipeline +
                "', manifest requested '" + pipelineReq + "'"};
  }

  const auto& enc = v["encoding"];
  for (auto it = enc.MemberBegin(); it != enc.MemberEnd(); ++it) {
    const std::string key = it->name.GetString();
    const auto& bind = it->value;

    if (key == "color") {
      auto condIt = bind.FindMember("condition");
      if (condIt != bind.MemberEnd()) {
        // candle up/down: condition.value = up colour, value = down colour.
        Rgba up, down;
        const auto valIt = bind.FindMember("value");
        if (!parseHexColor(str(condIt->value, "value"), up) ||
            valIt == bind.MemberEnd() || !valIt->value.IsString() ||
            !parseHexColor(valIt->value.GetString(), down)) {
          return {ManifestStatus::BadParam,
                  node.where + ": color condition needs hex up/down values"};
        }
        decl.colorUp = up;
        decl.colorDown = down;
      } else {
        Rgba c;
        const auto valIt = bind.FindMember("value");
        const std::string s = (valIt != bind.MemberEnd() && valIt->value.IsString())
                                  ? valIt->value.GetString()
                                  : "";
        if (valIt == bind.MemberEnd() || !valIt->value.IsString()) {
          return {ManifestStatus::BadParam,
                  node.where + ": color needs a hex string 'value' (\"#rrggbb\")"};
        }
        if (!parseHexColor(s, c)) {
          return {ManifestStatus::BadParam,
                  node.where + ": color value '" + s + "' is not a hex color"};
        }
        decl.color = c;
      }
      if (bind.HasMember("field") || bind.HasMember("scale")) {
        return {ManifestStatus::BadParam,
                node.where + ": 'color' takes a constant value, not a field"};
      }
      continue;
    }

    Channel ch{};
    channelOf(key, ch);  // the schema closed the key set; this always resolves
    if (bind.HasMember("condition")) {
      return {ManifestStatus::BadParam,
              node.where + ": 'condition' is only valid on 'color', not on '" +
                  key + "'"};
    }

    ManifestModel::ChannelBind cd;
    cd.channel = ch;
    auto valIt = bind.FindMember("value");
    if (valIt != bind.MemberEnd()) {
      if (!valIt->value.IsNumber()) {
        return {ManifestStatus::BadParam,
                node.where + ": channel '" + key + "' value must be a number"};
      }
      if (bind.HasMember("field") || bind.HasMember("scale")) {
        return {ManifestStatus::BadParam,
                node.where + ": channel '" + key +
                    "' takes a 'value' or a 'field', not both"};
      }
      cd.isConstant = true;
      cd.value = valIt->value.GetDouble();
      decl.channels.push_back(cd);
      continue;
    }
    cd.field = str(bind, "field");
    if (cd.field.empty()) {
      return {ManifestStatus::MissingSection,
              node.where + " channel '" + key +
                  "': needs a numeric 'value' or a 'field'"};
    }
    // §6.1 #1: field must resolve to a column of the mark's source.
    auto cit = src->columnByName.find(cd.field);
    if (cit == src->columnByName.end()) {
      return {ManifestStatus::UnknownColumn,
              node.where + " channel '" + key + "': field '" + cd.field +
                  "' is not a column of source '" + decl.from + "'"};
    }
    cd.scaleId = str(bind, "scale");
    if (!cd.scaleId.empty()) {
      ManifestModel::ScaleEntry* sc = m.scaleEntry(cd.scaleId);
      if (!sc) {
        return {ManifestStatus::DanglingRef,
                node.where + " channel '" + key + "': scale '" + cd.scaleId +
                    "' does not resolve"};
      }
      // §6.1 #2: the column dtype must be accepted by the bound scale (ENC-1748:
      // scale.time@1 also takes a stream's ordinal x lane).
      const DType dt = src->columns[cit->second].dtype;
      const std::string why = ManifestModel::bindColumnToScale(*sc, *src, cd.field, dt);
      if (!why.empty()) {
        return {ManifestStatus::DTypeMismatch,
                node.where + " channel '" + key + "': scale '" + cd.scaleId + "' (" +
                    sc->instruction + ") " + why};
      }
    }
    decl.channels.push_back(cd);
  }

  // §6.1 #3 (structural pre-check): the channel set must cover the pipeline's
  // required channels. EncodePass enforces it again at build.
  for (Channel req : spec.required) {
    bool bound = false;
    for (const auto& cd : decl.channels)
      if (cd.channel == req) { bound = true; break; }
    if (!bound) {
      return {ManifestStatus::EncodeRejected,
              node.where + " (" + spec.pipeline +
                  "): encoding does not cover required channel '" +
                  toString(req) + "'"};
    }
  }

  m.addMark(std::move(decl));
  return {};
}

}  // namespace detail
}  // namespace dc
