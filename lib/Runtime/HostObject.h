#pragma once

#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <cstring>
#include <llvm/ADT/StringRef.h>
#include <llvm/BinaryFormat/Magic.h>
#ifdef __APPLE__
#include <llvm/BinaryFormat/MachO.h>
#else
#include <llvm/BinaryFormat/ELF.h>
#endif

namespace graphc::host {
// A last check for the raw-object C++ entry points, which can accept objects
// from other engines. Inspect just the fixed header before invoking ORC or cc.
// This tests format and architecture only. Authenticity is a separate policy.
inline void requireNative(std::string_view bytes, NodeID id) {
#ifdef __APPLE__
  llvm::MachO::mach_header_64 header;
  if (bytes.size() >= sizeof(header) &&
      llvm::identify_magic(llvm::StringRef(bytes)) == llvm::file_magic::macho_object) {
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic == llvm::MachO::MH_MAGIC_64 &&
        header.cputype == llvm::MachO::CPU_TYPE_ARM64)
      return;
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
