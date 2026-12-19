#include "graphc/Packages/Package.h"
#include "graphc/API/Session.h"
#include "graphc/Verification/Component.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <gtest/gtest.h>

namespace graphc::packages {
namespace {
Manifest manifest(std::string name, std::string version, Object dependencies = {}) {
  return Manifest::parse(Object{{"format", Manifest::Format},
                                {"name", name},
                                {"version", version},
                                {"dependencies", std::move(dependencies)},
                                {"module", NodeID::named(name).str()}});
}
Release entry(std::string name, std::string version, Object dependencies = {}) {
  return {manifest(name, version, std::move(dependencies)), hash("test", name + version)};
}

TEST(PackageVersion, SemverOrderAndStrictSyntax) {
  Version previous = Version::parse("0.99.99");
  for (auto *text :
       {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.2", "1.0.0-alpha.10",
        "1.0.0-alpha.1234567890123456789012", "1.0.0-alpha.beta", "1.0.0-beta",
        "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.1.0+build.002"}) {
    auto version = Version::parse(text);
    EXPECT_EQ(version.str(), text);
    EXPECT_TRUE(version.precedence(previous) > 0) << text;
    EXPECT_TRUE(previous.precedence(version) < 0);
    previous = version;
  }
  EXPECT_TRUE(previous.precedence(Version::parse("1.1.0")) == 0);
  EXPECT_NE(previous, Version::parse("1.1.0"));
  for (auto bad : {"1", "1.0", "1.0.", ".0.0", "1.2.3.", "v1.0.0", "1.02.0", "-1.0.0",
                   "4294967296.0.0", "1.0.0-x..1", "1.0.0-01", "1.0.0+a+b", "1.0.0-",
                   "1.0.0+", "1.0.0-x.", "1.0.0+a_", "1.0.0-ä", "1.0.0 "})
    EXPECT_THROW(Version::parse(bad), Error) << bad;
}

TEST(PackageVersion, RangesAreExplicitAboutPrereleasesAndZeroMajor) {
  auto accepts = [](auto range, auto version) {
    return Range::parse(range).matches(Version::parse(version));
  };
  EXPECT_TRUE(accepts("^1.0.0", "1.99.1"));
  EXPECT_FALSE(accepts("^1.0.0", "2.0.0"));
  EXPECT_TRUE(accepts("^0.1.0", "0.1.2"));
  EXPECT_FALSE(accepts("^0.1.0", "0.2.0"));
  EXPECT_FALSE(accepts("^0.0.1", "0.0.2"));
  EXPECT_TRUE(accepts("~1.2.3", "1.2.5"));
  EXPECT_FALSE(accepts("~1.2.3", "1.3.0"));
  EXPECT_TRUE(accepts(">=1.2.0 <2.0.0 || =3.0.0", "3.0.0"));
  EXPECT_FALSE(accepts(">=1.2.0 <2.0.0 || =3.0.0", "2.0.0"));
  EXPECT_FALSE(accepts("*", "1.2.0-alpha.1"));
  EXPECT_TRUE(accepts(">=1.2.0-alpha.1 <2.0.0", "1.2.0-beta.1"));
  EXPECT_FALSE(accepts(">=1.2.0-alpha.1 <2.0.0", "1.3.0-beta.1"));
  EXPECT_TRUE(accepts("1.0.0", "1.0.0+data"));
  EXPECT_FALSE(accepts("1.0.0+other", "1.0.0+data"));
  for (auto bad : {"", " 1.0.0", "1.0.0 ", ">= 1.0.0", "1.0.0 ||", "<*", "1.2.x",
                   "1.2.3  2.0.0", "|| *", "!=2.0.0"})
    EXPECT_THROW(Range::parse(bad), Error) << bad;
}

TEST(PackageManifest, StrictNamesAndFields) {
  auto value = manifest("app.name-1", "1.0.0").value().object();
  value.erase("module");
  EXPECT_FALSE(Manifest::parse(value).module);
  for (auto bad : {"../io", "app/dir", "a..b", "Upper", "a.2", ".a", "a.", "", "file:xxx"}) {
    auto copy = value;
    copy["name"] = bad;
    EXPECT_THROW(Manifest::parse(copy), Error);
  }
  value["source"] = "file:///tmp";
  EXPECT_THROW(Manifest::parse(value), Error);
  EXPECT_THROW(manifest("a", "1.0.0", {{"a", "*"}}), Error);
}

TEST(PackageResolution, BacktracksAcrossDiamondsAndKeepsCompleteLocks) {
  auto root = manifest("root", "1.0.0", {{"a", "*"}, {"b", "*"}});
  std::vector<Release> choices{entry("a", "1.0.0", {{"common", "^1.0.0"}}),
                               entry("a", "2.0.0", {{"common", "^2.0.0"}, {"unused", "*"}}),
                               entry("b", "1.0.0", {{"common", "<2.0.0"}}),
                               entry("common", "1.2.0"),
                               entry("common", "2.0.0"),
                               entry("unused", "1.0.0")};
  auto lock = resolve(root, choices);
  EXPECT_EQ(lock.packages.size(), 3u);
  EXPECT_EQ(lock.packages.at("a").manifest.version.str(), "1.0.0");
  EXPECT_EQ(lock.packages.at("common").manifest.version.str(), "1.2.0");
  EXPECT_EQ(Lockfile::parse(lock.value()).digest(), lock.digest());
  std::reverse(choices.begin(), choices.end());
  EXPECT_EQ(resolve(root, choices).digest(), lock.digest());
  choices.push_back(entry("common", "1.3.0"));
  EXPECT_NE(resolve(root, choices).digest(), lock.digest());
  EXPECT_EQ(resolve(root, choices, &lock).digest(), lock.digest());
  auto extra = lock;
  extra.packages.emplace("unused", choices.front());
  EXPECT_THROW(Lockfile::parse(extra.value()), Error);
  auto missing = lock;
  missing.packages.erase("common");
  EXPECT_THROW(missing.validate(), Error);
  auto modified = lock;
  modified.packages.at("common").digest = hash("test", "changed");
  EXPECT_THROW(resolve(root, choices, &modified), Error);
  root.version = Version::parse("2.0.0");
  EXPECT_THROW(resolve(root, choices, &lock), Error);
}

TEST(PackageResolution, SizeLimitAllowsBacktrackingAndDoesNotProveUnsatisfiability) {
  auto root = manifest("app", "1.0.0", {{"p0", "*"}});
  std::vector<Release> choices;
  for (size_t i = 0; i < 256; ++i)
    choices.push_back(
        entry("p" + std::to_string(i), "2.0.0", {{"p" + std::to_string(i + 1), "*"}}));
  choices.push_back(entry("p256", "2.0.0"));
  try {
    (void)resolve(root, choices);
    FAIL() << "expected an oversized closure to be rejected";
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "limit");
  }
  choices.push_back(entry("p255", "1.0.0"));
  auto lock = resolve(root, choices);
  EXPECT_EQ(lock.packages.size(), 256u);
  EXPECT_EQ(lock.packages.at("p255").manifest.version.str(), "1.0.0");
}

TEST(PackageResolution, RejectsCyclesConflictingReleasesAndUnsatisfiableConstraints) {
  auto root = manifest("app", "1.0.0", {{"a", "^1.0.0"}});
  std::vector<Release> choices{entry("a", "1.0.0", {{"b", "*"}}),
                               entry("b", "1.0.0", {{"a", "*"}})};
  EXPECT_THROW(resolve(root, choices), Error);
  choices.back() = entry("b", "1.0.0", {{"app", "*"}});
  EXPECT_THROW(resolve(root, choices), Error);
  choices.push_back(entry("b", "0.9.9"));
  EXPECT_EQ(resolve(root, choices).packages.at("b").manifest.version.str(), "0.9.9");
  choices.push_back(choices.front());
  EXPECT_NO_THROW(resolve(root, choices));
  choices.back().digest = hash("test", "another");
  EXPECT_THROW(resolve(root, choices), Error);
  choices.back() = entry("a", "1.0.0+build");
  EXPECT_THROW(resolve(root, choices), Error);
  choices.clear();
  EXPECT_THROW(resolve(root, choices), Error);
}

const auto fn = NodeID::named("package.entry"), helper = NodeID::named("package.helper"),
           higher = NodeID::named("package.wrap"), caller = NodeID::named("local.entry");
const Value x = Array{"arg", 0};
const Signature unary{{Type::I64}, Type::I64};
const Manifest app = manifest("app", "1.0.0", {{"math", "^1.0.0"}});

Artifact math(std::string version, Value body, std::string label = "increment",
              std::optional<int> expected = std::nullopt) {
  Store source(":memory:");
  auto tx = source.begin();
  auto library = manifest("math", version);
  tx.put(makeFunction(helper, unary, body, Object{{"name", "private"}}));
  tx.put(makeFunction(fn, unary, Array{"call", helper.str(), x}));
  tx.put(Module{{{label, Export{fn, unary}}}, label}.node(*library.module));
  if (expected)
    tx.put(makeTest(NodeID::named("package.test"), fn, {4}, *expected));
  return pack(tx.preview(), library);
}

Plan propose(Store &store, const Transaction &tx, const Manifest &root,
             std::initializer_list<Artifact> artifacts,
             CacheMode cache = CacheMode::Persistent, Access access = Access::Specification) {
  std::vector<Release> choices;
  for (const auto &artifact : artifacts)
    choices.push_back(artifact.release);
  auto lock = resolve(root, choices);
  auto read = [&](Digest digest) {
    for (const auto &artifact : artifacts)
      if (artifact.release.digest == digest)
        return artifact.bytes;
    throw Error("missing", "no such artifact");
  };
  return plan(store, tx, lock, read,
              {.runner = Runner{GRAPHC_RUNNER}, .cache = cache, .access = access});
}

TEST(Packages, ExportRefinementPreservesPinsAndNeedsTheNewProof) {
  auto bundle = [](std::string version, std::optional<Value> formula) {
    auto library = manifest("math", version);
    Store source(":memory:");
    auto tx = source.begin();
    tx.put(makeFunction(fn, unary, x));
    Export item{fn, unary};
    if (formula) {
      auto law = makeContract(NodeID::named("published"), fn, true, *formula);
      tx.put(law);
      item.contracts[law.id] = law.revision;
    }
    tx.put(Module{{{"identity", item}}}.node(*library.module));
    return pack(tx.preview(), library);
  };
  Store store(":memory:");
  auto install = propose(store, store.begin(), app, {bundle("1.0.0", {})});
  ASSERT_TRUE(install.transaction);
  auto source = install.transaction->commit();
  auto rejected = propose(store, store.begin(), app, {bundle("1.1.0", false)});
  EXPECT_FALSE(rejected.transaction);
  EXPECT_EQ(store.head().digest(), source.digest());

  auto stronger = bundle("1.1.0", Array{"eq", x, Array{"result"}});
  auto cold = propose(store, store.begin(), app, {stronger});
  ASSERT_TRUE(cold.transaction);
  auto warm = propose(store, store.begin(), app, {stronger});
  auto fresh = propose(store, store.begin(), app, {stronger}, CacheMode::Disabled);
  auto &additions = cold.result.at("compatibility").at("added_guarantees");
  ASSERT_EQ(additions.array().size(), 1u);
  EXPECT_EQ(additions, warm.result.at("compatibility").at("added_guarantees"));
  EXPECT_EQ(additions, fresh.result.at("compatibility").at("added_guarantees"));
  EXPECT_EQ(additions.array()[0].at("export"), Value("math.identity"));
  EXPECT_EQ(cold.result.at("compatibility").at("affected"), Value(0));
  warm.transaction->commit();
  EXPECT_THROW(propose(store, store.begin(), app, {bundle("1.2.0", {})}), Error);
  EXPECT_THROW(propose(store, store.begin(), app, {bundle("1.2.0", true)}), Error);
}

TEST(Packages, ArtifactRoundTripAndUntrustedFields) {
  auto original = math("1.0.0", x);
  EXPECT_EQ(Artifact::inspect(original.bytes).value(), original.release.value());
  EXPECT_EQ(original.bytes, math("1.0.0", x).bytes);
  auto fields = decode(original.bytes).object();
  EXPECT_EQ(fields.at("semantics"), 14);
  for (int version : {13, 15, 16}) {
    fields["semantics"] = version;
    EXPECT_THROW(Artifact::inspect(encode(fields)), Error);
  }
  fields["semantics"] = 14;
  fields["paths"] = Array{"/tmp/io"};
  EXPECT_THROW(Artifact::inspect(encode(fields)), Error);
  EXPECT_THROW(Artifact::inspect(original.bytes.substr(1)), Error);
  EXPECT_THROW(Artifact::inspect(original.bytes + "extra"), Error);
  original.bytes.back() ^= 1;
  Store store(":memory:");
  EXPECT_THROW(propose(store, store.begin(), app, {original}), Error);
  EXPECT_EQ(store.head().size(), 0u);
}

TEST(Packages, VariantSemanticsOnlyApplyToTypedPositions) {
  auto library = manifest("math", "1.0.0");
  auto checkVersion = [&](const Type &type, int expected) {
    Store source(":memory:");
    auto tx = source.begin();
    Signature sig{{type}, type};
    tx.put(makeFunction(fn, sig, x));
    tx.put(Module{{{"identity", Export{fn, sig}}}, "identity"}.node(*library.module));
    auto original = pack(tx.preview(), library);
    EXPECT_EQ(Artifact::inspect(original.bytes).value(), original.release.value());
    auto fields = decode(original.bytes).object();
    EXPECT_EQ(fields.at("semantics"), expected);
    fields["semantics"] = expected == 18 ? 14 : 18;
    EXPECT_THROW(Artifact::inspect(encode(fields)), Error);
  };
  checkVersion(Type::record({{"variant", Type::enumeration({"variant", "is_case"})}}), 14);
  checkVersion(Type::variant({{"empty", {}}, {"some", {{"n", Type(Type::I64)}}}}, 0), 18);
}

TEST(Packages, NodeCountNestedInsideVariantRequiresNineteen) {
  Store source(":memory:");
  auto tx = source.begin();
  auto library = manifest("tree", "1.0.0");
  Value tree = Object{{"variant", Object{{"leaf", Object{{"n", "i64"}}},
                                         {"next", Object{{"child", "self"}}}}},
                      {"capacity", 3}};
  auto type = Type::parse(tree);
  Signature sig{{type}, type};
  tx.put(makeFunction(fn, sig,
                      Array{"variant", tree, "leaf", Object{{"n", Array{"node_count", x}}}}));
  tx.put(Module{{{"measure", Export{fn, sig}}}, "measure"}.node(*library.module));
  auto bundle = pack(tx.preview(), library);
  auto fields = decode(bundle.bytes).object();
  EXPECT_EQ(fields.at("semantics"), 19);
  EXPECT_EQ(Artifact::inspect(bundle.bytes).value(), bundle.release.value());
  fields["semantics"] = 18;
  EXPECT_THROW(Artifact::inspect(encode(fields)), Error);
}

TEST(Packages, StaticWritersRetainVersionFifteen) {
  Store source(":memory:");
  auto tx = source.begin();
  auto library = manifest("math", "1.0.0");
  Signature writer{{Type::I64}, Type::I64, {.output = true}};
  tx.put(makeFunction(helper, writer,
                      Array{"if", Array{"lt", x, 0}, Array{"emit_text", "<p>🌍</p>"}, 0}));
  tx.put(makeFunction(fn, writer, Array{"call", helper.str(), x}));
  tx.put(Module{{{"write", Export{fn, writer}}}, "write"}.node(*library.module));
  auto original = pack(tx.preview(), library);
  EXPECT_EQ(Artifact::inspect(original.bytes).value(), original.release.value());
  auto fields = decode(original.bytes).object();
  EXPECT_EQ(fields.at("semantics"), 15);
  fields["semantics"] = 14;
  EXPECT_THROW(Artifact::inspect(encode(fields)), Error);
  Store store(":memory:");
  auto install = propose(store, store.begin(), app, {original});
  ASSERT_TRUE(install.transaction);
  auto snapshot = install.transaction->commit();
  EXPECT_EQ(snapshot.at(lockID()).payload.at("semantics"), 15);
  EXPECT_TRUE(installed(snapshot));
  auto edit = store.begin();
  auto &receipt = snapshot.at(lockID());
  auto payload = receipt.payload.object();
  payload["semantics"] = 14;
  edit.put(Node(lockID(), receipt.kind, payload, receipt.dependencies));
  EXPECT_THROW(installed(edit.preview()), Error);
}

TEST(Packages, OwnedLiteralsAndBufferedCallsRequireVersionSixteen) {
  Store source(":memory:");
  auto library = manifest("math", "1.0.0");
  auto checkVersion = [&](const Signature &signature, Value body) {
    auto tx = source.begin();
    tx.put(makeFunction(fn, signature, body));
    tx.put(Module{{{"get", Export{fn, signature}}}, "get"}.node(*library.module));
    auto original = pack(tx.preview(), library);
    auto fields = decode(original.bytes).object();
    EXPECT_EQ(fields.at("semantics"), 16);
    EXPECT_EQ(Artifact::inspect(original.bytes).value(), original.release.value());
    fields["semantics"] = 15;
    EXPECT_THROW(Artifact::inspect(encode(fields)), Error);
  };
  Signature get{{}, Type::string(), {.memory = true}};
  checkVersion(get, Array{"text_literal", "π"});
  get.capabilities.emplace(
      "device.read", CallInterface{{}, Type::string(), CallInterface::Buffers{{}, 128}});
  checkVersion(get, Array{"external", "device.read"});
}

TEST(Packages, SemanticContractsCanOnlyImportPublicDirectGuarantees) {
  auto dependency = manifest("math", "1.0.0");
  auto consumer = manifest("composed", "1.0.0", {{"math", "^1.0.0"}});
  auto root = manifest("demo", "1.0.0", {{"composed", "^1.0.0"}});
  Value identity = Array{"eq", Array{"result"}, x};
  auto claim = makeContract(NodeID::named("dependency.published"), fn, true, identity);
  auto hidden = makeContract(NodeID::named("dependency.private"), fn, true, identity);
  Store source(":memory:");
  auto tx = source.begin();
  tx.put(makeFunction(fn, unary, x));
  tx.put(claim);
  tx.put(hidden);
  Export exported{fn, unary, {{claim.id, claim.revision}}};
  tx.put(Module{{{"identity", exported}}}.node(*dependency.module));
  auto original = pack(tx.preview(), dependency);

  Store builder(":memory:");
  auto installation = propose(builder, builder.begin(), consumer, {original});
  ASSERT_TRUE(installation.transaction);
  auto &work = *installation.transaction;
  work.put(makeFunction(higher, unary, Array{"call", fn.str(), x}));
  auto subjectLaw = NodeID::named("higher.contract");
  auto theorem = makeContract(subjectLaw, higher, true, identity, {claim.id});
  work.put(theorem);
  auto example = makeTest(NodeID::named("higher.test"), higher, {12}, 12);
  work.put(example);
  work.put(Module{{{"wrap", Export{higher, unary}}}}.node(*consumer.module));
  // The legacy bundle format accepts calls only.
  EXPECT_THROW(pack(work.preview(), consumer), Error);
  auto records = library::bindings(
      higher, unary, Object{{"key", "example.wrap"}, {"description", "Keep the value."}},
      std::array{example.id}, &theorem);
  for (auto &record : records)
    work.put(record);
  auto second = pack(work.preview(), consumer);
  EXPECT_EQ(decode(second.bytes).at("format"), Value("graphc.bundle/2"));
  auto altered = decode(second.bytes).object();
  altered["format"] = "graphc.bundle/1";
  EXPECT_THROW(Artifact::inspect(encode(altered)), Error);
  altered["format"] = "graphc.bundle/2";
  auto entries = altered.at("members").object();
  // A reserved payload cannot masquerade as an ordinary nonsemantic node.
  auto &cap = records.front();
  Node disguise(cap.id, NodeKind::Constant, cap.payload, cap.dependencies);
  entries[cap.id.str()] = Array{decode(disguise.canonical()), disguise.bindingData()};
  altered["members"] = std::move(entries);
  EXPECT_THROW(Artifact::inspect(encode(altered)), Error);
  auto header = decode(second.bytes).at("header");
  EXPECT_EQ(header.at("imports").at(claim.id.str()), header.at("imports").at(fn.str()));
  work.put(makeContract(subjectLaw, higher, true, identity, {hidden.id}));
  EXPECT_THROW(pack(work.preview(), consumer), Error);

  Store destination(":memory:");
  for (auto mode : {CacheMode::Persistent, CacheMode::Persistent, CacheMode::Disabled}) {
    auto plan = propose(destination, destination.begin(), root, {original, second}, mode);
    ASSERT_TRUE(plan.transaction);
    auto &stats = plan.result.at("verification").at("stats");
    if (mode == CacheMode::Disabled) {
      EXPECT_EQ(stats.at("query_reused").integer(), 0);
      EXPECT_GT(stats.at("solver_checks").integer(), 0);
    }
    // The exported theorem of a transitive package is still invisible.
    plan.transaction->put(makeFunction(caller, unary, Array{"call", higher.str(), x}));
    plan.transaction->put(
        makeContract(NodeID::named("local.law"), caller, true, identity, {claim.id}));
    EXPECT_THROW(installed(plan.transaction->preview()), Error);
  }
}

TEST(Packages, InstallationProtectsPrivateBindingsAndCommitsOnlyOnSuccess) {
  Store store(":memory:");
  auto current = store.begin();
  auto initial = math("1.0.0", x);
  EXPECT_THROW(
      propose(store, current, app, {initial}, CacheMode::Persistent, Access::Implementation),
      Error);
  auto install = propose(store, current, app, {initial});
  ASSERT_TRUE(install.transaction);
  EXPECT_EQ(current.preview().size(), 0u);
  auto snapshot = install.transaction->commit();
  EXPECT_THROW(authorize(current.base(), snapshot, Access::Implementation), Error);
  auto state = installed(snapshot);
  ASSERT_TRUE(state);
  EXPECT_EQ(snapshot.at(lockID()).payload.at("semantics"), 14);
  EXPECT_EQ(state->owners.size(), 2u);
  EXPECT_TRUE(publicExports(snapshot).names.empty());
  EXPECT_EQ(state->libraries.at("math").api.entry, "increment");
  auto edit = store.begin();
  edit.put(makeFunction(caller, unary, Array{"call", helper.str(), x}));
  EXPECT_THROW(installed(edit.preview()), Error);
  edit.put(makeFunction(caller, unary, Array{"call", fn.str(), x}));
  EXPECT_NO_THROW(installed(edit.preview()));
  edit.put(makeFunction(helper, unary, x, Object{{"name", "tampered"}}));
  EXPECT_THROW(installed(edit.preview()), Error);
  Engine engine(store, edit.preview());
  registerVerification(engine, Target::native(), Runner{GRAPHC_RUNNER});
  auto report = verify(engine);
  EXPECT_FALSE(report.ok());
  ASSERT_FALSE(report.diagnostics.empty());
  EXPECT_EQ(report.diagnostics.front().at("error"), Value("package_digest"));
  EXPECT_EQ(store.head().id(), snapshot.id());
}

TEST(Packages, RemovingALibraryRequiresRemovingItsConsumersInTheSameTransaction) {
  Store store(":memory:");
  auto installation = propose(store, store.begin(), app, {math("1.0.0", x)});
  ASSERT_TRUE(installation.transaction);
  installation.transaction->put(makeFunction(caller, unary, Array{"call", fn.str(), x}));
  auto original = installation.transaction->commit();
  auto root = manifest("app", "1.1.0");
  auto tx = store.begin();
  EXPECT_THROW(propose(store, tx, root, {}), Error);
  EXPECT_EQ(tx.preview().digest(), original.digest());
  tx.erase(caller);
  auto change = propose(store, tx, root, {});
  auto warm = propose(store, tx, root, {});
  auto fresh = propose(store, tx, root, {}, CacheMode::Disabled);
  ASSERT_TRUE(change.transaction);
  ASSERT_TRUE(warm.transaction);
  ASSERT_TRUE(fresh.transaction);
  EXPECT_EQ(change.review, warm.review);
  EXPECT_EQ(warm.review, fresh.review);
  auto removed = warm.transaction->commit();
  EXPECT_TRUE(installed(removed)->owners.empty());
  EXPECT_FALSE(removed.find(caller));
  EXPECT_FALSE(removed.find(fn));
  EXPECT_FALSE(removed.find(helper));
  EXPECT_EQ(installed(original)->owners.size(), 2u);
}

TEST(Packages, CachedObjectsCannotBypassOfflineInstallationChecks) {
  Store store(":memory:");
  auto installation = propose(store, store.begin(), app, {math("1.0.0", x)});
  ASSERT_TRUE(installation.transaction);
  auto &tx = *installation.transaction;
  tx.put(makeFunction(caller, unary, Array{"call", fn.str(), x}));
  tx.put(Module{{{"entry", Export{caller, unary}}}}.node(*app.module));
  auto claim = NodeID::named("local.claim");
  tx.put(makeFunction(higher, unary, x));
  tx.put(makeContract(claim, higher, true, Array{"eq", x, Array{"result"}}));
  auto original = tx.commit();
  auto run = Object{{"id", caller.str()}, {"args", Array{42}}};
  auto compile = Object{{"id", caller.str()}};
  auto compare = Object{{"id", caller.str()}, {"target", higher.str()}};
  auto render = Object{{"id", claim.str()}};
  Session session(store, {.runner = Runner{GRAPHC_RUNNER}});
  EXPECT_EQ(session.call("graph.execute", run).at("result"), 42);
  EXPECT_EQ(session.call("graph.equivalence", compare).at("status"), "proven");
  EXPECT_NO_THROW(session.call("graph.smt", render));
  EXPECT_EQ(session.call("graph.compile", compile).at("stats").at("compilation_executions"),
            0);
  EXPECT_NO_THROW(moduleSnapshot(original, *app.module));

  // Simulate a low-level writer changing only nonsemantic binding data.
  // Neither the function revisions nor compiled object identities change.
  auto edit = store.begin();
  edit.put(makeFunction(helper, unary, x, Object{{"name", "tampered"}}));
  auto invalid = edit.commit();
  EXPECT_EQ(invalid.digest(), original.digest());
  EXPECT_THROW(moduleSnapshot(invalid, *app.module), Error);
  for (auto cache : {CacheMode::Persistent, CacheMode::Disabled}) {
    Session reader(store, {.runner = Runner{GRAPHC_RUNNER}, .cache = cache});
    EXPECT_THROW(reader.call("graph.execute", run), Error);
    EXPECT_THROW(reader.call("graph.compile", compile), Error);
    EXPECT_THROW(reader.call("graph.equivalence", compare), Error);
    EXPECT_THROW(reader.call("graph.smt", render), Error);
    auto other = compare;
    other["snapshot"] = original.id();
    EXPECT_EQ(reader.call("graph.equivalence", other).at("status"), "proven");
    other["from"] = invalid.id();
    EXPECT_THROW(reader.call("graph.equivalence", other), Error);
    auto old = run;
    old["snapshot"] = original.id();
    EXPECT_EQ(reader.call("graph.execute", old).at("result"), 42);
  }
}

TEST(Packages, ComparesPrivateChangesAndRejectsFailedOrIncompatibleUpgrades) {
  Store store(":memory:");
  auto first = math("1.0.0", Array{"add", x, 1});
  auto install = propose(store, store.begin(), app, {first});
  ASSERT_TRUE(install.transaction);
  auto original = install.transaction->commit();
  auto tx = store.begin();
  tx.put(makeFunction(caller, unary, Array{"call", fn.str(), x}));
  auto before = tx.preview();
  EXPECT_THROW(propose(store, tx, app, {math("1.0.1", x, "renamed")}), Error);
  EXPECT_THROW(propose(store, tx, app, {math("1.0.0", x)}), Error);
  auto changed = math("1.0.1", Array{"add", x, 2});
  auto failed = propose(store, tx, app, {changed});
  EXPECT_FALSE(failed.transaction);
  auto &comparison = failed.result.at("compatibility").at("comparisons").array().front();
  EXPECT_EQ(comparison.at("status"), Value("disproven"));
  EXPECT_FALSE(propose(store, tx, app, {math("1.0.2", x, "increment", 10)}).transaction);
  EXPECT_EQ(tx.preview().digest(), before.digest());
  EXPECT_EQ(store.head().id(), original.id());
  auto better = math("1.1.0", Array{"sub", x, -1}, "increment", 5);
  auto proposed = propose(store, tx, app, {better});
  auto warm = propose(store, tx, app, {better});
  auto fresh = propose(store, tx, app, {better}, CacheMode::Disabled);
  ASSERT_TRUE(proposed.transaction);
  ASSERT_TRUE(warm.transaction);
  ASSERT_TRUE(fresh.transaction);
  EXPECT_EQ(proposed.review, warm.review);
  EXPECT_EQ(warm.review, fresh.review);
  auto &checked = warm.result.at("compatibility");
  EXPECT_EQ(checked.at("checked"), Value(1));
  EXPECT_EQ(checked.at("stats").at("solver_checks"), Value(0));
  EXPECT_EQ(warm.result.at("verification").at("stats").at("test_executions"), Value(0));
  EXPECT_EQ(fresh.result.at("verification").at("stats").at("test_executions"), Value(1));
  EXPECT_GT(fresh.result.at("compatibility").at("stats").at("solver_checks").integer(), 0);
  EXPECT_EQ(checked.at("comparisons").array().front().at("status"), Value("proven"));
  auto committed = warm.transaction->commit();
  EXPECT_THROW(proposed.transaction->commit(), Error);
  EXPECT_THROW(propose(store, store.begin(), app, {first}), Error);
  EXPECT_EQ(installed(committed)->lock.packages.at("math").digest, better.release.digest);
  EXPECT_EQ(installed(original)->lock.packages.at("math").digest, first.release.digest);
  Engine execution(store, committed);
  registerVerification(execution, Target::native(), Runner{GRAPHC_RUNNER});
  EXPECT_EQ(Runner{GRAPHC_RUNNER}.execute(execution, caller, {41}), Value(42));
}

TEST(Packages, PrivateLayoutChangeRechecksAnUneditedExportAgainstItsOldBehavior) {
  auto make = [](const char *version, Type type) {
    Store builder(":memory:");
    auto build = builder.begin();
    auto layout = NodeID::named("package.word");
    auto library = manifest("math", version);
    build.put(makeType(layout, type));
    Value offset = Array{"cast", "i64", Array{"cast", typeRef(layout), 255}};
    build.put(makeFunction(fn, unary, Array{"add", x, offset}));
    build.put(Module{{{"offset", Export{fn, unary}}}}.node(*library.module));
    return pack(build.preview(), library);
  };
  Store store(":memory:");
  auto install = propose(store, store.begin(), app, {make("1.0.0", Type::I16)});
  ASSERT_TRUE(install.transaction);
  auto original = install.transaction->commit();
  auto tx = store.begin();
  auto equivalent = make("1.0.1", Type::U16);
  auto different = make("1.0.2", Type::I8);
  for (auto mode : {CacheMode::Persistent, CacheMode::Persistent, CacheMode::Disabled}) {
    auto ok = propose(store, tx, app, {equivalent}, mode);
    ASSERT_TRUE(ok.transaction);
    EXPECT_EQ(ok.transaction->preview().at(fn).revision, original.at(fn).revision);
    EXPECT_EQ(ok.result.at("compatibility").at("checked"), 1);
    auto rejected = propose(store, tx, app, {different}, mode);
    ASSERT_FALSE(rejected.transaction);
    const auto &comparisons = rejected.result.at("compatibility").at("comparisons").array();
    ASSERT_EQ(comparisons.size(), 1u);
    EXPECT_EQ(comparisons.front().at("status"), "disproven");
    EXPECT_EQ(store.head().id(), original.id());
    EXPECT_EQ(tx.preview().digest(), original.digest());
  }
}

TEST(Packages, DependencyArtifactsPinTheirImportsAndUpgradesCheckTransitiveCallers) {
  auto dependency = math("1.0.0", Array{"add", x, 1});
  auto library = manifest("wrapper", "1.0.0", {{"math", "^1.0.0"}});
  Store builder(":memory:");
  auto setup = propose(builder, builder.begin(), library, {dependency});
  ASSERT_TRUE(setup.transaction);
  auto &build = *setup.transaction;
  build.put(makeFunction(higher, unary, Array{"call", fn.str(), x}));
  build.put(Module{{{"increment", Export{higher, unary}}}}.node(*library.module));
  auto wrapper = pack(build.preview(), library);
  EXPECT_EQ(decode(wrapper.bytes).at("members").object().size(), 1u);
  EXPECT_EQ(decode(wrapper.bytes).at("header").at("imports").at(fn.str()).at("package"),
            Value("math"));
  Store consumer(":memory:");
  auto root = manifest("consumer", "1.0.0", {{"wrapper", "*"}});
  auto start = propose(consumer, consumer.begin(), root, {wrapper, dependency});
  ASSERT_TRUE(start.transaction);
  auto committed = start.transaction->commit();
  auto tx = consumer.begin();
  tx.put(makeFunction(caller, unary, Array{"call", fn.str(), x}));
  EXPECT_THROW(installed(tx.preview()), Error);
  tx.put(makeFunction(caller, unary, Array{"call", higher.str(), x}));
  auto better = math("1.0.1", Array{"sub", x, -1});
  auto change = propose(consumer, tx, root, {wrapper, better});
  ASSERT_TRUE(change.transaction);
  EXPECT_EQ(change.result.at("compatibility").at("checked"), Value(2));
  auto bad = propose(consumer, tx, root, {wrapper, math("1.0.1", x)});
  EXPECT_FALSE(bad.transaction);
  EXPECT_EQ(consumer.head().digest(), committed.digest());
  Store separate(":memory:");
  auto other =
      propose(separate, separate.begin(), root, {wrapper, math("1.0.1", x, "changed")});
  EXPECT_FALSE(other.transaction);
  auto collision = separate.begin();
  collision.put(makeFunction(fn, unary, x));
  EXPECT_THROW(propose(separate, collision, root, {wrapper, dependency}), Error);
}

} // namespace
} // namespace graphc::packages
