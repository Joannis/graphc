#pragma once

#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <memory>
#include <optional>

namespace graphc {
namespace detail {
class Database;
}

// Append-only, content-addressed runtime data. A journal has its own file,
// independent of graph publication, verification results and cache exchange.
class Journal {
public:
  struct Record {
    Digest digest;
    int64_t serial;
    std::string request;
    std::optional<Digest> previous;
    Value payload;
    std::string attachment;
  };
  explicit Journal(const std::string &filename);
  ~Journal();
  static void checkKey(std::string_view key);
  std::optional<Record> head(std::string_view stream);
  bool current(std::string_view stream, Digest expected);
  std::optional<Record> receipt(std::string_view stream, std::string_view request);
  // Newest first, starting at an inclusive serial. No attachments are loaded.
  std::vector<Record> history(std::string_view stream, std::optional<int64_t> from,
                              size_t limit);
  Digest publish(std::string_view stream, std::optional<Digest> expected, Value payload,
                 std::string_view request = {}, std::string_view attachment = {});

private:
  std::unique_ptr<detail::Database> db;
};
} // namespace graphc
