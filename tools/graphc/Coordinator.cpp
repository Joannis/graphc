#include "Deployment.h"
#include <algorithm>
#include <limits>
#include <sys/stat.h>

namespace graphc::deploy {
namespace {
std::string journalFile(const Path &home, bool create) {
  // All local names are fixed or generated locally. A proposal never
  // supplies an installation directory, key path or executable path.
  auto file = home / "deployment.sqlite";
  if (create)
    mkdir(home.c_str(), 0700);
  if (!std::filesystem::is_directory(std::filesystem::symlink_status(home)) ||
      (!create && !std::filesystem::is_regular_file(std::filesystem::symlink_status(file))) ||
      std::filesystem::is_symlink(std::filesystem::symlink_status(file)))
    throw Error("deployment", "expected a private deployment directory");
  return file.string();
}
Value link(std::optional<Digest> id) { return id ? Value(id->hex()) : Value{}; }
void validateProbe(const Value &probe) {
  for (auto &[key, _] : probe.object())
    require(key == "args" || key == "expected" || key == "input" || key == "output",
            "unknown health check field");
  probe.at("args").array();
  (void)probe.at("expected");
  if (auto *input = probe.find("input"))
    (void)Input::parse(*input);
  if (auto *output = probe.find("output"))
    (void)Output::parse(*output);
  require(encode(probe).size() <= 64 * 1024, "health check exceeds 64 KiB");
}

void quorum(const Fleet &fleet, const Path &directory, const Proposal &proposal,
            const Receipts &receipts) {
  if (receipts.size() < fleet.quorum)
    throw Error("quorum", "not enough distinct ready replicas");
  for (auto &name : fleet.required)
    if (!receipts.contains(name))
      throw Error("quorum", "missing required replica " + name);
  size_t audited = 0;
  for (auto &[member, id] : receipts) {
    auto claim = exchange::openAttestation(directory, Role::Ready, id, fleet.key(member));
    bool audit = claim.at("audited").boolean();
    if (claim != proposal.readiness(member, audit))
      throw Error("readiness", "receipt does not cover this proposal", member);
    audited += audit;
  }
  if (audited < fleet.audits)
    throw Error("quorum", "not enough independent audits");
}
Value decisionBody(const Fleet &fleet, Digest proposal, const Receipts &receipts) {
  Object selected;
  for (auto &[member, id] : receipts)
    selected[member] = id.hex();
  return Object{{"fleet", fleet.id.hex()},
                {"proposal", proposal.hex()},
                {"receipts", std::move(selected)}};
}
} // namespace

Fleet Fleet::parse(const Value &value) {
  for (auto &[name, _] : value.object())
    require(name == "format" || name == "name" || name == "issuer" || name == "coordinator" ||
                name == "members" || name == "quorum" || name == "audits" ||
                name == "required",
            "unknown fleet field");
  require(value.at("format") == Format, "expected graphc.fleet/1");
  Journal::checkKey(value.at("name").string());
  Fleet fleet;
  fleet.issuer = digest(value, "issuer");
  fleet.coordinator = digest(value, "coordinator");
  std::set<Digest> pins{fleet.issuer, fleet.coordinator};
  require(pins.size() == 2, "use separate issuer and coordinator pins");
  for (auto &[name, pin] : value.at("members").object()) {
    Journal::checkKey(name);
    auto id = Digest::parse(pin.string());
    require(pins.insert(id).second, "worker identity reused across fleet roles");
    fleet.members.emplace(name, id);
  }
  fleet.quorum = value.at("quorum").unsignedInteger();
  if (auto *n = value.find("audits"))
    fleet.audits = n->unsignedInteger();
  require(!fleet.members.empty() && fleet.members.size() <= 64 && fleet.quorum >= 1 &&
              fleet.quorum <= fleet.members.size() && fleet.audits <= fleet.members.size(),
          "fleet requires 1..64 members and attainable thresholds");
  if (auto *names = value.find("required"))
    for (auto &name : names->array())
      require(fleet.members.contains(name.string()) &&
                  fleet.required.insert(name.string()).second,
              "unknown or duplicate required member");
  fleet.id = hash(Format, encode(value));
  return fleet;
}
std::string Fleet::member(Digest id) const {
  for (auto &[name, pin] : members)
    if (pin == id)
      return name;
  throw Error("untrusted", "signer is not a fleet member");
}
Digest Fleet::key(std::string_view name) const {
  if (auto it = members.find(name); it != members.end())
    return it->second;
  throw Error("untrusted", "unrecognized replica identity");
}

Local::Local(const Path &home, const Fleet &fleet, std::optional<std::string> init)
    : home(home), fleet(fleet), journal(journalFile(home, init.has_value())) {
  auto record = journal.head("identity");
  if (!record && init) {
    try {
      journal.publish("identity", {}, Object{{"fleet", fleet.id.hex()}, {"owner", *init}});
    } catch (const Error &e) {
      if (e.code != "conflict")
        throw;
    }
    record = journal.head("identity");
  }
  require(record.has_value(), "uninitialized deployment directory");
  owner = record->payload.at("owner").string();
  if (digest(record->payload, "fleet") != fleet.id || (init && owner != *init))
    throw Error("untrusted", "local fleet or role differs");
}
void Local::requireCoordinator() const {
  require(owner == Coordinator, "expected coordinator journal");
}
std::string Local::member() const {
  (void)fleet.key(owner);
  return owner;
}
Object Local::status() {
  auto head = journal.head("active");
  return Object{{"fleet", fleet.id.hex()},
                {"owner", owner},
                {"generation", head ? head->serial : 0},
                {"active", head ? head->payload : Value{}}};
}

Object Proposal::describe() const {
  return Object{{"proposal", id.hex()},
                {"epoch", epoch},
                {"previous", link(previous)},
                {"release", bundle.id.hex()},
                {"review", bundle.review.hex()},
                {"interface", bundle.manifest.at("interface")},
                {"health", hash("release-health/1", encode(probe)).hex()}};
}
Value Proposal::readiness(const std::string &member, bool audit) const {
  auto result = describe();
  result["member"] = member;
  result["audited"] = audit;
  result["evidence"] = bundle.manifest.at("evidence");
  result["artifact"] = bundle.manifest.at("artifact");
  return result;
}
Proposal Proposal::open(const Fleet &fleet, const Path &directory, Digest id) {
  auto record = exchange::openAttestation(directory, Role::Proposal, id, fleet.coordinator);
  require(record.object().size() == 5 && digest(record, "fleet") == fleet.id,
          "proposal for a different fleet");
  auto epoch = record.at("epoch").integer();
  std::optional<Digest> previous;
  if (!record.at("previous").isNull())
    previous = digest(record, "previous");
  require(epoch > 0 && (epoch == 1) == !previous, "invalid generation");
  auto bundle = release::Bundle::open(directory, digest(record, "release"), fleet.issuer);
  validateProbe(record.at("probe"));
  return {id, epoch, previous, std::move(bundle), record.at("probe")};
}
std::optional<Digest> Proposal::parent(const std::optional<Journal::Record> &head) const {
  if (!head && !previous && epoch == 1)
    return {};
  if (!head || !previous || head->serial != epoch - 1 ||
      digest(head->payload, "decision") != *previous)
    throw Error("conflict", "deployment generation changed or a predecessor is missing");
  if (head->payload.at("interface") != bundle.manifest.at("interface"))
    throw Error("interface_mismatch", "release changes the active entry interface");
  return head->digest;
}

Object propose(Local &local, const Path &directory, const Path &key, Digest release,
               std::optional<Digest> previous, const Value &probe) {
  local.requireCoordinator();
  validateProbe(probe);
  auto &fleet = local.fleet;
  auto head = local.journal.head("active");
  require(!head || head->serial < std::numeric_limits<int64_t>::max(), "generation limit");
  auto bundle = release::Bundle::open(directory, release, fleet.issuer);
  Proposal proposal{{}, head ? head->serial + 1 : 1, previous, std::move(bundle), probe};
  proposal.parent(head);
  Value body = Object{{"fleet", fleet.id.hex()},
                      {"epoch", proposal.epoch},
                      {"previous", link(previous)},
                      {"release", release.hex()},
                      {"probe", probe}};
  proposal.id = exchange::attest(directory, Role::Proposal, body, key, fleet.coordinator);
  return proposal.describe();
}

Object Decision::describe() const {
  auto result = proposal.describe();
  result["decision"] = id.hex();
  Object members;
  for (auto &[name, receipt] : receipts)
    members[name] = receipt.hex();
  result["receipts"] = std::move(members);
  return result;
}
Decision Decision::open(const Fleet &fleet, const Path &directory, Digest id) {
  auto body = exchange::openAttestation(directory, Role::Decision, id, fleet.coordinator);
  auto candidate = Proposal::open(fleet, directory, digest(body, "proposal"));
  Receipts selected;
  for (auto &[member, record] : body.at("receipts").object())
    selected.emplace(member, Digest::parse(record.string()));
  require(body == decisionBody(fleet, candidate.id, selected),
          "decision for a different fleet");
  quorum(fleet, directory, candidate, selected);
  return {id, std::move(candidate), std::move(selected)};
}
void Decision::copyPrerequisites(const Path &source, const Path &local) const {
  auto copy = [&](Role role, Digest id) {
    exchange::copyAttestation(source, local, role, id);
  };
  copy(Role::Release, proposal.bundle.id);
  copy(Role::Proposal, proposal.id);
  for (auto &[name, receipt] : receipts)
    copy(Role::Ready, receipt);
}

Object commit(Local &local, const Path &directory, const Path &key, Digest proposal,
              const Receipts &receipts) {
  local.requireCoordinator();
  auto &fleet = local.fleet;
  auto candidate = Proposal::open(fleet, directory, proposal);
  quorum(fleet, directory, candidate, receipts);
  auto body = decisionBody(fleet, proposal, receipts);
  auto id = exchange::attestationID(Role::Decision, body, key, fleet.coordinator);
  Decision decision{id, std::move(candidate), receipts};
  auto result = decision.describe();
  auto head = local.journal.head("active");
  bool replay = head && digest(head->payload, "decision") == id;
  if (!replay) {
    auto parent = decision.proposal.parent(head);
    // Persist everything needed to recover an interrupted publication,
    // including the exact set of receipts selected by the operator.
    decision.copyPrerequisites(directory, local.home);
    syncDirectory(local.home);
    // Compare and swap before exposing any decision signature. Even if
    // carriers race, only one child of a committed decision can escape.
    local.journal.publish("active", parent, result, proposal.hex());
  } else
    require(head->payload == result, "changed decision state");
  auto published = exchange::attest(directory, Role::Decision, body, key, fleet.coordinator);
  require(published == id, "decision identity changed on publication");
  syncDirectory(directory);
  result["replayed"] = replay;
  return result;
}

Object recover(Local &local, const Path &directory, const Path &key, Digest proposal) {
  local.requireCoordinator();
  const auto &fleet = local.fleet;
  auto record = local.journal.receipt("active", proposal.hex());
  if (!record)
    throw Error("not_committed", "no decision committed for this proposal");
  auto candidate = Proposal::open(fleet, local.home, proposal);
  Receipts receipts;
  for (auto &[member, value] : record->payload.at("receipts").object())
    receipts.emplace(member, Digest::parse(value.string()));
  quorum(fleet, local.home, candidate, receipts);
  auto body = decisionBody(fleet, proposal, receipts);
  auto id = exchange::attestationID(Role::Decision, body, key, fleet.coordinator);
  Decision decision{id, std::move(candidate), std::move(receipts)};
  auto result = decision.describe();
  require(record->payload == result && decision.proposal.epoch == record->serial,
          "inconsistent committed decision");
  decision.copyPrerequisites(local.home, directory);
  auto published = exchange::attest(directory, Role::Decision, body, key, fleet.coordinator);
  require(published == id, "decision identity changed on recovery");
  syncDirectory(directory);
  result["replayed"] = true;
  return result;
}
} // namespace graphc::deploy
