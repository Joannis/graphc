#include "graphc/Runtime/Library.h"
#include "HostObject.h"
#include "ObjectExport.h"
#include <algorithm>
#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Triple.h>

namespace graphc {
// This checks for mixed platforms and accidentally substituted units. Trust
// in the compiler and any cache publisher is established before packaging.
void host::requireExport(const llvm::Triple &triple, llvm::MemoryBufferRef bytes,
                         const std::string &symbol, const std::string &node) {
  auto parsed = llvm::object::ObjectFile::createObjectFile(bytes);
  if (!parsed)
    throw Error("object", llvm::toString(parsed.takeError()), node);
  const auto &object = **parsed;
  bool format = triple.isOSDarwin() ? object.isMachO() : object.isELF();
  if (!format || !object.isRelocatableObject() || !object.isLittleEndian() ||
      object.getBytesInAddress() != 8 || object.getArch() != triple.getArch() ||
      !matchesPlatform(triple, object))
    throw Error("target", "object does not match the target", node);

  auto expected = (object.isMachO() ? "_" : "") + symbol;
  for (auto sym : object.symbols()) {
    auto name = sym.getName();
    if (!name)
      throw Error("object", llvm::toString(name.takeError()), node);
    if (*name != expected)
      continue;
    auto flags = sym.getFlags();
    if (!flags)
      throw Error("object", llvm::toString(flags.takeError()), node);
    using llvm::object::SymbolRef;
    if ((*flags & SymbolRef::SF_Global) && !(*flags & SymbolRef::SF_Undefined))
      return;
  }
  throw Error("object", "missing exported definition of " + symbol, node);
}

std::string objectFilename(NodeID id) { return id.str() + ".o"; }

std::string staticLibrary(const Target &target, std::span<const CompiledUnit> units,
                          std::string_view pin) {
  target.validate();
  if (units.empty())
    throw Error("empty", "no objects to archive");

  std::vector<const CompiledUnit *> sorted;
  sorted.reserve(units.size());
  for (auto &unit : units)
    sorted.push_back(&unit);
  std::sort(sorted.begin(), sorted.end(), [](auto a, auto b) { return a->id < b->id; });

  llvm::Triple triple(target.triple);
  std::vector<llvm::NewArchiveMember> members;
  members.reserve(units.size() + 1);
  std::optional<NodeID> previous;
  for (const auto *unit : sorted) {
    if (previous == unit->id)
      throw Error("object", "duplicate archive member", unit->id.str());
    previous = unit->id;
    if (unit->object.empty() || unit->size != unit->object.size() ||
        hash("blob", unit->object) != unit->digest)
      throw Error("object", "missing or invalid object bytes", unit->id.str());
    // Borrow the bytes for this call. The buffer owns its identifier.
    auto &member = members.emplace_back();
    member.Buf = llvm::MemoryBuffer::getMemBuffer(unit->object, objectFilename(unit->id),
                                                  /*RequiresNullTerminator=*/false);
    member.MemberName = member.Buf->getBufferIdentifier();
    host::requireExport(triple, member.Buf->getMemBufferRef(), symbol(unit->id),
                        unit->id.str());
  }
  if (!pin.empty()) {
    auto &member = members.emplace_back();
    member.Buf = llvm::MemoryBuffer::getMemBuffer(pin, "graphc_interface.o",
                                                  /*RequiresNullTerminator=*/false);
    member.MemberName = member.Buf->getBufferIdentifier();
  }

  using llvm::object::Archive;
  auto kind = triple.isOSDarwin() ? Archive::K_DARWIN : Archive::K_GNU;
  std::string result;
  llvm::raw_string_ostream out(result);
  std::string warnings;
  auto warn = [&](llvm::Error error) { warnings += llvm::toString(std::move(error)); };
  if (auto error = llvm::writeArchiveToStream(
          out, members, llvm::SymtabWritingMode::NormalSymtab, kind,
          /*Deterministic=*/true, /*Thin=*/false, std::nullopt, warn))
    throw Error("archive", llvm::toString(std::move(error)));
  if (!warnings.empty())
    throw Error("archive", std::move(warnings));
  return result;
}
} // namespace graphc
