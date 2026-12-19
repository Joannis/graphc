#include "Machine.h"
#include <llvm/BinaryFormat/ELF.h>
#include <llvm/BinaryFormat/MachO.h>
#include <llvm/MC/MCAsmInfo.h>
#include <llvm/MC/MCContext.h>
#include <llvm/MC/MCDisassembler/MCDisassembler.h>
#include <llvm/MC/MCInst.h>
#include <llvm/MC/MCInstrInfo.h>
#include <llvm/MC/MCRegisterInfo.h>
#include <llvm/MC/MCSubtargetInfo.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Object/MachO.h>
#include <llvm/Support/TargetSelect.h>
#include <mutex>

namespace graphc::detail::machine {
namespace {
using namespace llvm::object;
template <typename T> T take(llvm::Expected<T> value) {
  if (!value) {
    llvm::consumeError(value.takeError());
    unsupported("invalid object structure");
  }
  return std::move(*value);
}

std::string name(const SymbolRef &symbol, bool darwin) {
  auto label = take(symbol.getName());
  if (darwin)
    require(label.consume_front("_"), "invalid Mach-O external name");
  require(!label.empty() && label.size() <= 128, "invalid symbol");
  return label.str();
}

struct Relocation {
  std::string symbol;
  std::string constant;
  int64_t relativeEnd = 4;
};

struct Decoder {
  bool arm, darwin;
  std::unique_ptr<llvm::MCRegisterInfo> registers;
  std::unique_ptr<llvm::MCAsmInfo> assembler;
  std::unique_ptr<llvm::MCSubtargetInfo> subtarget;
  std::unique_ptr<llvm::MCInstrInfo> names;
  std::unique_ptr<llvm::MCContext> context;
  std::unique_ptr<llvm::MCDisassembler> decoder;
  size_t instructions = 0;

  explicit Decoder(const Target &target) {
    target.validate();
    // Target registration and tables are provided by the code generator.
    static std::once_flag initialized;
    std::call_once(initialized, [] {
      LLVMInitializeAArch64Disassembler();
      LLVMInitializeX86Disassembler();
    });
    llvm::Triple triple(target.triple);
    arm = triple.isAArch64();
    darwin = triple.isOSDarwin();
    std::string error;
    auto *backend = llvm::TargetRegistry::lookupTarget(triple, error);
    require(backend, "missing LLVM target");
    registers.reset(backend->createMCRegInfo(triple));
    require(bool(registers), "missing target registers");
    assembler.reset(backend->createMCAsmInfo(*registers, triple, llvm::MCTargetOptions{}));
    names.reset(backend->createMCInstrInfo());
    subtarget.reset(backend->createMCSubtargetInfo(triple, target.cpu, target.features));
    require(assembler && names && subtarget, "missing LLVM decoding tables");
    context = std::make_unique<llvm::MCContext>(triple, assembler.get(), registers.get(),
                                                subtarget.get());
    decoder.reset(backend->createMCDisassembler(*subtarget, *context));
    require(bool(decoder), "missing LLVM instruction decoder");
  }

  Relocation read(const ObjectFile &object, RelocationRef rel) const {
    auto sym = rel.getSymbol();
    require(sym != object.symbol_end(), "missing relocation symbol");
    auto flags = take(sym->getFlags());
    require(!(flags & SymbolRef::SF_Weak), "weak relocation");
    if (darwin) {
      auto &file = llvm::cast<MachOObjectFile>(object);
      auto info = file.getRelocation(rel.getRawDataRefImpl());
      require(rel.getType() == llvm::MachO::ARM64_RELOC_BRANCH26 &&
                  !file.isRelocationScattered(info) &&
                  file.getPlainRelocationExternal(info) && file.getAnyRelocationPCRel(info) &&
                  file.getAnyRelocationLength(info) == 2,
              "unmodeled Mach-O text relocation");
    } else {
      auto addend = take(ELFRelocationRef(rel).getAddend());
      if (!arm && rel.getType() == llvm::ELF::R_X86_64_PC32) {
        auto section = take(sym->getSection());
        require(section != object.section_end() && !(flags & SymbolRef::SF_Global) &&
                    take(section->getName()).starts_with(".rodata.cst") &&
                    !(ELFSectionRef(*section).getFlags() &
                      (llvm::ELF::SHF_WRITE | llvm::ELF::SHF_EXECINSTR)) &&
                    (addend == -4 || addend == -5),
                "unsupported constant pool");
        auto data = take(section->getContents());
        auto offset = take(sym->getAddress());
        require(offset < data.size(), "constant outside its section");
        return {{}, data.substr(offset, 16).str(), -addend};
      }
      require(arm ? (rel.getType() == llvm::ELF::R_AARCH64_CALL26 && !addend)
                  : (rel.getType() == llvm::ELF::R_X86_64_PLT32 && addend == -4),
              "unmodeled ELF text relocation");
    }
    require(flags & SymbolRef::SF_Global, "non-global code reference");
    return {name(*sym, darwin), {}};
  }

