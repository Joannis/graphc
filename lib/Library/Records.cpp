#include "../Verification/Differentiation.h"
#include "../Verification/Optimization.h"
#include "Bindings.h"
#include "Dataflow.h"
#include "Generics.h"
#include "Templates.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Packages/Native.h"
#include "graphc/Runtime/Async.h"
#include <algorithm>
#include <set>

namespace graphc::library {
namespace {
using D = DependencyKind;
using K = NodeKind;

constexpr std::pair<std::string_view, K> formats[] = {
    {Capability, K::Interface},      {Specification, K::Interface},
    {Implementation, K::Operation},  {Applicability, K::Effect},
    {Evidence, K::Environment},      {Resolution, K::Environment},
    {Dataflow, K::Environment},      {Bounded, K::Environment},
    {Generic, K::Operation},         {SelectedResult, K::Environment},
    {Hierarchy, K::Environment},     {CheckedFlow, K::Environment},
    {Template, K::Operation},        {Specialization, K::Environment},
    {Derivative, K::Environment},    {Optimization, K::Environment},
    {Tuning, K::Environment},        {AsyncPlan::Format, K::Environment},
    {tensor::Format, K::Environment}};

std::string_view format(const Value &payload) {
  if (auto *obj = std::get_if<Object>(&payload.data)) {
    auto entry = obj->find("format");
    if (entry != obj->end())
      if (auto *label = std::get_if<std::string>(&entry->second.data))
        return *label;
  }
  return {};
}
NodeID ref(const Value &data, std::string_view key) {
  return NodeID::parse(data.at(key).string());
}
void require(bool ok, std::string message) {
  if (!ok)
    throw Error("library", std::move(message));
}
void fields(const Value &data, std::initializer_list<std::string_view> names) {
  require(data.object().size() == names.size(), "unexpected semantic record fields");
  for (auto key : names)
    data.at(key);
}
void strings(const Value &data, size_t limit = 32) {
  require(data.array().size() <= limit, "too many descriptors");
  std::set<std::string_view> distinct;
  for (auto &item : data.array())
    require(!item.string().empty() && item.string().size() <= 256 &&
                distinct.insert(item.string()).second,
            "invalid or duplicate descriptor");
}
const Node &link(const Snapshot &snapshot, const Node &source, std::string_view key,
                 std::string_view expected) {
  const auto &node = snapshot.at(ref(source.payload, key));
  require(is(node, expected), "invalid " + std::string(key) + " reference");
  return node;
}
void checkEvidence(const Snapshot &snapshot, const Node &evidence) {
  auto subject = ref(evidence.payload, "subject");
  auto sig = readSignature(snapshot, subject);
  for (auto &refID : evidence.payload.at("obligations").array()) {
    const auto &obligation = snapshot.at(NodeID::parse(refID.string()));
    require((obligation.kind == K::Test || obligation.kind == K::Contract) &&
                ref(obligation.payload, "subject") == subject,
            "unrelated verification obligation");
  }
  for (auto &law : evidence.payload.at("challenges").array()) {
    fields(law, {"requires", "ensures"});
    checkPredicate(law.at("requires"), sig, false);
    checkPostcondition(law.at("ensures"), sig);
  }
}
void checkImplementation(const Snapshot &snapshot, const Node &impl) {
  const auto &cap = link(snapshot, impl, "capability", Capability);
  const auto &spec = link(snapshot, impl, "specification", Specification);
  const auto &app = link(snapshot, impl, "applicability", Applicability);
  const auto &evidence = link(snapshot, impl, "evidence", Evidence);
  auto subject = ref(impl.payload, "subject");
  auto sig = readSignature(snapshot, subject, true);
  require(ref(spec.payload, "capability") == cap.id &&
              ref(evidence.payload, "subject") == subject &&
              spec.payload.at("signature") == sig.description(),
          "inconsistent implementation binding");
  require(sig.capabilities.empty() == app.payload.at("external").isNull(),
          "external implementations must describe their trust boundary");
  if (!sig.capabilities.empty()) {
    const auto &external = app.payload.at("external");
    if (packages::isNativeABI(external.at("abi"))) {
      auto &operations = external.at("operations").object();
      for (const auto &[name, abi] : sig.capabilities)
        require(operations.contains(name) &&
                    operations.at(name).at("interface") == abi.value(),
                "native operation does not match implementation: " + name);
    } else {
      require(external.at("permissions") == capabilityTable(sig.capabilities),
              "external permissions do not match function requirements");
    }
  }

  bool hasTest = false, hasClaim = false;
  for (auto &value : evidence.payload.at("obligations").array()) {
    const auto &node = snapshot.at(NodeID::parse(value.string()));
    if (node.kind == K::Test) {
      hasTest = true;
      continue;
    }
    if (node.kind != K::Contract)
      continue; // checkEvidence diagnoses invalid links.
    const auto &claim = node.payload.at("contract");
    if (claim.at("requires") == spec.payload.at("requires") &&
        claim.at("ensures") == spec.payload.at("ensures"))
      hasClaim = true;
  }
  require(hasTest, "an implementation needs test evidence");
  require(hasClaim || spec.payload.at("ensures").isNull(),
          "the declared guarantee has no matching contract");
}
} // namespace

bool reserved(const Value &payload) {
  auto tag = format(payload);
  for (auto [known, kind] : formats)
    if (tag.starts_with(known.substr(0, known.size() - 1)))
      return true;
  return false;
}
bool is(const Node &node, std::string_view tag) {
  if (format(node.payload) != tag)
    return false;
  return std::ranges::find(formats, std::pair{tag, node.kind}) != std::end(formats);
}

bool isResolution(const Node &node) {
  return node.kind == K::Environment && resolutionFormat(format(node.payload));
}

Node record(NodeID id, const Value &data, Value metadata) try {
  auto tag = format(data);
  std::vector<Dependency> edges;
  auto descriptor =
      std::ranges::find_if(formats, [&](auto field) { return field.first == tag; });
  if (descriptor == std::end(formats))
    throw Error("library", "unknown semantic library record");
  if (tag == tensor::Format) {
    for (auto kernel : tensor::kernels(data))
      edges.push_back({kernel, D::Interface});
  } else if (tag == AsyncPlan::Format) {
    for (auto handler : AsyncPlan::parse(data).handlers)
      edges.push_back({handler, D::Interface});
    std::sort(edges.begin(), edges.end());
  } else if (tag == Capability) {
    fields(data, {"format", "key", "version", "description", "terms"});
    require(validCapability(data.at("key").string()), "invalid capability key");
    auto &doc = data.at("description").string();
    require(!doc.empty() && doc.size() <= 1024, "expected a short capability description");
    strings(data.at("terms"));
  } else if (tag == Specification) {
    fields(data, {"format", "capability", "version", "signature", "requires", "ensures",
                  "properties"});
    edges.push_back({ref(data, "capability"), D::Interface});
    auto sig = Signature::fromPayload(data.at("signature"));
    require(sig.description() == data.at("signature"), "expected a canonical signature");
    checkPredicate(data.at("requires"), sig, false);
    if (!data.at("ensures").isNull())
      checkPostcondition(data.at("ensures"), sig);
    strings(data.at("properties"));
  } else if (tag == Implementation) {
    fields(data, {"format", "version", "subject", "capability", "specification",
                  "applicability", "evidence", "strategy"});
    require(Type::validLabel(data.at("strategy").string()),
            "invalid implementation strategy");
    edges = {{ref(data, "subject"), D::Implementation},
             {ref(data, "capability"), D::Interface},
             {ref(data, "specification"), D::Contract},
             {ref(data, "applicability"), D::Effect},
             {ref(data, "evidence"), D::Environment}};
  } else if (tag == Applicability) {
    fields(data, {"format", "targets", "features", "constraints", "estimates", "numeric",
                  "limitations", "external"});
    strings(data.at("targets"));
    require(!data.at("targets").array().empty(), "missing supported targets");
    strings(data.at("features"));
    strings(data.at("limitations"));
    data.at("numeric").string();
    data.at("constraints").object();
    for (auto &[key, value] : data.at("estimates").object())
      require(Type::validLabel(key) && value.string().size() <= 128,
              "invalid resource estimate");
    const auto &external = data.at("external");
    if (!external.isNull() && packages::isNativeABI(external.at("abi"))) {
      packages::validateNativeContract(external);
      require(data.at("targets") == external.at("targets"),
              "native target declarations must agree");
    } else if (!external.isNull()) {
      fields(external,
             {"abi", "version", "ownership", "permissions", "assumptions", "effects"});
      require(external.at("abi").string() == "graphc.provider/1" &&
                  !external.at("version").string().empty() &&
                  external.at("ownership") == "value",
              "invalid external ABI binding");
      external.at("permissions").object();
      strings(external.at("assumptions"));
      strings(external.at("effects"));
    }
  } else if (tag == Evidence) {
    fields(data, {"format", "subject", "obligations", "challenges"});
    edges.push_back({ref(data, "subject"), D::Implementation});
    strings(data.at("obligations"), 256);
    for (auto &claim : data.at("obligations").array())
      edges.push_back({NodeID::parse(claim.string()), D::Contract});
    require(data.at("challenges").array().size() <= 8, "too many challenges");
  } else if (tag == Tuning) {
    fields(data,
           {"format", "entry", "source", "chosen", "profiles", "policy", "environment",
            "source_binding", "chosen_binding", "epoch", "previous", "binding", "proof"});
    detail::pgo::checkDecision(data);
    require(id == detail::pgo::tuningManifest(ref(data, "source")),
            "expected canonical tuning manifest");
    edges = {{ref(data, "entry"), D::Implementation}, {ref(data, "source"), D::Environment}};
    if (data.at("source") != data.at("chosen"))
      edges.push_back({ref(data, "chosen"), D::Environment});
  } else if (tag == Optimization) {
    fields(data, {"format", "entry", "source", "chosen", "profile", "policy"});
    const auto &row = detail::pgo::select(data.at("profile"), data.at("policy"));
    require(data.at("entry") == row.at("id") && data.at("chosen") == row.at("source") &&
                data.at("source") == data.at("profile").at("subject") &&
                data.at("entry") != data.at("source") &&
                data.at("entry") != data.at("chosen"),
            "invalid optimization bindings");
    edges = {{ref(data, "entry"), D::Implementation}, {ref(data, "source"), D::Environment}};
    if (data.at("source") != data.at("chosen"))
      edges.push_back({ref(data, "chosen"), D::Environment});
  } else if (tag == Derivative) {
    fields(data, {"format", "entry", "source", "request", "artifact"});
    Digest::parse(data.at("artifact").string());
    require(detail::differentiationRequest(data.at("request")) == data.at("request"),
            "expected canonical differentiation parameters");
    edges = {{ref(data, "entry"), D::Implementation}, {ref(data, "source"), D::Environment}};
  } else if (tag == Template) {
    validateTemplate(data);
  } else if (tag == Specialization) {
    fields(data, {"format", "template", "revision", "bindings", "callbacks", "entry"});
    Digest::parse(data.at("revision").string());
    data.at("bindings").object();
    edges = {{ref(data, "template"), D::Environment},
             {ref(data, "entry"), D::Implementation}};
    require(data.at("callbacks").object().size() <= 16, "too many function parameters");
    for (auto &[key, callback] : data.at("callbacks").object()) {
      require(data.at("bindings").at(key) == callback, "inconsistent function binding");
      edges.push_back({NodeID::parse(callback.string()), D::Interface});
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  } else if (tag == Generic) {
    fields(data, {"format", "version", "subject", "implementation", "contract", "interface",
                  "parameters", "example"});
    edges = {{ref(data, "subject"), D::Implementation},
             {ref(data, "implementation"), D::Interface},
             {ref(data, "contract"), D::Contract}};
    (void)Family(data);
  } else if (resolutionFormat(tag)) {
    if (tag == Bounded ||
        ((tag == SelectedResult || tag == CheckedFlow || tag == Hierarchy) &&
         data.find("bounds"))) {
      fields(data, {"format", "entry", "target", "request", "steps", "policy", "body",
                    "contract", "bounds"});
      auto &bounds = data.at("bounds");
      if (auto *why = bounds.find("unresolved")) {
        fields(bounds, {"model", "subject", "key", "artifact", "unresolved"});
        why->string();
      } else {
        fields(bounds, {"model", "subject", "key", "artifact"});
      }
      require(bounds.at("model") == BoundModel && bounds.at("subject") == data.at("entry"),
              "invalid invocation evidence");
      Digest::parse(bounds.at("key").string());
      Digest::parse(bounds.at("artifact").string());
    } else {
      fields(data,
             {"format", "entry", "target", "request", "steps", "policy", "body", "contract"});
    }
    edges.push_back({ref(data, "entry"), D::Implementation});
    data.at("target").object();
    auto &request = data.at("request");
    require(bool(request.find("recovery")) == (tag == CheckedFlow),
            "resolution format does not match the recovery policy");
    require(tag == CheckedFlow ||
                bool(request.find("result_step")) == (tag == SelectedResult),
            "resolution format does not match the result selection");
    require(tag == Bounded ||
                bool(request.find("steps")) == (tag == Dataflow || tag == SelectedResult ||
                                                tag == CheckedFlow || tag == Hierarchy),
            "resolution format does not match the call wiring");
    require(usesSubplans(request) == (tag == Hierarchy), "inconsistent subplan format");
    if (tag == Hierarchy)
      for (auto &step : request.at("steps").array())
        if (auto *pin = step.find("subplan")) {
          fields(*pin, {"id", "revision"});
          Digest::parse(pin->at("revision").string());
          edges.push_back({ref(*pin, "id"), D::Environment});
        }
    Digest::parse(data.at("policy").string());
    Digest::parse(data.at("body").string());
    auto evidencePin = [&](const Value &pin) {
      fields(pin, {"obligation", "revision", "key", "artifact"});
      ref(pin, "obligation");
      for (auto key : {"revision", "key", "artifact"})
        Digest::parse(pin.at(key).string());
    };
    if (const auto &claim = data.at("contract"); !claim.isNull()) {
      evidencePin(claim);
      edges.push_back({ref(claim, "obligation"), D::Contract});
    }
    const auto &steps = data.at("steps").array();
    require(!steps.empty() && steps.size() <= 8, "expected 1..8 resolution steps");
    if (tag == SelectedResult || (tag == CheckedFlow && request.find("result_step")))
      require(request.at("result_step").unsignedInteger() < steps.size() - 1,
              "selected result must precede the end of the schedule");
    if (data.at("request").find("steps"))
      require(steps.size() == data.at("request").at("steps").array().size(),
              "expected one wiring description per step");
    for (const auto &step : steps) {
      fields(step, {"subject", "implementation", "fingerprint", "evidence", "objects"});
      require(step.at("objects").array().size() <= 4096, "too many target objects");
      for (auto &object : step.at("objects").array()) {
        fields(object, {"id", "digest"});
        ref(object, "id");
        Digest::parse(object.at("digest").string());
      }
      edges.push_back({ref(step, "subject"), D::Interface});
      edges.push_back({ref(step, "implementation"), D::Environment});
      Digest::parse(step.at("fingerprint").string());
      require(step.at("evidence").array().size() <= 256, "too many evidence pins");
      for (auto &pin : step.at("evidence").array())
        evidencePin(pin);
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  }
  if (auto *version = data.find("version"))
    require(version->integer() >= 1, "expected a positive semantic version");
  return Node(id, descriptor->second, data, std::move(edges), std::move(metadata));
} catch (const Error &e) {
  throw e.atNode(id.str());
}

Node retainedChallenge(NodeID subject, const Value &law) {
  auto digest = hash("library/retained/1", encode(Array{subject.str(), law}));
  return record(NodeID::named("library/retained/" + digest.hex()),
                Object{{"format", Evidence},
                       {"subject", subject.str()},
                       {"obligations", Array{}},
                       {"challenges", Array{law}}});
}

void validate(const Snapshot &snapshot) {
  std::map<NodeID, size_t> retained;
  for (auto id : snapshot.select(
           {K::Operation, K::Interface, K::Effect, K::Environment, K::External})) {
    const auto &node = snapshot.at(id);
    if (!reserved(node.payload))
      continue;
    try {
      auto canonical = record(id, node.payload);
      require(node.kind == canonical.kind && node.dependencies == canonical.dependencies,
              "inconsistent semantic record edges");
      if (is(node, tensor::Format))
        tensor::check(snapshot, node.payload);
      else if (is(node, AsyncPlan::Format))
        (void)AsyncPlan::parse(node.payload).check(snapshot);
      else if (is(node, Implementation))
        checkImplementation(snapshot, node);
      else if (is(node, Generic)) {
        auto &impl = link(snapshot, node, "implementation", Implementation);
        auto prototype = Entry::read(snapshot, impl);
        require(prototype.subject == ref(node.payload, "subject") &&
                    prototype.contract(snapshot) == ref(node.payload, "contract") &&
                    !snapshot.at(ref(node.payload, "contract")).payload.find("instance") &&
                    prototype.sig == Family(node.payload).representative(),
                "invalid generic representative or original theorem");
      } else if (is(node, Evidence)) {
        checkEvidence(snapshot, node);
        if (!node.payload.at("obligations").array().empty())
          continue;
        auto subject = ref(node.payload, "subject");
        auto &laws = node.payload.at("challenges").array();
        require(laws.size() == 1 && node.id == retainedChallenge(subject, laws[0]).id,
                "expected one canonical local challenge");
        require(++retained[subject] <= MaxRetainedChallenges,
                "too many retained challenges for one subject");
      } else if (is(node, Specification))
        link(snapshot, node, "capability", Capability);
      else if (isResolution(node)) {
        const auto &data = node.payload;
        auto entry = ref(data, "entry");
        require(node.id == NodeID::named("library/resolution/" + entry.str()),
                "expected one canonical resolution identity per entry");
        std::vector<NodeID> subjects;
        for (const auto &step : data.at("steps").array()) {
          const auto &impl = snapshot.at(ref(step, "implementation"));
          auto subject = ref(step, "subject");
          require(is(impl, Implementation) && ref(impl.payload, "subject") == subject,
                  "resolution step does not implement its subject");
          if (is(node, Hierarchy))
            if (auto *pin = data.at("request")
                                .at("steps")
                                .array()
                                .at(subjects.size())
                                .find("subplan")) {
              const auto &child = snapshot.at(ref(*pin, "id"));
              require(isResolution(child) && child.id != node.id &&
                          child.revision.hex() == pin->at("revision") &&
                          ref(child.payload, "entry") == subject &&
                          !child.payload.at("contract").isNull() &&
                          child.payload.at("target") == data.at("target") &&
                          child.payload.at("policy") == data.at("policy"),
                      "stale or unrelated subplan");
            }
          subjects.push_back(subject);
          const auto &records =
              link(snapshot, impl, "evidence", Evidence).payload.at("obligations").array();
          for (auto &pin : step.at("evidence").array())
            require(std::ranges::find(records, pin.at("obligation")) != records.end() &&
                        snapshot.at(ref(pin, "obligation")).revision.hex() ==
                            pin.at("revision").string(),
                    "unrelated or changed resolution evidence");
        }
        auto expected = program(snapshot, entry, subjects, data.at("request"));
        require(expected.revision == snapshot.at(entry).revision &&
                    data.at("body").string() == snapshot.at(entry).revision.hex(),
                "entry does not match resolution steps");
      }
    } catch (const Error &e) {
      throw e.atNode(id.str());
    }
  }
}

std::vector<Node> bindings(NodeID subject, const Signature &sig, const Value &description,
                           std::span<const NodeID> tests, const Node *contract) {
  return makeBindings(subject, sig, description, tests, contract, nullptr);
}

std::vector<Node> makeBindings(NodeID subject, const Signature &sig, const Value &description,
                               std::span<const NodeID> tests, const Node *contract,
                               const BindingIDs *identities) {
  static const std::set<std::string_view> supported{"key",
                                                    "description",
                                                    "terms",
                                                    "variant",
                                                    "strategy",
                                                    "version",
                                                    "capability_version",
                                                    "specification_version",
                                                    "properties",
                                                    "requires",
                                                    "targets",
                                                    "features",
                                                    "constraints",
                                                    "numeric",
                                                    "estimates",
                                                    "limitations",
                                                    "external",
                                                    "challenges"};
  for (const auto &[field, value] : description.object())
    require(supported.contains(field), "unknown implementation descriptor: " + field);
  auto get = [&](std::string_view field, Value fallback) {
    auto *item = description.find(field);
    return item ? *item : std::move(fallback);
  };
  auto key = description.at("key").string();
  auto cap = NodeID::named("library/capability/" + key);
  // A concrete signature and variant identify the specialization across
  // edits. Its guarantees can evolve independently of every algorithm.
  auto variant = get("variant", "default").string();
  require(Type::validLabel(variant), "invalid variant label");
  auto spec = NodeID::named("library/specification/" + key + "/" + variant + "/" +
                            hash("specialization/1", encode(sig.description())).hex());
  auto app = NodeID::named("library/applicability/" + subject.str());
  auto evidence = NodeID::named("library/evidence/" + subject.str());
  auto impl = NodeID::named("library/implementation/" + subject.str());
  if (identities) {
    cap = identities->capability;
    spec = identities->specification;
    app = identities->applicability;
    evidence = identities->evidence;
    impl = identities->implementation;
  }
  Array claims;
  for (auto id : tests)
    claims.emplace_back(id.str());
  Value pre = get("requires", true), post;
  if (contract) {
    require(!description.find("requires"), "a proven domain comes from its contract");
    claims.emplace_back(contract->id.str());
    pre = contract->payload.at("contract").at("requires");
    post = contract->payload.at("contract").at("ensures");
  }
  std::vector<Node> nodes;
  nodes.push_back(record(cap, Object{{"format", Capability},
                                     {"key", key},
                                     {"version", get("capability_version", 1)},
                                     {"description", description.at("description")},
                                     {"terms", get("terms", Array{})}}));
  nodes.push_back(record(spec, Object{{"format", Specification},
                                      {"capability", cap.str()},
                                      {"version", get("specification_version", 1)},
                                      {"signature", sig.description()},
                                      {"requires", pre},
                                      {"ensures", post},
                                      {"properties", get("properties", Array{})}}));
  nodes.push_back(record(app, Object{{"format", Applicability},
                                     {"targets", get("targets", Array{"generic_cpu"})},
                                     {"features", get("features", Array{})},
                                     {"constraints", get("constraints", Object{})},
                                     {"numeric", get("numeric", "graphc_exact")},
                                     {"estimates", get("estimates", Object{})},
                                     {"limitations", get("limitations", Array{})},
                                     {"external", get("external", {})}}));
  nodes.push_back(record(evidence, Object{{"format", Evidence},
                                          {"subject", subject.str()},
                                          {"obligations", std::move(claims)},
                                          {"challenges", get("challenges", Array{})}}));
  nodes.push_back(record(impl, Object{{"format", Implementation},
                                      {"version", get("version", 1)},
                                      {"subject", subject.str()},
                                      {"capability", cap.str()},
                                      {"specification", spec.str()},
                                      {"applicability", app.str()},
                                      {"evidence", evidence.str()},
                                      {"strategy", get("strategy", "graph")}}));
  return nodes;
}
} // namespace graphc::library
