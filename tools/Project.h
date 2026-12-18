#pragma once
#include "Options.h"

namespace graphc {
struct Project {
  std::filesystem::path root, database, packages;
  bool inferred = false;
  bool existing = false;

  static bool localFile(const std::filesystem::path &);
  static bool localDirectory(const std::filesystem::path &);
  static Project discover(const ProjectOptions &);
  std::shared_ptr<const packages::Sources> sources() const;
  void configure(SessionOptions &, const ProjectOptions &) const;
  void ignoreLocalFiles() const;
  Value description() const;
  std::unique_ptr<Store> open() const;
};
} // namespace graphc
