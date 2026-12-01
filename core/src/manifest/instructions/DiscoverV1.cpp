// ENC-1718 — the `discover` section and the shared discover apply. See
// DiscoverV1.hpp.
#include "DiscoverV1.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace dc {
namespace detail {

namespace {

// Runs once after every discover node applied. A discover unit acts on the
// view's X window, which is in the X scale's units; the window can only be read
// as a span of this source's bar ordinals if every mark drawing from the source
// places x by its x lane (column `x`) through that one X scale.
ManifestResult finalizeDiscover(ManifestModel& m) {
  if (m.discover.empty()) return {};
  std::string xs;
  ManifestResult r = resolveViewXScale(m, &xs);
  if (!r.ok()) {
    r.message = "discover: rediscovery and bounds are read off the view's X window, but " +
                r.message;
    r.path = "discover";
    return r;
  }
  m.viewXScale = xs;
  for (auto& d : m.discover) {
    // A bound evicts space the view may come back to; without rediscovery it
    // could never be had again (and the ENC-1698 clamp would then hold the
    // view to what is left). Evicted space must be rediscoverable.
    if (d.bounded && !d.rediscover) {
      return {ManifestStatus::MissingSection,
              "discover: " + d.boundPath + " evicts space of source '" + d.sourceId +
                  "', which could then never be had again: add "
                  "{\"type\":\"discover.onEnter@1\",\"source\":\"" + d.sourceId +
                  "\"} so evicted space is rediscovered",
              d.sourceId, "discover"};
    }
    // ENC-1785: a [x][fields] source is discovered along its x lane; a KEYED
    // source along the ONE key its marks place x by (chart-fill SPEC D-s (i):
    // its other keys are requested whole). Discovering along another axis is a
    // new discover.* unit, never this one widened.
    const ManifestModel::Source* src = m.source(d.sourceId);
    const bool keyed = src && src->keyed();
    d.key = keyed ? std::string() : std::string("x");
    bool drawn = false;
    for (const auto& md : m.marks) {
      if (md.from != d.sourceId) continue;
      drawn = true;
      for (const auto& cd : md.channels) {
        if ((cd.channel != Channel::X && cd.channel != Channel::X2) || cd.isConstant)
          continue;
        if (!keyed) {
          if (cd.field != "x") {
            return {ManifestStatus::BadParam,
                    "discover: source '" + d.sourceId + "' is discovered along its x lane, "
                    "but mark '" + md.id + "' places x by field '" + cd.field +
                        "'; a discovered source's marks place x by the column 'x'",
                    md.id, "discover"};
          }
          continue;
        }
        if (std::find(src->streamKeys.begin(), src->streamKeys.end(), cd.field) ==
            src->streamKeys.end()) {
          return {ManifestStatus::BadParam,
                  "discover: source '" + d.sourceId + "' is keyed and is discovered along "
                  "the key its marks place x by, but mark '" + md.id + "' places x by '" +
                      cd.field + "', which is not one of its `keys`",
                  md.id, "discover"};
        }
        if (!d.key.empty() && d.key != cd.field) {
          return {ManifestStatus::BadParam,
                  "discover: source '" + d.sourceId + "' is discovered along ONE key, but "
                  "its marks place x by both '" + d.key + "' and '" + cd.field + "'",
                  md.id, "discover"};
        }
        d.key = cd.field;
      }
    }
    if (drawn && d.key.empty()) {
      return {ManifestStatus::BadParam,
              "discover: no mark places x of keyed source '" + d.sourceId +
                  "' by one of its keys, so there is no key to discover it along",
              d.sourceId, "discover"};
    }
    if (!drawn) {
      return {ManifestStatus::DanglingRef,
              "discover: no mark draws from source '" + d.sourceId +
                  "', so no view looks at its space",
              d.sourceId, "discover"};
    }
  }
  return {};
}

}  // namespace

void registerDiscoverSection(InstructionRegistry& r) {
  SectionDef s;
  s.key = "discover";
  s.shape = SectionShape::List;
  s.category = InstructionCategory::Discover;
  s.prefix = "discover";
  s.required = false;  // without it a pan moves over discovered space only
  s.order = 60;
  s.unknownStatus = ManifestStatus::UnknownInstruction;
  s.doc =
      "Discover (optional): per stream source, what the view does about "
      "undiscovered space. Without it the view stays inside the rows held. "
      "Needs the stream's schema to carry a time basis (x is a bar ordinal); a "
      "KEYED source is discovered along the key its marks place x by, which must "
      "be ordered and held as its compact step count.";
  s.finalize = finalizeDiscover;
  std::string err;
  if (!r.addSection(std::move(s), &err)) {
    std::fprintf(stderr, "dc: built-in section registration failed: %s\n", err.c_str());
    std::abort();
  }
}

std::vector<ParamSpec> discoverParams(std::vector<ParamSpec> extra) {
  std::vector<ParamSpec> p = {
      ParamSpec::of("source", kParamString,
                    "The source.stream@1 source whose X space this governs (its "
                    "`id`). Its stream's schema must carry a time basis, or, for a "
                    "KEYED stream, a compact form for the key the marks place x by.")
          .reqId(),
  };
  for (auto& e : extra) p.push_back(std::move(e));
  return p;
}

ManifestResult discoverSource(const InstructionNode& node, ManifestModel& m,
                              ManifestModel::DiscoverEntry** out) {
  const std::string id = node.json["source"].GetString();
  const ManifestModel::Source* s = m.source(id);
  if (!s) {
    return {ManifestStatus::DanglingRef,
            node.where + ": source '" + id + "' is not a declared data source", id,
            "source"};
  }
  if (s->stream.empty()) {
    return {ManifestStatus::BadParam,
            node.where + ": source '" + id +
                "' is not a source.stream@1; only a stream's records carry the x lane "
                "(a bar ordinal) that discovered space is measured in",
            id, "source"};
  }
  *out = &m.discoverEntry(id);
  return {};
}

}  // namespace detail
}  // namespace dc
