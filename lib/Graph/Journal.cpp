#include "graphc/Graph/Journal.h"
#include "Database.h"
#include <algorithm>
#include <limits>

namespace graphc {
namespace {
using detail::Database;
using detail::Statement;
constexpr auto Format = "graphc.journal/1";
constexpr int64_t MaxSerial = std::numeric_limits<int64_t>::max();

[[noreturn]] void corrupt() {
  throw Error("journal_integrity", "runtime journal record or binding is inconsistent");
}
Journal::Record read(const Statement &row, std::string_view stream, bool attachment) {
  auto serial = row.number(0);
  auto digest = Digest::parse(row.string(1));
  auto request = row.string(2);
  if (!request.empty())
    Journal::checkKey(request);
  if (row.number(3) > 1024 * 1024 || row.number(4) > 16 * 1024 * 1024)
    corrupt();
  auto header = row.string(5);
  if (hash(Format, header) != digest)
    corrupt();
  auto value = decode(header);
  if (serial < 1 || value.at("format") != Format || value.at("stream") != stream ||
      value.at("serial") != serial || value.at("request") != request ||
      value.at("bytes") != row.number(4) || value.object().size() != 8)
    corrupt();
  std::optional<Digest> previous;
  if (serial == 1) {
    if (!value.at("previous").isNull())
      corrupt();
  } else {
    previous = Digest::parse(value.at("previous").string());
    if (previous->hex() != row.string(6))
      corrupt();
  }
  std::string bytes;
  if (attachment) {
    bytes = row.string(7);
    if (value.at("attachment") != hash("journal-attachment/1", bytes).hex())
      corrupt();
  }
  return {digest,          serial, std::move(request), previous, value.at("payload"),
          std::move(bytes)};
}

std::optional<Journal::Record> latest(Database &db, std::string_view stream) {
  // Read the named head and the last serial together, even across processes.
  Statement q(db, R"sql(
    SELECT j.serial,j.digest,j.request,length(j.header),length(j.attachment),
           j.header,p.digest,j.attachment,h.digest
    FROM journal j
    LEFT JOIN journal p ON p.stream=j.stream AND p.serial=j.serial-1
    LEFT JOIN heads h ON h.stream=j.stream
    WHERE j.stream=? ORDER BY j.serial DESC LIMIT 1
  )sql");
  if (!q.text(1, stream).step())
    return {};
  if (q.string(1) != q.string(8))
    corrupt();
  return read(q, stream, true);
}
} // namespace

Journal::Journal(const std::string &filename)
    : db(std::make_unique<Database>(filename, Database::Mode::Journal)) {}
Journal::~Journal() = default;

void Journal::checkKey(std::string_view key) {
  if (key.empty() || key.size() > 128 || !std::ranges::all_of(key, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               c == '.' || c == '_' || c == '-' || c == ':';
      }))
    throw Error("journal_key", "expected 1..128 ASCII letters, digits or . _ - :");
}
std::optional<Journal::Record> Journal::head(std::string_view stream) {
  checkKey(stream);
  std::lock_guard lock(db->mutex);
  return latest(*db, stream);
}
bool Journal::current(std::string_view stream, Digest expected) {
  checkKey(stream);
  std::lock_guard lock(db->mutex);
  Statement q(*db, "SELECT digest FROM heads WHERE stream=?");
  return q.text(1, stream).step() && q.string(0) == expected.hex();
}
std::optional<Journal::Record> Journal::receipt(std::string_view stream,
                                                std::string_view request) {
  checkKey(stream);
  checkKey(request);
  std::lock_guard lock(db->mutex);
  Statement q(*db, R"sql(
    SELECT j.serial,j.digest,j.request,length(j.header),length(j.attachment),
           j.header,p.digest,j.attachment
    FROM journal j
    LEFT JOIN journal p ON p.stream=j.stream AND p.serial=j.serial-1
    WHERE j.stream=? AND j.request=? AND j.request <> ''
  )sql");
  if (!q.text(1, stream).text(2, request).step())
    return {};
  return read(q, stream, true);
}
std::vector<Journal::Record> Journal::history(std::string_view stream,
                                              std::optional<int64_t> from, size_t limit) {
  checkKey(stream);
  if ((from && *from < 1) || !limit || limit > 100)
    throw Error("range", "expected positive serial and 1..100 journal entries");
  std::lock_guard lock(db->mutex);
  Statement q(*db, R"sql(
    SELECT j.serial,j.digest,j.request,length(j.header),length(j.attachment),
           j.header,p.digest
    FROM journal j
    LEFT JOIN journal p ON p.stream=j.stream AND p.serial=j.serial-1
    WHERE j.stream=? AND j.serial<=? ORDER BY j.serial DESC LIMIT ?
  )sql");
  q.text(1, stream).integer(2, from.value_or(MaxSerial)).integer(3, limit);
  std::vector<Record> result;
  while (q.step())
    result.emplace_back(read(q, stream, false));
  return result;
}

Digest Journal::publish(std::string_view stream, std::optional<Digest> expected,
                        Value payload, std::string_view request,
                        std::string_view attachment) {
  checkKey(stream);
  if (!request.empty())
    checkKey(request);
  if (attachment.size() > 16 * 1024 * 1024)
    throw Error("limit", "journal attachment exceeds 16 MiB");
  std::lock_guard lock(db->mutex);
  detail::Write transaction(*db);
  auto previous = latest(*db, stream);
  if (bool(previous) != bool(expected) || (previous && previous->digest != *expected))
    throw Error("conflict", "journal head changed, resume the latest checkpoint");
  if (previous && previous->serial == MaxSerial)
    throw Error("limit", "journal counter exhausted");
  auto serial = previous ? previous->serial + 1 : 1;
  if (!request.empty() &&
      Statement(*db, "SELECT 1 FROM journal WHERE stream=? AND request=? AND request <> ''")
          .text(1, stream)
          .text(2, request)
          .step())
    throw Error("conflict", "request ID was already committed");
  auto header =
      encode(Object{{"format", Format},
                    {"stream", stream},
                    {"serial", serial},
                    {"previous", expected ? Value(expected->hex()) : Value{}},
                    {"request", request},
                    {"payload", std::move(payload)},
                    {"bytes", attachment.size()},
                    {"attachment", hash("journal-attachment/1", attachment).hex()}});
  if (header.size() > 1024 * 1024)
    throw Error("limit", "journal header exceeds 1 MiB");
  auto digest = hash(Format, header);
  Statement(*db, "INSERT INTO journal VALUES(?,?,?,?,?,?)")
      .text(1, stream)
      .integer(2, serial)
      .text(3, digest.hex())
      .text(4, request)
      .blob(5, header)
      .blob(6, attachment)
      .run();
  Statement(*db, "INSERT INTO heads VALUES(?,?) ON CONFLICT(stream) DO UPDATE SET "
                 "digest=excluded.digest")
      .text(1, stream)
      .text(2, digest.hex())
      .run();
  transaction.commit();
  return digest;
}
} // namespace graphc
