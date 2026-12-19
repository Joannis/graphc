#include "NativeImports.h"
#include <algorithm>
#include <llvm/ADT/StringSwitch.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/MemoryBuffer.h>
#include <set>

namespace graphc::packages::internal {
namespace {
using Symbols = std::set<std::string_view>;

// One object can implement multiple operations and private helpers. Its
// imports cover the entire boundary, including currently ungranted sites.
bool declarations(const Value &contract, Symbols &symbols) {
  auto add = [&](const Value &wrapper) {
    for (const auto &name : wrapper.at("calls").array())
      symbols.insert(name.string());
  };
  if (auto *ops = contract.find("operations")) {
    for (const auto &[name, value] : ops->object()) {
      auto *wrapper = value.find("wrapper");
      if (!wrapper)
        return false; // Historical contracts have no wrapper declarations.
      add(*wrapper);
    }
    return true;
  }
  auto *transport = contract.find("wrappers");
  if (!transport)
    return false;
  for (const auto &[name, wrapper] : transport->at("callbacks").object())
    add(wrapper);
  return true;
}

// Keep this narrow. No prefix, substring or arbitrary version stripping.
// An ordinary memory intrinsic lowered to a library call still needs a
// declaration for the corresponding source API.
llvm::StringRef sourceAPI(llvm::StringRef name, bool darwin) {
  if (darwin) {
    if (name == "__error")
      return "errno";
    if (name == "stat$INODE64" || name == "lstat$INODE64" || name == "fstat$INODE64")
      return name.drop_back(8);
  } else {
    if (name == "__errno_location")
      return "errno";
    if (name == "__isoc23_strtoul")
      return "strtoul";
  }
  return llvm::StringSwitch<llvm::StringRef>(name)
      .Cases({"bzero", "__memset_chk"}, "memset")
      .Case("__memcpy_chk", "memcpy")
      .Case("__memmove_chk", "memmove")
      .Case("bcmp", "memcmp")
      .Case("__open_2", "open")
      .Case("__read_chk", "read")
      .Case("__recv_chk", "recv")
      .Case("__realpath_chk", "realpath")
      .Default(name);
}

bool compilerSupport(llvm::StringRef name, bool darwin) {
  return name == "__stack_chk_fail" || name == "__stack_chk_guard" ||
         (darwin ? name == "__chkstk_darwin"
                 : name == "__stack_chk_fail_local" || name == "_GLOBAL_OFFSET_TABLE_");
}

template <class T> T take(llvm::Expected<T> value) {
  if (!value) {
    llvm::consumeError(value.takeError());
    throw Error("native_import", "cannot inspect native adapter object or symbols");
  }
  return std::move(*value);
}
} // namespace

void checkNativeImports(const Value &contract, std::string_view bytes) {
  Symbols declared;
  if (!declarations(contract, declared))
    return;
  using llvm::object::ObjectFile;
  using llvm::object::SymbolRef;
  auto object = take(ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "adapter")));
  bool darwin = object->isMachO();
  if ((!darwin && !object->isELF()) || !object->isRelocatableObject())
    throw Error("native_import", "expected a relocatable Mach-O or ELF adapter");
  // Mach-O and common ELF relocatables do not reliably distinguish
  // undefined functions from data. Check both, including weak references.
  for (auto symbol : object->symbols()) {
    if (!(take(symbol.getFlags()) & SymbolRef::SF_Undefined))
      continue;
    auto name = take(symbol.getName());
    if ((darwin && !name.consume_front("_")) || name.empty() || name.size() > 160 ||
        !std::ranges::all_of(name, [](unsigned char ch) { return ch >= 33 && ch <= 126; }))
      throw Error("native_import", "unexpected native adapter import name");
    if (compilerSupport(name, darwin) || declared.contains(name) ||
        declared.contains(sourceAPI(name, darwin)))
      continue;
    throw Error("native_import", contract.at("library").string() + " imports " + name.str() +
                                     " without a wrapper.calls declaration");
  }
}
} // namespace graphc::packages::internal
