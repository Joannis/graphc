#include "graphc/API/JSON.h"
#include "graphc/Verification/Certificate.h"
#include <fstream>
#include <iostream>

using namespace graphc;

namespace {
std::string read(std::istream &in) {
  constexpr size_t limit = 16 * 1024 * 1024;
  std::string text;
  std::array<char, 16384> chunk;
  while (in) {
    in.read(chunk.data(), chunk.size());
    auto size = static_cast<size_t>(in.gcount());
    if (size > limit - text.size())
      throw Error("limit", "certificate exceeds 16 MiB");
    text.append(chunk.data(), size);
  }
  if (!in.eof() || in.bad())
    throw Error("file", "unable to read certificate");
  return text;
}
} // namespace

int main(int argc, char **argv) try {
  if (argc != 4 || std::string_view(argv[2]) != "--expect")
    throw Error("usage", "graph-proof FILE|- --expect THEOREM_DIGEST");
  auto expected = Digest::parse(argv[3]);
  std::ifstream file;
  std::istream *input = &std::cin;
  if (std::string_view(argv[1]) != "-") {
    file.open(argv[1], std::ios::binary);
    if (!file)
      throw Error("file", "cannot open certificate");
    input = &file;
  }
  auto certificate = parseDocument(read(*input));
  auto result = certificate::check(certificate, expected);
  std::cout << json(result) << "\n";
  return 0;
} catch (const Error &error) {
  std::cerr << json(Object{{"error", error.code}, {"message", error.what()}}) << "\n";
  return 1;
} catch (const std::exception &) {
  std::cerr << "{\"error\":\"certificate\",\"message\":\"invalid certificate\"}\n";
  return 1;
}
