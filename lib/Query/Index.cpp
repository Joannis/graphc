#include "Index.h"
#include "../Graph/Database.h"

namespace graphc::detail {
namespace {
std::string checksum(const std::string &key, std::string_view data) {
  return hash("index-checksum", key + hash("index-value", data).hex()).hex();
}
} // namespace

void ResultIndex::enable(Engine &engine, std::string name, std::string_view version,
                         std::initializer_list<std::string_view> stages) {
  Array recipe{1, name, version};
  for (auto stage : stages) {
    auto entry = engine.definitions.find(stage);
    if (entry == engine.definitions.end())
      throw Error("query_definition", "missing dependency for " + name);
    auto &def = entry->second;
    recipe.emplace_back(Array{stage, def.version, def.environment});
  }
  if (engine.started ||
      !engine.indexRecipes.emplace(name, hash("index", encode(recipe))).second)
    throw Error("query_definition", "cannot register result index " + name);
}

ResultIndex::ResultIndex(Engine &engine, std::string_view name, Purpose purpose)
    : engine(engine) {
  if (engine.mode != CacheMode::Persistent &&
      !(purpose == Purpose::Enumeration && engine.mode == CacheMode::LookupOnly))
    return;
  auto it = engine.indexRecipes.find(name);
  if (it != engine.indexRecipes.end())
    recipe = it->second;
}

std::optional<Snapshot> ResultIndex::predecessor() const {
  if (!recipe)
    return {};
  return engine.store.predecessor(engine.view());
}

std::optional<std::string> ResultIndex::get(Digest input) const {
  if (!recipe)
    return {};
  auto key = hash("index-key", recipe->hex() + input.hex()).hex();
  std::string bytes, expected;
  {
    auto &store = engine.store;
    std::lock_guard lock(store.mutex);
    auto query = store.db->cached("SELECT data,checksum FROM result_index WHERE key=?");
    if (!query->text(1, key).step())
      return {};
    bytes = query->string(0);
    expected = query->string(1);
  }
  if (checksum(key, bytes) != expected)
    throw Error("corrupt", "result index checksum mismatch");
  return bytes;
}

std::string ResultIndex::blob(Digest id) const { return engine.store.blob(id); }

void ResultIndex::publish(Digest input, std::string_view data,
                          std::span<const std::string> blobs) const {
  if (!recipe || engine.mode != CacheMode::Persistent)
    return;
  auto key = hash("index-key", recipe->hex() + input.hex()).hex();
  auto expected = checksum(key, data);
  auto &store = engine.store;
  std::lock_guard lock(store.mutex);
  Write write(*store.db);
  for (const auto &blob : blobs)
    store.db->cached("INSERT OR IGNORE INTO blobs(hash,data) VALUES(?,?)")
        ->text(1, hash("blob", blob).hex())
        .blob(2, blob)
        .run();
  store.db->cached("INSERT OR IGNORE INTO result_index VALUES(?,?,?)")
      ->text(1, key)
      .blob(2, data)
      .text(3, expected)
      .run();
  if (!sqlite3_changes(store.db->get())) {
    auto query = store.db->cached("SELECT checksum FROM result_index WHERE key=?");
    if (!query->text(1, key).step() || query->string(0) != expected)
      throw Error("nondeterminism", "conflicting results for a batch");
  }
  write.commit();
}
} // namespace graphc::detail
