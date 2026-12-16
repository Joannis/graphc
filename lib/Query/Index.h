#pragma once
#include "graphc/Query/Query.h"

namespace graphc::detail {

// Local summaries of successful batches. An opt-in recipe binds the complete
// set of constituent query definitions to an explicitly versioned input model.
// They are never imported, exported or consulted during lookup-only validation.
class ResultIndex {
public:
  static void enable(Engine &engine, std::string name, std::string_view version,
                     std::initializer_list<std::string_view> stages);
  ResultIndex(Engine &engine, std::string_view name);
  explicit operator bool() const { return recipe.has_value(); }
  std::optional<Snapshot> predecessor() const;
  std::optional<std::string> get(Digest input) const;
  std::string blob(Digest id) const;
  void publish(Digest input, std::string_view data, std::span<const std::string> blobs) const;

private:
  Engine &engine;
  std::optional<Digest> recipe;
};

} // namespace graphc::detail
