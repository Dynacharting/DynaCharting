// ENC-620a (Epic ENC-620) — Manifest load-time validator implementation.
//
// ENC-1709: the validator owns no vocabulary. It runs dispatchManifest — the walk
// Manifest::load runs — over the same InstructionRegistry into a scratch
// ManifestModel, and reports the outcome as a localized ValidationReport. See
// ManifestValidator.hpp ("ONE VOCABULARY, TWO FRONT-ENDS").
#include "dc/manifest/ManifestValidator.hpp"

#include "dc/manifest/Instruction.hpp"

#include <rapidjson/document.h>

#include <sstream>

namespace dc {

const char* toString(ValidationCheck c) {
  switch (c) {
    case ValidationCheck::Structure: return "Structure";
    case ValidationCheck::RefResolution: return "RefResolution";
    case ValidationCheck::ColumnSet: return "ColumnSet";
    case ValidationCheck::ChannelMatrix: return "ChannelMatrix";
    case ValidationCheck::DagCoherence: return "DagCoherence";
  }
  return "Unknown";
}

const char* toString(Severity s) {
  switch (s) {
    case Severity::Error: return "Error";
    case Severity::Warning: return "Warning";
  }
  return "Unknown";
}

std::string ValidationReport::toString() const {
  std::ostringstream os;
  for (const auto& i : issues) {
    os << "[" << dc::toString(i.severity) << " " << dc::toString(i.check) << "]";
    if (!i.nodeId.empty()) os << " node '" << i.nodeId << "'";
    if (!i.path.empty()) os << " " << i.path;
    os << ": " << i.message << "\n";
  }
  return os.str();
}

ValidationCheck ManifestValidator::checkOf(ManifestStatus s) {
  switch (s) {
    case ManifestStatus::DanglingRef:
      return ValidationCheck::RefResolution;  // §6.1 #1
    case ManifestStatus::UnknownColumn:
    case ManifestStatus::DTypeMismatch:
    case ManifestStatus::TransformRejected:
      return ValidationCheck::ColumnSet;  // §6.1 #2
    case ManifestStatus::UnknownPipeline:
    case ManifestStatus::EncodeRejected:
      return ValidationCheck::ChannelMatrix;  // §6.1 #3
    case ManifestStatus::DagCycle:
    case ManifestStatus::TransformNotExecuted:
      return ValidationCheck::DagCoherence;  // §6.1 #4
    case ManifestStatus::Ok:
    case ManifestStatus::BadJson:
    case ManifestStatus::MissingSection:
    case ManifestStatus::UnknownCoords:
    case ManifestStatus::UnknownDType:
    case ManifestStatus::UnknownScaleType:
    case ManifestStatus::UnknownMarkType:
    case ManifestStatus::DuplicateId:
    case ManifestStatus::UnknownInstruction:
    case ManifestStatus::UnknownMajor:
    case ManifestStatus::UnknownParam:
    case ManifestStatus::BadParam:
    case ManifestStatus::UnknownTopLevelKey:
    case ManifestStatus::UnknownVersion:
      return ValidationCheck::Structure;
  }
  return ValidationCheck::Structure;
}

ManifestValidator::ManifestValidator()
    : registry_(&InstructionRegistry::global()) {}

ManifestValidator::ManifestValidator(const InstructionRegistry& registry)
    : registry_(&registry) {}

ValidationReport ManifestValidator::validate(const std::string& jsonText) const {
  ValidationReport report;

  rapidjson::Document d;
  // ENC-1786: full precision, so a number written as an exact key value
  // (%.17g) reads back as that value — the schema and the region ranges are
  // parsed this way too (StreamSchema.cpp), and discover.start@1 compares them.
  d.Parse<rapidjson::kParseFullPrecisionFlag>(jsonText.c_str());
  if (d.HasParseError() || !d.IsObject()) {
    report.issues.push_back({Severity::Error, ValidationCheck::Structure, "", "",
                             "manifest: invalid JSON object"});
    return report;
  }

  // The same walk Manifest::load runs. The model is a scratch copy: it defines
  // tables and binds scales, and nothing ever reads a byte through it.
  ManifestModel model;
  const ManifestResult r = dispatchManifest(d, *registry_, model);

  for (const auto& n : model.notes) {
    report.issues.push_back({Severity::Warning,
                             n.status == ManifestStatus::Ok ? ValidationCheck::DagCoherence
                                                            : checkOf(n.status),
                             n.nodeId, n.path, n.message});
  }
  if (!r.ok()) {
    report.issues.push_back(
        {Severity::Error, checkOf(r.status), r.nodeId, r.path, r.message});
  }
  return report;
}

}  // namespace dc
