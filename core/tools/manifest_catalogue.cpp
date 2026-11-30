// ENC-1692 — writes the generated manifest instruction catalogue.
//
//   dc_manifest_catalogue <out-dir>   writes <out-dir>/catalogue.json + catalogue.md
//   dc_manifest_catalogue             prints catalogue.json to stdout
//
// Run through `bash scripts/gen-manifest-catalogue.sh`, which builds this and
// writes docs/manifest/. `dc_enc1692_catalogue` is the drift test that fails when
// the committed files differ from this output.
#include "dc/manifest/Catalogue.hpp"

#include <cstdio>
#include <fstream>
#include <string>

namespace {

bool writeFile(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f << text;
  return static_cast<bool>(f);
}

}  // namespace

int main(int argc, char** argv) {
  const dc::InstructionRegistry& reg = dc::InstructionRegistry::global();
  dc::CatalogueResult json = dc::catalogueJson(reg);
  dc::CatalogueResult md = dc::catalogueMarkdown(reg);
  if (!json.ok || !md.ok) {
    std::fprintf(stderr, "dc_manifest_catalogue: %s\n",
                 (json.ok ? md.error : json.error).c_str());
    return 1;
  }
  if (argc < 2) {
    std::fwrite(json.text.data(), 1, json.text.size(), stdout);
    return 0;
  }
  const std::string dir = argv[1];
  for (const auto& [name, text] :
       {std::pair<std::string, const std::string*>{"catalogue.json", &json.text},
        {"catalogue.md", &md.text}}) {
    const std::string path = dir + "/" + name;
    if (!writeFile(path, *text)) {
      std::fprintf(stderr, "dc_manifest_catalogue: cannot write %s\n", path.c_str());
      return 1;
    }
    std::printf("wrote %s (%zu bytes)\n", path.c_str(), text->size());
  }
  std::printf("fingerprint %s, %zu instructions\n",
              dc::catalogueFingerprint(reg).c_str(), reg.all().size());
  return 0;
}
