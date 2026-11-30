// ENC-1692 — the manifest INSTRUCTION CATALOGUE, generated from the registry
// (SPEC specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, decision D8).
//
// WHAT THIS IS
// ------------
// D8 makes the instruction set the source of truth for what the engine can do,
// and §2.1 says the catalogue that publishes it is GENERATED, never hand-written.
// This module is that generator. It walks an InstructionRegistry — the same one
// Manifest::load and ManifestValidator dispatch through — and emits:
//
//   * catalogueJson()     — `docs/manifest/catalogue.json`, the machine form a
//                           consumer outside C++ (forum, the AI compile path)
//                           authors and checks against;
//   * catalogueMarkdown() — `docs/manifest/catalogue.md`, the same content
//                           rendered for people, and the vocabulary section of
//                           the AI grammar card (ContextKit).
//
// Both are committed. `dc_enc1692_catalogue` fails when either committed file
// differs from what the registry emits (the drift test — treaty's
// check-codegen.sh shape), and parses every committed example through BOTH
// front-ends. Regenerate with `bash scripts/gen-manifest-catalogue.sh`.
//
// WHAT IS IN IT
// -------------
// For every SECTION (a top-level manifest key holding instructions): key, path,
// shape, category, name prefix, the member that names a node's instruction,
// default type, required/non-empty, apply order, doc.
// For every UNIT: `name@major`, name, major, category, the full params schema
// (types, required, non-empty, allowed values, record members / map entries /
// array items, integer + range, exact size — exactly what checkParams enforces),
// declared references, doc, and the example manifest (as a JSON object).
//
// `fingerprint` is an FNV-1a 64 hash of the sections + instructions content. It
// moves when, and only when, the vocabulary or its documentation moves, so a
// consumer can record which catalogue a manifest was authored against (SPEC §2.1:
// "record that version with the manifest").
//
// The output is deterministic: units sorted by key, sections by apply order,
// members in a fixed order, no timestamps, no paths.
#pragma once

#include "dc/manifest/Instruction.hpp"

#include <string>

namespace dc {

// The catalogue file format this generator writes.
const char* manifestCatalogueFormat();  // "dc-manifest-catalogue/1"

struct CatalogueResult {
  bool ok{false};
  std::string text;   // the generated file content (ends with '\n')
  std::string error;  // why generation failed (e.g. a unit's example is not JSON)
};

// The JSON catalogue for `registry`. Fails (ok=false) when a unit's example is
// not a JSON object — a unit whose example cannot be published has no catalogue
// entry, and that is a bug in the unit, not something to paper over.
CatalogueResult catalogueJson(const InstructionRegistry& registry);

// The Markdown catalogue for `registry`, rendered from the same content.
CatalogueResult catalogueMarkdown(const InstructionRegistry& registry);

// The compact vocabulary section of the AI grammar card (ContextKit), rendered
// from the same content: every unit's key, doc and flattened params, no
// examples (the card's worked manifests are its examples). Before ENC-1692 the
// card's vocabulary was hand-written tables FILTERED against the registry; this
// makes the card's statement of what the engine accepts generated from it.
CatalogueResult catalogueCardMarkdown(const InstructionRegistry& registry);

// The `fingerprint` value catalogueJson() writes for `registry` ("" on failure).
std::string catalogueFingerprint(const InstructionRegistry& registry);

}  // namespace dc
