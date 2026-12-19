#pragma once
#include "Release.h"
#include "graphc/Graph/Journal.h"

namespace graphc::deploy {
using Path = std::filesystem::path;
using exchange::Role;
inline constexpr auto Coordinator = "@coordinator";
inline constexpr std::string_view Format = "graphc.fleet/1";
Array usage();
void syncDirectory(const Path &);
Value command(int, char **);
using Receipts = std::map<std::string, Digest, std::less<>>;

struct Fleet {
  Digest id, issuer, coordinator;
  Receipts members;
  size_t quorum = 0, audits = 0;
  std::set<std::string> required;
  static Fleet parse(const Value &);
  std::string member(Digest) const;
  Digest key(std::string_view name) const;
};
struct Local {
  Path home;
  const Fleet &fleet;
  Journal journal;
  std::string owner;
  // A directory has one immutable role and fleet configuration.
  Local(const Path &, const Fleet &, std::optional<std::string> init = {});
  void requireCoordinator() const;
  std::string member() const;
  Object status();
};
struct Proposal {
  Digest id;
  int64_t epoch;
  std::optional<Digest> previous;
  release::Bundle bundle;
  Value probe;
  static Proposal open(const Fleet &, const Path &, Digest);
  // A proposal can change code and evidence, but an interface change
  // needs a new, separately approved fleet.
  std::optional<Digest> parent(const std::optional<Journal::Record> &) const;
  Object describe() const;
  Value readiness(const std::string &member, bool audit) const;
};
struct Decision {
  Digest id;
  Proposal proposal;
  Receipts receipts;
  static Decision open(const Fleet &, const Path &, Digest);
  void copyPrerequisites(const Path &source, const Path &local) const;
  Object describe() const;
};

Object propose(Local &, const Path &, const Path &key, Digest release,
               std::optional<Digest> previous, const Value &probe);
Object commit(Local &, const Path &, const Path &key, Digest proposal, const Receipts &);
Object recover(Local &, const Path &, const Path &key, Digest proposal);
Object prepare(Local &, const Path &, const Path &key, Digest proposal,
               const SessionOptions &, bool audit);
Object activate(Local &, const Path &, Digest decision, const SessionOptions &);
Object serving(Local &, std::optional<Digest> decision, const SessionOptions &);
Object run(Local &, Digest decision, const SessionOptions &, const Value &args);

inline void require(bool test, std::string_view reason) {
  if (!test)
    throw Error("deployment", std::string(reason));
}
inline Digest digest(const Value &data, std::string_view field) {
  return Digest::parse(data.at(field).string());
}
} // namespace graphc::deploy
