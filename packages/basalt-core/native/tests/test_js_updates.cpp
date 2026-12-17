// Which bundle a packaged app runs at launch: the one it shipped with, or a
// JavaScript update staged in its data directory -- and what happens to an
// update that fails a check or fails to start. Each case is a directory laid
// out the way a launch finds it, using the update the CLI's signer made
// (fixtures/updates/UpdateFixtures.h).

#include "TestHarness.h"

#include "AppIdentity.h"
#include "JsUpdates.h"
#include "fixtures/updates/UpdateFixtures.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using basalt::AppIdentity;
using basalt::updates::chooseBundle;
using basalt::updates::Choice;

namespace {

// The fixture was published at 1797400000000 for runtime-abc.
AppIdentity optedIn() {
  AppIdentity identity;
  identity.identifier = "dev.example.updates";
  identity.runtime = "runtime-abc";
  identity.packagedAt = 1797300000000;
  identity.updatesUrl = "https://example.com/u";
  identity.updatesPublicKey = basalt::updates::fixtures::publicKey;
  return identity;
}

std::string read(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

void write(const fs::path &file, const std::string &contents) {
  fs::create_directories(file.parent_path());
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out << contents;
}

// A data directory's `updates/`, and the shipped bundle beside it. Removed
// afterwards.
struct Launch {
  fs::path root;
  fs::path updates;
  std::string shipped;

  Launch() {
    root = fs::temp_directory_path() / ("basalt-js-updates-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    fs::remove_all(root);
    updates = root / "data" / "updates";
    fs::create_directories(updates);
    shipped = (root / "Resources" / "main.jsbundle.js").string();
    write(shipped, "globalThis.__basaltUpdate = \"shipped\";\n");
  }

  ~Launch() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }

  Launch(const Launch &) = delete;
  Launch &operator=(const Launch &) = delete;

  // The fixture update, staged as `name` (current, next or next.partial).
  void stage(const std::string &name, bool withManifest = true) const {
    for (const auto &[path, contents] : basalt::updates::fixtures::files) {
      write(updates / name / path, contents);
    }
    if (withManifest) {
      write(updates / name / "update.json", basalt::updates::fixtures::manifest);
    }
  }

  Choice choose(const AppIdentity &identity = optedIn()) const {
    return chooseBundle(shipped, identity, updates);
  }
};

} // namespace

TEST(js_updates_no_updates_directory_runs_the_shipped_bundle) {
  const Launch launch;
  fs::remove_all(launch.updates);
  const Choice choice = launch.choose();
  EXPECT_EQ(choice.bundlePath, launch.shipped);
  EXPECT(!choice.isUpdate);
}

TEST(js_updates_a_verified_update_runs_and_is_pending_until_it_renders) {
  const Launch launch;
  launch.stage("current");
  const Choice choice = launch.choose();
  EXPECT(choice.isUpdate);
  EXPECT_EQ(choice.updateId, std::string("fixture-1"));
  EXPECT_EQ(choice.bundlePath, (launch.updates / "current" / "main.jsbundle.js").string());
  EXPECT_EQ(read(choice.bundlePath), std::string("globalThis.__basaltUpdate = \"fixture\";\n"));
  EXPECT(fs::exists(launch.updates / "pending"));
}

TEST(js_updates_an_app_that_never_opted_in_ignores_the_directory) {
  const Launch launch;
  launch.stage("current");
  AppIdentity identity = optedIn();
  identity.updatesUrl.clear();
  identity.updatesPublicKey.clear();
  EXPECT_EQ(launch.choose(identity).bundlePath, launch.shipped);
  // Left exactly as it was: no opt-in, no reading or deleting.
  EXPECT(fs::exists(launch.updates / "current" / "update.json"));
  EXPECT(!fs::exists(launch.updates / "pending"));
}

TEST(js_updates_an_update_signed_by_another_key_is_deleted) {
  const Launch launch;
  launch.stage("current");
  AppIdentity identity = optedIn();
  identity.updatesPublicKey = basalt::updates::fixtures::otherPublicKey;
  const Choice choice = launch.choose(identity);
  EXPECT_EQ(choice.bundlePath, launch.shipped);
  EXPECT(choice.refused.find("isn't signed by this app's key") != std::string::npos);
  EXPECT(!fs::exists(launch.updates / "current"));
}

TEST(js_updates_an_update_for_other_native_code_is_deleted) {
  const Launch launch;
  launch.stage("current");
  AppIdentity identity = optedIn();
  identity.runtime = "runtime-xyz";
  EXPECT_EQ(launch.choose(identity).bundlePath, launch.shipped);
  EXPECT(!fs::exists(launch.updates / "current"));
}

TEST(js_updates_an_update_published_before_the_package_is_deleted) {
  const Launch launch;
  launch.stage("current");
  AppIdentity identity = optedIn();
  identity.packagedAt = 1797500000000;
  const Choice choice = launch.choose(identity);
  EXPECT_EQ(choice.bundlePath, launch.shipped);
  EXPECT(choice.refused.find("older than this app") != std::string::npos);
  EXPECT(!fs::exists(launch.updates / "current"));
}

TEST(js_updates_a_tampered_file_is_caught_at_launch) {
  // Checked every launch, not only when downloaded: something else that can
  // write the person's files can rewrite this directory in between.
  const Launch launch;
  launch.stage("current");
  write(launch.updates / "current" / "main.jsbundle.js", "globalThis.__basaltUpdate = \"fixturE\";\n");
  EXPECT_EQ(launch.choose().bundlePath, launch.shipped);
  EXPECT(!fs::exists(launch.updates / "current"));
}

TEST(js_updates_an_update_that_did_not_start_is_abandoned_and_remembered) {
  const Launch launch;
  launch.stage("current");
  write(launch.updates / "pending", "fixture-1");
  const Choice choice = launch.choose();
  EXPECT_EQ(choice.bundlePath, launch.shipped);
  EXPECT(choice.refused.find("fixture-1") != std::string::npos);
  EXPECT(!fs::exists(launch.updates / "current"));
  EXPECT(!fs::exists(launch.updates / "pending"));
  EXPECT_EQ(read(launch.updates / "abandoned"), std::string("fixture-1"));
}

TEST(js_updates_a_complete_next_is_promoted_and_run) {
  const Launch launch;
  launch.stage("next");
  const Choice choice = launch.choose();
  EXPECT(choice.isUpdate);
  EXPECT(!fs::exists(launch.updates / "next"));
  EXPECT(fs::exists(launch.updates / "current" / "update.json"));
}

TEST(js_updates_a_promoted_next_replaces_a_pending_current_without_abandoning_it) {
  // A newer update arrived while the old one was pending: the newer one gets
  // its own first launch rather than inheriting the old one's failure.
  const Launch launch;
  launch.stage("current");
  write(launch.updates / "pending", "older");
  launch.stage("next");
  EXPECT(launch.choose().isUpdate);
}

TEST(js_updates_a_partial_download_is_ignored) {
  const Launch launch;
  launch.stage("next.partial", false);
  EXPECT_EQ(launch.choose().bundlePath, launch.shipped);
  EXPECT(!fs::exists(launch.updates / "current"));
}

TEST(js_updates_the_first_mount_clears_pending) {
  const Launch launch;
  launch.stage("current");
  EXPECT(launch.choose().isUpdate);
  EXPECT(fs::exists(launch.updates / "pending"));
  basalt::updates::markStarted();
  EXPECT(!fs::exists(launch.updates / "pending"));
}

TEST(js_updates_a_mount_with_no_update_running_touches_nothing) {
  const Launch launch;
  EXPECT(!launch.choose().isUpdate);
  write(launch.updates / "pending", "left by someone else");
  basalt::updates::markStarted();
  EXPECT(fs::exists(launch.updates / "pending"));
}
