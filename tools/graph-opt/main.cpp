#include "graphc/Lowering/Compiler.h"
#include <iostream>
#include <iterator>

int main(int argc, char **argv) {
  try {
    constexpr auto Usage = "graph-opt --lower-to-llvm|--emit-llvm < module.mlir";
    if (argc == 2 &&
        (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
      std::cout << Usage << '\n';
      return 0;
    }
    if (argc != 2 || (std::string_view(argv[1]) != "--lower-to-llvm" &&
                      std::string_view(argv[1]) != "--emit-llvm"))
      throw graphc::Error("usage", Usage);
    std::string text(std::istreambuf_iterator<char>(std::cin), {});
    std::cout << graphc::lowerMLIR(text, graphc::NodeID::named("graph-opt"),
                                   graphc::Target::native(),
                                   std::string_view(argv[1]) == "--lower-to-llvm")
              << '\n';
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
