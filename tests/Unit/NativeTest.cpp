#include "graphc/Packages/Native.h"
#include "graphc/API/Session.h"
#include "graphc/Packages/Manifest.h"
#include "graphc/Runtime/NativeBinding.h"
#include "graphc/Runtime/Transport.h"
#include "graphc/Verification/Library.h"
#include <gtest/gtest.h>

namespace graphc::packages {
namespace {
Object operation(std::vector<Type> params, Type result, Value ownership) {
  return {{"interface", CallInterface{std::move(params), result}.value()},
          {"ownership", std::move(ownership)},
          {"effects", Array{"memory.read"}}};
}

Object resource(std::string mode, std::string kind = "file") {
  return {{"mode", mode}, {"resource", kind}};
}

Object contract(Object operations) {
  return {{"abi", NativeABI},
          {"library", "example"},
          {"version", "1.0-rc.2"},
          {"assumptions", Array{"Trust the operator's adapter."}},
          {"targets", adapterTargets()},
          {"operations", std::move(operations)}};
}

TEST(NativePackage, DiscoveryIncludesValidPortableExample) {
  Store store(":memory:");
  Session api{store, {.runner = Runner{GRAPHC_RUNNER}}};
  auto description = api.call("graph.describe", Object{{"topic", "native"}});
  const auto &links = description.at("links_template");
  EXPECT_EQ(links.at("target"), Target::native().triple);
  EXPECT_EQ(links.at("format"), NativeLinks);
  EXPECT_EQ(links.at("bindings").at("probe").at("grants").at("sensors.temperature"), 1);
  EXPECT_NO_THROW(validateNativeContract(description.at("contract_example")));
  const auto &transport = description.at("transport");
  EXPECT_NO_THROW(validateTransportContract(transport.at("contract_example")));
  const auto &stream = transport.at("links_template");
  EXPECT_EQ(stream.at("format"), ServiceLinks);
  EXPECT_EQ(stream.at("target"), Target::native().triple);
  EXPECT_TRUE(stream.at("bindings").object().empty());
  EXPECT_EQ(stream.at("transport").at("package"), "example.stream");
}

TEST(NativePackage, TransportTrustIsVersionedAndContainsNoLaunchValues) {
  EXPECT_EQ(GRAPHC_TRANSPORT_ABI, 1);
  Object boundary{{"abi", TransportABI},
                  {"library", "stream"},
                  {"version", "1.0"},
                  {"capability", "stream.accept"},
                  {"options", Array{"identity", "config"}},
                  {"effects", Array{"filesystem.read", "network.receive"}},
                  {"assumptions", Array{"Trust the stream implementation."}},
                  {"targets", adapterTargets()}};
  Object doc{{"format", Manifest::TransportFormat},
             {"module", NodeID::named("stream").str()},
             {"name", "example.stream"},
             {"version", "1.0.0"},
             {"transport", boundary},
             {"dependencies", Object{}}};
  auto manifest = Manifest::parse(doc);
  EXPECT_EQ(manifest.value(), doc);
  EXPECT_EQ(manifest.transport, boundary);
  EXPECT_TRUE(manifest.native.isNull());
  for (auto &[key, value] : Object{{"object", "/adapter.o"},
                                   {"abi", NativeABI},
                                   {"capability", "stream.\"bogus"},
                                   {"effects", Array{}},
                                   {"assumptions", Array{}},
                                   {"targets", Array{"arm64-apple-ios17.0.0-simulator"}},
                                   {"version", "bad\""}}) {
    auto invalid = boundary;
    invalid[key] = value;
    EXPECT_THROW(validateTransportContract(invalid), Error) << key;
  }
  auto native = contract({{"io.get", operation({}, Type::I64, "value")}});
  native["options"] = Array{"database"};
  EXPECT_NO_THROW(validateNativeContract(native));
  for (const auto &bad :
       Array{Array{}, Array{"file", "file"}, Array{"../path"}, Array{"name-with-dashes"},
             Array{"/path"}, true, Object{{"config", "/private"}}}) {
    auto invalid = boundary;
    invalid["options"] = bad;
    EXPECT_THROW(validateTransportContract(invalid), Error);
    native["options"] = bad;
    EXPECT_THROW(validateNativeContract(native), Error);
  }
  doc["native"] = native;
  EXPECT_THROW(Manifest::parse(doc), Error);
  doc.erase("native");
  doc["format"] = Manifest::Format;
  EXPECT_THROW(Manifest::parse(doc), Error);
  doc["format"] = Manifest::TransportFormat;
  doc.erase("module");
  EXPECT_THROW(Manifest::parse(doc), Error);
}

TEST(NativePackage, HandleAndVersionedManifest) {
  EXPECT_EQ(GRAPHC_NATIVE_ABI, 1);
  auto handle = nativeHandle();
  EXPECT_EQ(handle.flatten(Object{{"generation", 2}, {"nonce", UINT64_MAX}}),
            (std::vector<int64_t>{2, -1}));
  auto native =
      contract({{"io.open", operation({}, handle, resource("create"))},
                {"io.read", operation({handle, Type::I64}, Type::U8, resource("borrow"))},
                {"io.close", operation({handle}, Type::Bool, resource("release"))}});
  Object doc{{"format", Manifest::NativeFormat},
             {"module", NodeID::named("example").str()},
             {"dependencies", Object{}},
             {"name", "example"},
             {"version", "1.0.0"},
             {"native", native}};
  auto manifest = Manifest::parse(doc);
  EXPECT_EQ(manifest.value(), doc);
  EXPECT_EQ(manifest.native, native);
  doc["format"] = Manifest::Format;
  EXPECT_THROW(Manifest::parse(doc), Error);
  doc["format"] = Manifest::NativeFormat;
  doc.erase("module");
  EXPECT_THROW(Manifest::parse(doc), Error);
  doc.erase("native");
  EXPECT_THROW(Manifest::parse(doc), Error);
  doc["format"] = Manifest::Format;
  EXPECT_EQ(Manifest::parse(doc).value(), doc);
}

TEST(NativePackage, IndependentBindingsCanShareAResourceContract) {
  Store store(":memory:");
  Session api{store, {.runner = Runner{GRAPHC_RUNNER}}};
  auto handle = nativeHandle();
  Value token = Object{{"generation", 1}, {"nonce", 2}};
  auto boundary =
      contract({{"io.open", operation({}, handle, resource("create"))},
                {"io.close", operation({handle}, Type::Bool, resource("release"))}});
  auto define = [&](const std::string &name, Array args, Value expected, Value body) {
    auto abi = CallInterface::parse(boundary.at("operations").at(name).at("interface"));
    Signature sig{abi.parameters, abi.result, {}, {{name, abi}}};
    auto subject = NodeID::named(name), test = NodeID::named(name + ".test");
    Object row{{"case", 0}, {"name", name}, {"args", args}, {"result", expected}};
    Value replay = Object{{"format", ReplayFormat},
                          {"capabilities", capabilityTable(sig.capabilities)},
                          {"calls", Array{row}}};
    auto tx = store.begin();
    tx.put(makeFunction(subject, sig, body));
    tx.put(makeTest(test, subject, args, expected, Object{}, TestSuite::Unit, nullptr,
                    nullptr, &replay));
    // The usual semantic declaration helper gives each subject its own
    // applicability node. Ownership follows the contract, not those UUIDs.
    for (auto &node : library::bindings(subject, sig,
                                        Object{{"key", name},
                                               {"description", name},
                                               {"targets", adapterTargets()},
                                               {"external", boundary}},
                                        std::array{test}, nullptr))
      tx.put(node);
    (void)tx.commit();
  };
  define("io.open", {}, token, Array{"external", "io.open"});
  auto close = Array{"external", "io.close", Array{"arg", 0}};
  define("io.close", {token}, true, close);
  Object request{
      {"params", Array{}},
      {"output", "bool"},
      {"external", "native"},
      {"trust_external", true},
      {"evidence", Array{"unit"}},
      {"steps", Array{Object{{"args", Array{}}, {"output", handle.value()}},
                      Object{{"args", Array{Array{"step", 0}}}, {"output", "bool"}}}}};
  auto compose = [&] { return api.call("stdlib.compose", Object{{"request", request}}); };
  EXPECT_EQ(compose().at("status"), "compatible");
  boundary["version"] = "2";
  define("io.close", {token}, true, close);
  auto incompatible = compose();
  EXPECT_EQ(incompatible.at("status"), "unknown");
  ASSERT_FALSE(incompatible.at("obligations").array().empty());
  EXPECT_EQ(incompatible.at("obligations").array().front().at("detail").at("reason"),
            "different_resource_domain");
}

TEST(NativePackage, RejectAmbientAuthorityAndUnrepresentableFrames) {
  Object op = operation({Type::U8}, Type::Bool, "value");
  auto valid = contract({{"io.check", op}});
  EXPECT_NO_THROW(validateNativeContract(valid));
  for (auto &[key, value] : Object{{"command", Array{"/path"}},
                                   {"libraries", Array{"sqlite3"}},
                                   {"abi", "graphc.provider/1"},
                                   {"assumptions", Array{}},
                                   {"version", "1\""},
                                   {"targets", Array{"unknown"}},
                                   {"library", "-lsqlite3"},
                                   {"operations", Object{}},
                                   {"object", "local.o"}}) {
    auto bad = valid;
    bad[key] = value;
    EXPECT_THROW(validateNativeContract(bad), Error) << key;
  }
  for (auto &[key, value] : Object{{"effects", Array{"bad effect"}},
                                   {"ownership", "raw"},
                                   {"symbol", "entry"},
                                   {"max_calls", 10},
                                   {"interface", Type::bytes().value()}}) {
    auto bad = op;
    bad[key] = value;
    EXPECT_THROW(validateNativeContract(contract({{"io.check", bad}})), Error) << key;
  }
  auto owner = operation({Type::bytes()}, Type::Bool, "value");
  EXPECT_THROW(validateNativeContract(contract({{"io.check", owner}})), Error);
  EXPECT_THROW(validateNativeContract(contract({{"bad:name", op}})), Error);
}

TEST(NativePackage, ResourceRolesAgreeWithTheGraphTypes) {
  auto handle = nativeHandle();
  auto open = operation({}, handle, resource("create"));
  for (const auto &op : {
           operation({}, Type::U64, resource("create")),
           operation({}, Type::U64, resource("borrow")),
           operation({Type::U64}, Type::U64, resource("borrow")),
           operation({handle}, Type::I64, resource("borrow", "socket")),
           operation({handle, Type::Bool}, Type::Bool, resource("release")),
           operation({handle}, Type::I64, resource("release")),
           operation({handle}, Type::Bool, resource("transfer")),
       }) {
    EXPECT_THROW(validateNativeContract(contract({{"io.open", open}, {"io.op", op}})), Error);
  }
}
} // namespace
} // namespace graphc::packages
