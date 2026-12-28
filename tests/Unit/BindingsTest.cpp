#include "graphc/Bindings/Bindings.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
// Written by hand to show that a generator needs only the documented records.
Array manifest(std::string_view triple) {
  const Object interface{{"params", Array{"i64"}}, {"result", "i64"}};
  return {Object{{"format", 4},
                 {"public_interface", "ab"},
                 {"target", Object{{"triple", triple}}},
                 {"binding", Object{{"format", bindings::Format},
                                    {"pin", "graphc_interface_11_ab"},
                                    {"targets", Array{"aarch64-unknown-linux-gnu",
                                                      "arm64-apple-ios17.0.0",
                                                      "arm64-apple-ios17.0.0-simulator",
                                                      "arm64-apple-macosx14.0.0"}},
                                    {"types", Object{}}}}},
          Object{{"id", "20000000-0000-4000-8000-000000000001"},
                 {"interface", interface},
                 {"effects", Array{}},
                 {"c_function", "call_graphc_fn_1"},
                 {"exports", Array{Object{{"name", "inc"}}}}}};
}
const bindings::Files Package{
    {"graphc.h", "h"}, {"graphc_guards.c", "c"}, {"libgraphc.a", "a"}};

TEST(Bindings, SelectsLanguagesByName) {
  EXPECT_EQ(bindings::languages("swift"), std::vector<std::string>{"swift"});
  for (auto list : {"", ",", "swift,", "Swift", "swift,swift", "rust"})
    EXPECT_THROW(bindings::languages(list), Error) << list;
}

TEST(Bindings, PlacesEachAppleTargetInItsSlice) {
  struct Slice {
    const char *triple, *identifier, *platform;
  };
  for (auto &slice :
       {Slice{"arm64-apple-macosx14.0.0", "macos-arm64", "macos"},
        Slice{"arm64-apple-ios17.0.0", "ios-arm64", "ios"},
        Slice{"arm64-apple-ios17.0.0-simulator", "ios-arm64-simulator", "ios"}}) {
    SCOPED_TRACE(slice.triple);
    auto files = bindings::generate("swift", manifest(slice.triple), Package);
    const std::string root = "GraphCProgram/GraphCArchive.xcframework/";
    EXPECT_EQ(files.at(root + slice.identifier + "/libgraphc.a"), "a");
    const auto &plist = files.at(root + "Info.plist");
    EXPECT_NE(plist.find("<string>" + std::string(slice.platform) + "</string>"), plist.npos);
    EXPECT_EQ(plist.find("SupportedPlatformVariant") != plist.npos,
              std::string_view(slice.triple).ends_with("-simulator"));
    EXPECT_NE(files.at("GraphCProgram/Package.swift")
                  .find("platforms: [.iOS(\"17.0.0\"), .macOS(\"14.0.0\")]"),
              std::string::npos);
  }
}

TEST(Bindings, RejectsUnsupportedTargetsAndManifests) {
  for (auto triple : {"aarch64-unknown-linux-gnu", "arm64-apple-tvos17.0.0", "wasm32"})
    EXPECT_THROW(bindings::generate("swift", manifest(triple), Package), Error) << triple;
  auto records = manifest("arm64-apple-macosx14.0.0");
  std::get<Object>(records[1].data).erase("exports");
  EXPECT_THROW(bindings::generate("swift", records, Package), Error);
  std::get<Object>(records[0].data).erase("binding");
  EXPECT_THROW(bindings::generate("swift", records, Package), Error);
  EXPECT_THROW(bindings::generate("swift", {}, Package), Error);
}
} // namespace
} // namespace graphc::test
