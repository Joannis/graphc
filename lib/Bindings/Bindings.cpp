#include "graphc/Bindings/Bindings.h"
#include "Generators.h"
#include <algorithm>

namespace graphc::bindings {
namespace {
struct Generator {
  std::string_view language;
  Files (*generate)(const Array &, const Files &);
};
constexpr Generator Generators[] = {{"swift", swift}};

const Generator &find(std::string_view language) {
  std::string known;
  for (const auto &generator : Generators) {
    if (generator.language == language)
      return generator;
    known += (known.empty() ? "" : ", ") + std::string(generator.language);
  }
  throw Error("usage", "unknown binding language, --bind supports " + known);
}
} // namespace

std::vector<std::string> languages(std::string_view list) {
  std::vector<std::string> result;
  for (;;) {
    auto comma = list.find(',');
    std::string name(find(list.substr(0, comma)).language);
    if (std::ranges::find(result, name) != result.end())
      throw Error("usage", "repeated binding language " + name);
    result.push_back(std::move(name));
    if (comma == list.npos)
      return result;
    list.remove_prefix(comma + 1);
  }
}

Files generate(std::string_view language, const Array &manifest, const Files &package) {
  const auto &generator = find(language);
  const auto *binding = manifest.empty() ? nullptr : manifest.front().find("binding");
  if (!binding || binding->at("format") != Format)
    throw Error("bind",
                "expected a library manifest with a " + std::string(Format) + " description");
  return generator.generate(manifest, package);
}
} // namespace graphc::bindings
