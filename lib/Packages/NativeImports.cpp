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
    // glibc fortify adds the pollfd buffer size to poll's three arguments.
    if (name == "__poll_chk")
      return "poll";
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

#ifdef GRAPHC_SANITIZED
// Match the sanitizer instrumentation emitted by the standalone C
// driver. Even a C aggregate initializer can generate __asan_memset.
// Neither sanitizer namespace is exempt as a whole.
bool sanitizerSupport(llvm::StringRef name, bool darwin) {
  if (name.consume_front("__ubsan_handle_"))
    return llvm::StringSwitch<bool>(name)
        .Cases({"add_overflow_abort", "sub_overflow_abort", "mul_overflow_abort",
                "negate_overflow_abort", "divrem_overflow_abort", "shift_out_of_bounds_abort",
                "out_of_bounds_abort", "pointer_overflow_abort", "type_mismatch_v1_abort",
                "nonnull_arg_abort", "load_invalid_value_abort", "builtin_unreachable"},
               true)
        .Default(false);
  if (!name.consume_front("__asan_"))
    return darwin ? name == "__cxa_atexit" || name == "__dso_handle"
                  : name == "__start_asan_globals" || name == "__stop_asan_globals";
  if (name.consume_front("report_load") || name.consume_front("report_store"))
    return llvm::StringSwitch<bool>(name)
        .Cases({"1", "2", "4", "8", "16", "_n"}, true)
        .Default(false);
  if (name.consume_front("stack_malloc_") || name.consume_front("stack_free_"))
    return name == "10" || (name.size() == 1 && name[0] >= '0' && name[0] <= '9');
  if (darwin && name.consume_front("version_mismatch_check_apple_clang_"))
    return llvm::StringSwitch<bool>(name)
        .Cases({"1600", "1700", "1800", "1900", "2000", "2100"}, true)
        .Default(false);
  return llvm::StringSwitch<bool>(name)
      .Cases({"init", "version_mismatch_check_v8", "option_detect_stack_use_after_return",
              "shadow_memory_dynamic_address", "handle_no_return", "memcpy", "memset",
              "memmove", "set_shadow_00", "set_shadow_f5", "set_shadow_f8",
              "register_globals", "unregister_globals"},
             true)
      .Cases({"register_image_globals", "unregister_image_globals"}, darwin)
      .Cases({"register_elf_globals", "unregister_elf_globals"}, !darwin)
      .Case("poison_stack_memory", !darwin) // GCC stack lifetime instrumentation.
      .Default(false);
}
#endif

bool compilerSupport(llvm::StringRef name, bool darwin) {
#ifdef GRAPHC_SANITIZED
  if (sanitizerSupport(name, darwin))
    return true;
#endif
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
