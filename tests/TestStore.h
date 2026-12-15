#pragma once

#include "graphc/Graph/Store.h"
#include <filesystem>

namespace graphc::test {
struct TemporaryStore {
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("graphc-" + NodeID::random().str());
  std::string file = (dir / "store.sqlite").string();
  TemporaryStore() { std::filesystem::create_directory(dir); }
  TemporaryStore(const TemporaryStore &) = delete;
  ~TemporaryStore() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
};
} // namespace graphc::test
