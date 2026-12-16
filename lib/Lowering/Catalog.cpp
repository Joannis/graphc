#include "Catalog.h"
#include <cstring>

namespace graphc::detail {
namespace {
constexpr size_t Capacity = 1024;
constexpr size_t Width = 16 + 32 + 8;

[[noreturn]] void malformed() { throw Error("corrupt", "invalid object catalog"); }

void append(std::string &out, const auto &id) {
  out.append(reinterpret_cast<const char *>(id.bytes.data()), id.bytes.size());
}
void read(std::string_view &input, auto &value) {
  std::memcpy(value.bytes.data(), input.data(), value.bytes.size());
  input.remove_prefix(value.bytes.size());
}
} // namespace

std::vector<CompiledUnit> restoreCatalog(const FunctionPlan &plan, UnitOutput output) {
  std::vector<CompiledUnit> units;
  if (!plan.previous)
    return units;
  auto root = decode(*plan.previous);
  auto &header = root.array();
  if (header.size() != 3 || header[0].integer() != 1 || header[1].integer() < 0)
    malformed();
  auto count = static_cast<size_t>(header[1].integer());
  auto &pages = header[2].array();
  if (count > plan.count + plan.removed.size() ||
      pages.size() != (count + Capacity - 1) / Capacity)
    malformed();
  units.reserve(plan.carried());
  auto drop = plan.removed.begin(), replace = plan.work.begin();
  std::optional<NodeID> preceding;
  size_t records = 0;
  for (const auto &ref : pages) {
    auto bytes = plan.blob(Digest::parse(ref.string()));
    if (bytes.size() != Width * std::min(Capacity, count - records))
      malformed();
    std::string_view data(bytes);
    while (!data.empty()) {
      CompiledUnit unit{};
      read(data, unit.id);
      read(data, unit.digest);
      for (unsigned char byte : data.substr(0, 8))
        unit.size = (unit.size << 8) | byte;
      data.remove_prefix(8);
      if (!unit.size || (preceding && *preceding >= unit.id))
        malformed();
      preceding = unit.id;
      ++records;
      if (drop != plan.removed.end() && unit.id == *drop) {
        ++drop;
        continue;
      }
      while (replace != plan.work.end() && *replace < unit.id)
        ++replace;
      if (replace != plan.work.end() && unit.id == *replace)
        continue;
      if (output == UnitOutput::Object) {
        unit.object = plan.blob(unit.digest);
        if (unit.object.size() != unit.size)
          malformed();
      }
      units.push_back(std::move(unit));
    }
  }
  if (records != count || units.size() != plan.carried() || drop != plan.removed.end())
    malformed();
  return units;
}

void publishCatalog(const FunctionPlan &plan, std::span<const CompiledUnit> units) {
  if (!plan.needsPublication())
    return;
  auto count = units.size();
  Array refs;
  std::vector<std::string> pages;
  while (!units.empty()) {
    auto chunk = units.first(std::min(Capacity, units.size()));
    auto &data = pages.emplace_back();
    data.reserve(chunk.size() * Width);
    for (const auto &unit : chunk) {
      append(data, unit.id);
      append(data, unit.digest);
      for (int shift = 56; shift >= 0; shift -= 8)
        data.push_back(static_cast<char>((unit.size >> shift) & 255));
    }
    refs.emplace_back(hash("blob", data).hex());
    units = units.subspan(chunk.size());
  }
  plan.publish(encode(Array{1, count, std::move(refs)}), pages);
}
} // namespace graphc::detail
