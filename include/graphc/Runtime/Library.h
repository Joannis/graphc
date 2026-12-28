#pragma once

#include "graphc/Lowering/Compiler.h"
#include "graphc/Semantics/Module.h"

namespace graphc {
// A stable name for both an exported object and its archive member.
std::string objectFilename(NodeID id);

// Supply trusted, materialized compileUnits results for one target. The bytes
// include the linker's symbol index and no references to external files.
// Link one implementation of graphc_fail separately (e.g. cFailureHandler()).
// An optional interface pin object becomes the last member.
std::string staticLibrary(const Target &, std::span<const CompiledUnit> units,
                          std::string_view pin = {});

// The language-neutral description of the public exports among the units, see
// RFC 0151. The library manifest carries it as `binding`.
Object bindingInterface(const Snapshot &, const ExportTable &,
                        std::span<const CompiledUnit> units, const Target &);
// An object that defines only the pin symbol from the description. A binding
// references the symbol so that linking a different interface fails.
std::string interfacePin(const Target &, const std::string &name);
} // namespace graphc
