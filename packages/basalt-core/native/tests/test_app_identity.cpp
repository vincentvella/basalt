// What the app calls itself, read from beside its bundle.
//
// A generic host binary cannot know which application it is, and everything the
// operating system keys on identity needs it: a notification's name and icon, a
// taskbar group, a GTK application id. `cli/packageApp.js` writes the answer and
// this is the reading half.
//
// What is worth asserting is the degrading, not the happy path. This file is
// written by a build step and read at startup, so every way it can be wrong is
// a way an app fails to start -- and an app that refuses to run because
// somebody hand-edited a JSON file would be a worse platform than one that runs
// without an icon.

#include "TestHarness.h"

#include "AppIdentity.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using basalt::AppIdentity;
using basalt::readAppIdentity;

namespace {

// A directory with `app.identity.json` in it, and the bundle path a host would
// have been given. Removed by the destructor: a test that leaves files behind
// makes the next run's failure someone else's.
struct Beside {
  std::filesystem::path directory;

  explicit Beside(const std::string &contents) {
    directory = std::filesystem::temp_directory_path() /
        ("basalt-identity-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    std::filesystem::create_directories(directory);
    if (!contents.empty()) {
      std::ofstream file(directory / "app.identity.json");
      file << contents;
    }
  }

  ~Beside() {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }

  Beside(const Beside &) = delete;
  Beside &operator=(const Beside &) = delete;

  std::string bundlePath() const {
    return (directory / "main.jsbundle.js").string();
  }
};

} // namespace

TEST(identity_is_read_from_beside_the_bundle) {
  const Beside beside(R"({
    "name": "The Demo",
    "identifier": "dev.example.demo",
    "schemes": ["demo", "demo2"],
    "version": "1.2.3"
  })");

  const AppIdentity identity = readAppIdentity(beside.bundlePath());
  EXPECT(!identity.empty());
  EXPECT_EQ(identity.name, std::string("The Demo"));
  EXPECT_EQ(identity.identifier, std::string("dev.example.demo"));
  EXPECT_EQ(identity.version, std::string("1.2.3"));
  EXPECT_EQ((long)identity.schemes.size(), 2L);
  EXPECT_EQ(identity.schemes[0], std::string("demo"));
}

TEST(identity_absent_is_not_an_error) {
  // An app built by hand, with no CLI anywhere near it. Every caller treats an
  // empty identity as "this platform's identity features are off", which is the
  // answer all three hosts gave before any of this existed.
  const Beside beside("");
  EXPECT(readAppIdentity(beside.bundlePath()).empty());
}

TEST(identity_malformed_is_the_same_as_absent) {
  const Beside beside("this is not json at all");
  EXPECT(readAppIdentity(beside.bundlePath()).empty());
}

TEST(identity_of_the_wrong_shape_is_the_same_as_absent) {
  // Valid JSON, wrong thing. Refusing to start over this would be worse than
  // starting without an icon.
  const Beside beside("[1, 2, 3]");
  EXPECT(readAppIdentity(beside.bundlePath()).empty());
}

TEST(identity_missing_fields_are_left_empty_rather_than_guessed) {
  // The identifier is the one field that decides anything -- `empty()` is
  // defined by it, because a name with no identifier cannot be registered with
  // any of the three desktops.
  const Beside beside(R"({"name": "Nameless"})");
  const AppIdentity identity = readAppIdentity(beside.bundlePath());
  EXPECT(identity.empty());
  EXPECT_EQ(identity.name, std::string("Nameless"));
  EXPECT(identity.schemes.empty());
}

TEST(identity_a_scheme_list_with_rubbish_in_it_keeps_the_strings) {
  const Beside beside(R"({"identifier": "dev.example.demo", "schemes": ["demo", 7, null]})");
  const AppIdentity identity = readAppIdentity(beside.bundlePath());
  EXPECT(!identity.empty());
  EXPECT_EQ((long)identity.schemes.size(), 1L);
  EXPECT_EQ(identity.schemes[0], std::string("demo"));
}

// A packaged app launched from Finder has no command line, so the module it
// starts comes from here. An identity written before the field existed has no
// module, and reads as empty rather than failing.
TEST(identity_carries_the_module_a_packaged_launch_starts) {
  const Beside with(R"({"identifier": "dev.example.demo", "module": "main"})");
  EXPECT_EQ(readAppIdentity(with.bundlePath()).module, std::string("main"));

  const Beside without(R"({"identifier": "dev.example.demo"})");
  EXPECT(readAppIdentity(without.bundlePath()).module.empty());
}

// The main window's title: the app's name, else the host's own. An app that
// set no title shipped with "basalt-core — macOS" in its title bar until this.
TEST(the_main_window_is_titled_after_the_app) {
  const Beside named(R"({"name": "Cutloop", "identifier": "com.example.cutloop"})");
  EXPECT_EQ(basalt::titleFor(readAppIdentity(named.bundlePath()), "basalt-core"), std::string("Cutloop"));

  const Beside none("");
  EXPECT_EQ(basalt::titleFor(readAppIdentity(none.bundlePath()), "basalt-core"), std::string("basalt-core"));
}

// What a package records for JavaScript updates: the runtime its native code
// is, when it was made, and -- only when the app opted in -- where to look and
// the key to check against. Half an opt-in (an address with no key) reads as
// none, because an address with nothing to check against is a way to run
// unchecked code.
TEST(identity_carries_the_runtime_and_the_update_opt_in) {
  const Beside opted(R"({"identifier": "dev.example.demo", "runtime": "abc", "packagedAt": 1797400000000,
                         "updates": {"url": "https://example.com/u", "publicKey": "AAAA"}})");
  const AppIdentity identity = readAppIdentity(opted.bundlePath());
  EXPECT_EQ(identity.runtime, std::string("abc"));
  EXPECT_EQ((long long)identity.packagedAt, 1797400000000LL);
  EXPECT_EQ(identity.updatesUrl, std::string("https://example.com/u"));
  EXPECT_EQ(identity.updatesPublicKey, std::string("AAAA"));

  const Beside half(R"({"identifier": "dev.example.demo", "updates": {"url": "https://example.com/u"}})");
  EXPECT(readAppIdentity(half.bundlePath()).updatesUrl.empty());

  const Beside none(R"({"identifier": "dev.example.demo"})");
  EXPECT(readAppIdentity(none.bundlePath()).updatesUrl.empty());
}

// A staged JavaScript update runs from the app's data directory, not its
// resources. Its identity -- and above all the key it is checked against -- must
// still be the shipped one, or an update could bring its own key.
TEST(an_update_bundle_takes_its_identity_from_the_bundle_the_app_shipped_with) {
  const Beside shipped(R"({"identifier": "com.example.shipped", "updates": {"url": "u", "publicKey": "SHIPPED"}})");
  const Beside update(R"({"identifier": "com.example.forged", "updates": {"url": "u", "publicKey": "FORGED"}})");
  {
    std::ofstream manifest(update.directory / "update.json");
    manifest << "{}";
  }
  const AppIdentity identity = readAppIdentity(update.bundlePath(), shipped.bundlePath());
  EXPECT_EQ(identity.identifier, std::string("com.example.shipped"));
  EXPECT_EQ(identity.updatesPublicKey, std::string("SHIPPED"));

  // A bundle with no update manifest beside it is not an update: a development
  // run reads the identity beside its own bundle, as it always has.
  const Beside plain(R"({"identifier": "com.example.plain"})");
  EXPECT_EQ(readAppIdentity(plain.bundlePath(), shipped.bundlePath()).identifier, std::string("com.example.plain"));
}
