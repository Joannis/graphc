#pragma once
#include "graphc/Query/Query.h"

namespace graphc::detail {

// Local summaries of successful batches. An opt-in recipe binds the complete
// set of constituent query definitions to an explicitly versioned input model.
// They are never imported or exported. Signing may use an enumeration to
// find candidate roots, but cannot rely on a summary of their results.
class ResultIndex {
public:
  static void enable(Engine &engine, std::string name, std::string_view version,
                     std::initializer_list<std::string_view> stages);
  enum class Purpose { Results, Enumeration };
  ResultIndex(Engine &engine, std::string_view name, Purpose = Purpose::Results);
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