  void add(Image &image, NodeID id, const std::string &bytes) {
    auto file = take(ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "graphc")));
    require(file->isLittleEndian() && file->isRelocatableObject() &&
                file->getBytesInAddress() == 8 &&
                (darwin ? file->isMachO() : file->isELF()) &&
                file->getArch() == (arm ? llvm::Triple::aarch64 : llvm::Triple::x86_64),
            "wrong object format or target");
    std::optional<SectionRef> section;
    for (auto part : file->sections()) {
      if (!part.isText())
        continue;
      require(!section && !part.isVirtual() && !part.isCompressed() && !part.getAddress() &&
                  take(part.getName()) == (darwin ? "__text" : ".text"),
              "unexpected code section");
      section = part;
    }
    require(section.has_value(), "missing code");
    auto text = take(section->getContents());
    std::map<int64_t, std::string> starts;
    for (auto sym : file->symbols()) {
      auto flags = take(sym.getFlags());
      if (!(flags & SymbolRef::SF_Global) || flags & SymbolRef::SF_Undefined)
        continue;
      auto part = take(sym.getSection());
      require(!(flags & SymbolRef::SF_Weak) && part != file->section_end() &&
                  *part == *section,
              "unexpected external definition");
      auto label = name(sym, darwin);
      require(label == symbol(id) || label == entrySymbol(id) || label == frameSymbol(id),
              "unexpected defined symbol");
      auto address = take(sym.getAddress());
      require(address < text.size() && starts.emplace(address, label).second,
              "invalid symbol offset");
    }
    require(starts.size() == 2 && starts.begin()->first == 0 &&
                starts.begin()->second == symbol(id),
            "expected one function and its worker entry");

    std::map<int64_t, Relocation> relocs;
    for (auto part : file->sections()) {
      if (darwin) {
        if (part != *section)
          continue;
      } else {
        auto relocated = take(part.getRelocatedSection());
        if (relocated == file->section_end())
          continue;
        if (take(relocated->getName()).starts_with(".rodata.cst"))
          require(part.relocation_begin() == part.relocation_end(), "relocated literal pool");
        if (*relocated != *section)
          continue;
      }
      for (auto rel : part.relocations())
        require(rel.getOffset() < text.size() &&
                    relocs.emplace(rel.getOffset(), read(*file, rel)).second,
                "invalid or overlapping relocations");
    }

    Procedure *body = nullptr;
    auto next = starts.begin();
    for (int64_t pc = 0; pc < static_cast<int64_t>(text.size());) {
      require(++instructions <= 131072, "more than 131072 object instructions");
      if (next != starts.end() && next->first == pc) {
        auto [it, ok] = image.emplace(next->second, Procedure{pc});
        require(ok, "duplicate definition");
        body = &it->second;
        ++next;
      }
      require(body && (next == starts.end() || next->first > pc),
              "entry in the middle of an instruction");
      uint64_t size = 0;
      llvm::MCInst decoded;
      llvm::ArrayRef<uint8_t> code(reinterpret_cast<const uint8_t *>(text.data() + pc),
                                   text.size() - pc);
      auto status = decoder->getInstruction(decoded, size, code, pc, llvm::nulls());
      require(status == llvm::MCDisassembler::Success && size && size <= code.size() &&
                  (!arm || size == 4),
              "invalid machine instruction");
      Instruction inst{pc, pc + static_cast<int64_t>(size),
                       names->getName(decoded.getOpcode()).str()};
      for (auto &arg : decoded) {
        if (arg.isReg())
          inst.operands.push_back({arg.getReg() ? registers->getName(arg.getReg()) : "-"});
        else if (arg.isImm())
          inst.operands.push_back({{}, arg.getImm()});
        else
          unsupported("unexpected encoded operand");
      }
      if (!arm && !inst.op.starts_with("NOOP")) {
        // Reject unmodeled prefix semantics, including altered addressing.
        for (auto byte : code.take_front(size)) {
          if (byte == 0x66 || (byte >= 0x40 && byte <= 0x4f))
            continue;
          if (byte == 0xf2 || byte == 0xf3) {
            require(inst.op.find("SS") != std::string::npos ||
                        inst.op.find("SD") != std::string::npos ||
                        inst.op.starts_with("MOVQ"),
                    "unmodeled x86 prefix");
            continue;
          }
          require(byte != 0xf0 && byte != 0x67 && byte != 0x2e && byte != 0x36 &&
                      byte != 0x3e && byte != 0x26 && byte != 0x64 && byte != 0x65,
                  "unmodeled x86 prefix");
          break;
        }
      }
      auto fixup = relocs.lower_bound(pc);
      if (fixup != relocs.end() && fixup->first < inst.next) {
        auto relativeEnd = fixup->second.relativeEnd;
        require(fixup->first == inst.next - relativeEnd, "unexpected relocation offset");
        if (!fixup->second.symbol.empty()) {
          require((arm ? (inst.op == "BL" && size == 4)
                       : (inst.op == "CALL64pcrel32" && size == 5)) &&
                      inst.imm(0) == 0,
                  "relocation must bind a direct call");
          inst.target = std::move(fixup->second.symbol);
        } else {
          bool withImmediate = inst.op == "CMPSSrmi_Int" || inst.op == "CMPSDrmi_Int";
          require(!arm && size > uint64_t(relativeEnd) &&
                      relativeEnd == (withImmediate ? 5 : 4),
                  "invalid constant relocation");
          for (unsigned j = 0; j < 4; ++j)
            require(!code[size - relativeEnd + j], "invalid constant displacement");
          inst.constant = std::move(fixup->second.constant);
        }
        relocs.erase(fixup);
      }
      pc = inst.next;
      body->instructions.emplace(inst.pc, std::move(inst));
    }
    require(next == starts.end() && relocs.empty(), "unbound symbol or relocation");
  }
};
} // namespace

Image readImage(const Target &target, const Objects &objects) {
  Decoder decoder(target);
  Image image;
  for (auto &[id, bytes] : objects)
    decoder.add(image, id, bytes);
  for (auto &[name, body] : image)
    for (auto &[pc, op] : body.instructions)
      if (!op.target.empty() && op.target != "graphc_fail")
        require(op.target.starts_with("graphc_fn_") && image.contains(op.target),
                "call outside the pinned implementation closure");
  return image;
}
} // namespace graphc::detail::machine
