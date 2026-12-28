#pragma once

#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <cstring>
#include <llvm/ADT/StringRef.h>
#include <llvm/BinaryFormat/Magic.h>
#ifdef __APPLE__
#include "graphc/Lowering/Compiler.h"
#include <llvm/BinaryFormat/MachO.h>
#else
#include <llvm/BinaryFormat/ELF.h>
#endif
#include <llvm/Object/MachO.h>
#include <llvm/TextAPI/Platform.h>

namespace graphc::host {
// macOS, iOS and the iOS simulator share a format and architecture. Only the
// build version tells them apart. Mac adapters from older tools may lack one.
inline bool matchesPlatform(const llvm::Triple &triple,
                            const llvm::object::ObjectFile &object) {
  auto *file = llvm::dyn_cast<llvm::object::MachOObjectFile>(&object);
  if (!file)
    return true;
  bool matched = triple.isMacOSX();
  for (const auto &command : file->load_commands()) {
    if (command.C.cmd != llvm::MachO::LC_BUILD_VERSION)
      continue;
    matched = true;
    if (file->getBuildVersionLoadCommand(command).platform !=
        llvm::MachO::mapToPlatformType(triple))
      return false;
  }
  return matched;
}

// A last check for the raw-object C++ entry points, which can accept objects
// from other engines. Inspect the header and platform before invoking ORC or cc.
// This is a compatibility check. Authenticity is a separate policy.
inline void requireNative(std::string_view bytes, NodeID id) {
#ifdef __APPLE__
  llvm::MachO::mach_header_64 header;
  if (bytes.size() >= sizeof(header) &&
      llvm::identify_magic(llvm::StringRef(bytes)) == llvm::file_magic::macho_object) {
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic == llvm::MachO::MH_MAGIC_64 &&
        header.cputype == llvm::MachO::CPU_TYPE_ARM64) {
      auto object = llvm::object::ObjectFile::createObjectFile(
          llvm::MemoryBufferRef(llvm::StringRef(bytes), "unit.o"));
      if (!object)
        llvm::consumeError(object.takeError());
      else if (matchesPlatform(llvm::Triple(Target::native().triple), **object))
        return;
    }
  }
#else
  llvm::ELF::Elf64_Ehdr header;
#if defined(__aarch64__)
  constexpr auto arch = llvm::ELF::EM_AARCH64;
#else
  constexpr auto arch = llvm::ELF::EM_X86_64;
#endif
  if (bytes.size() >= sizeof(header) &&
      llvm::identify_magic(llvm::StringRef(bytes)) == llvm::file_magic::elf_relocatable) {
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.e_ident[llvm::ELF::EI_CLASS] == llvm::ELF::ELFCLASS64 &&
        header.e_ident[llvm::ELF::EI_DATA] == llvm::ELF::ELFDATA2LSB &&
        header.e_machine == arch)
      return;
  }
#endif
  throw Error("target", "expected a relocatable object for the native target", id.str());
}
} // namespace graphc::host
