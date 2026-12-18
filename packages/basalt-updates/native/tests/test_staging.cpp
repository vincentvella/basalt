// Staging a downloaded JavaScript update: written into next.partial/, promoted
// to next/ only when the whole set verifies. Run in every host's suite, with
// the update the CLI's signer made (basalt-core's
// native/tests/fixtures/updates/UpdateFixtures.h).

#include "TestHarness.h"

#include "Staging.h"
#include "fixtures/updates/UpdateFixtures.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using namespace basalt::updates;

namespace {

basalt::AppIdentity identity() {
  basalt::AppIdentity id;
  id.identifier = "dev.example.staging";
  id.runtime = "runtime-abc";
  id.packagedAt = 1797300000000;
  id.updatesUrl = "https://example.com/u";
  id.updatesPublicKey = fixtures::publicKey;
  return id;
}

struct Updates {
  fs::path dir;
  Updates() {
    dir = fs::temp_directory_path() / ("basalt-staging-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  ~Updates() {
    std::error_code ignored;
    fs::remove_all(dir, ignored);
  }
  Updates(const Updates &) = delete;
  Updates &operator=(const Updates &) = delete;

  // Stages the fixture's files, `tamper` changing one byte of the bundle.
  void stageAll(bool tamper = false) const {
    std::string error;
    EXPECT(beginStaging(dir, error));
    for (auto [path, contents] : fixtures::files) {
      if (tamper && path == "main.jsbundle.js") {
        contents[0] = contents[0] == 'g' ? 'G' : 'g';
      }
      EXPECT(stageFile(dir, path, contents, error));
    }
  }
};

} // namespace

TEST(staging_a_verified_update_puts_it_in_next_with_its_manifest_last) {
  const Updates updates;
  updates.stageAll();
  std::string error;
  EXPECT(commitStaging(updates.dir, fixtures::manifest, identity(), error));
  EXPECT(fs::exists(updates.dir / "next" / "update.json"));
  EXPECT(fs::exists(updates.dir / "next" / "assets" / "logo.txt"));
  EXPECT(!fs::exists(updates.dir / "next.partial"));
}

TEST(staging_refuses_a_set_with_one_wrong_byte_and_leaves_no_next) {
  const Updates updates;
  updates.stageAll(true);
  std::string error;
  EXPECT(!commitStaging(updates.dir, fixtures::manifest, identity(), error));
  EXPECT(error.find("main.jsbundle.js") != std::string::npos);
  EXPECT(!fs::exists(updates.dir / "next"));
  EXPECT(!fs::exists(updates.dir / "next.partial"));
}

TEST(staging_refuses_an_update_signed_by_another_key) {
  const Updates updates;
  updates.stageAll();
  basalt::AppIdentity other = identity();
  other.updatesPublicKey = fixtures::otherPublicKey;
  std::string error;
  EXPECT(!commitStaging(updates.dir, fixtures::manifest, other, error));
  EXPECT(!fs::exists(updates.dir / "next"));
}

TEST(staging_refuses_an_update_for_other_native_code_or_older_than_the_app) {
  const Updates updates;
  basalt::AppIdentity otherRuntime = identity();
  otherRuntime.runtime = "runtime-xyz";
  basalt::AppIdentity newerApp = identity();
  newerApp.packagedAt = 1797500000000;
  std::string error;
  updates.stageAll();
  EXPECT(!commitStaging(updates.dir, fixtures::manifest, otherRuntime, error));
  updates.stageAll();
  EXPECT(!commitStaging(updates.dir, fixtures::manifest, newerApp, error));
  EXPECT(!fs::exists(updates.dir / "next"));
}

TEST(staging_a_file_outside_the_update_is_refused_unwritten) {
  const Updates updates;
  std::string error;
  EXPECT(beginStaging(updates.dir, error));
  EXPECT(!stageFile(updates.dir, "../escaped.js", "x", error));
  EXPECT(!fs::exists(updates.dir / "escaped.js"));
}

TEST(staging_a_missing_file_is_refused) {
  const Updates updates;
  std::string error;
  EXPECT(beginStaging(updates.dir, error));
  EXPECT(stageFile(updates.dir, fixtures::files[0].first, fixtures::files[0].second, error));
  EXPECT(!commitStaging(updates.dir, fixtures::manifest, identity(), error));
  EXPECT(!fs::exists(updates.dir / "next"));
}

TEST(staging_a_newer_update_replaces_one_already_waiting) {
  const Updates updates;
  updates.stageAll();
  std::string error;
  EXPECT(commitStaging(updates.dir, fixtures::manifest, identity(), error));
  updates.stageAll();
  EXPECT(commitStaging(updates.dir, fixtures::manifest, identity(), error));
  EXPECT(fs::exists(updates.dir / "next" / "update.json"));
}
