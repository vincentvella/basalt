// A JavaScript update's manifest, checked the way the host checks it before
// running any of the update.
//
// The signed fixture comes from the CLI's own signer (cli/updateSignature.ts,
// through fixtures/updates/make_fixtures.ts), so these tests are also the
// guarantee that Node and the host agree on what is signed.

#include "TestHarness.h"

#include "UpdateManifest.h"
#include "fixtures/updates/UpdateFixtures.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

using namespace basalt::updates;

namespace {

// The fixture's files written into a fresh directory, removed afterwards.
struct Staged {
  std::filesystem::path directory;

  Staged() {
    directory = std::filesystem::temp_directory_path() /
        ("basalt-update-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    std::filesystem::remove_all(directory);
    for (const auto &[path, contents] : fixtures::files) {
      write(path, contents);
    }
  }

  ~Staged() {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }

  Staged(const Staged &) = delete;
  Staged &operator=(const Staged &) = delete;

  void write(const std::string &path, const std::string &contents) const {
    const auto full = directory / path;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream out(full, std::ios::binary | std::ios::trunc);
    out << contents;
  }
};

Manifest parsedFixture() {
  std::string error;
  auto manifest = parseManifest(fixtures::manifest, error);
  if (!manifest) {
    throw std::runtime_error("the fixture didn't parse: " + error);
  }
  return *manifest;
}

std::string withPath(const std::string &path) {
  return std::string(R"({"id":"x","runtime":"r","desktop":"macos","published":1,"signature":"s","files":[{"path":")") +
         path + R"(","url":"u","size":1,"sha512":")" + std::string(128, 'a') + R"("}]})";
}

} // namespace

TEST(an_update_signed_by_the_apps_key_passes) {
  const Manifest manifest = parsedFixture();
  std::string error;
  EXPECT(verifySignature(manifest, fixtures::publicKey, error));
  const Staged staged;
  EXPECT(verifyFiles(manifest, staged.directory, error));
}

TEST(an_update_signed_by_another_key_fails) {
  const Manifest manifest = parsedFixture();
  std::string error;
  EXPECT(!verifySignature(manifest, fixtures::otherPublicKey, error));
  EXPECT(error.find("isn't signed by this app's key") != std::string::npos);
}

TEST(a_field_changed_after_signing_fails) {
  std::string error;
  for (auto change : {0, 1, 2, 3, 4}) {
    Manifest manifest = parsedFixture();
    switch (change) {
    case 0: manifest.runtime = "runtime-xyz"; break;
    case 1: manifest.published += 1; break;
    case 2: manifest.id = "fixture-2"; break;
    case 3: manifest.files[0].size += 1; break;
    case 4: manifest.files[1].sha512[0] = manifest.files[1].sha512[0] == 'a' ? 'b' : 'a'; break;
    }
    EXPECT(!verifySignature(manifest, fixtures::publicKey, error));
  }
}

TEST(the_url_is_not_signed_so_changing_it_does_not_break_the_signature) {
  // A file is known by its digest, not where it was fetched from.
  Manifest manifest = parsedFixture();
  manifest.files[0].url = "https://elsewhere.example/x";
  std::string error;
  EXPECT(verifySignature(manifest, fixtures::publicKey, error));
}

TEST(a_file_altered_after_signing_fails) {
  const Manifest manifest = parsedFixture();
  const Staged staged;
  // Same length, one byte different: only the digest can tell.
  staged.write("main.jsbundle.js", "globalThis.__basaltUpdate = \"fixturE\";\n");
  std::string error;
  EXPECT(!verifyFiles(manifest, staged.directory, error));
  EXPECT(error.find("main.jsbundle.js") != std::string::npos);
}

TEST(a_file_of_the_wrong_size_fails) {
  const Manifest manifest = parsedFixture();
  const Staged staged;
  staged.write("assets/logo.txt", "longer than it was signed\n");
  std::string error;
  EXPECT(!verifyFiles(manifest, staged.directory, error));
}

TEST(a_missing_file_fails) {
  const Manifest manifest = parsedFixture();
  const Staged staged;
  std::filesystem::remove(staged.directory / "assets/logo.txt");
  std::string error;
  EXPECT(!verifyFiles(manifest, staged.directory, error));
  EXPECT(error.find("missing") != std::string::npos);
}

TEST(a_symbolic_link_in_place_of_a_file_fails) {
  const Manifest manifest = parsedFixture();
  const Staged staged;
  // Pointing at a file with the right contents, so only the refusal to follow
  // links can fail it: nothing outside the update's directory is read.
  const auto outside = staged.directory.parent_path() / (staged.directory.filename().string() + "-outside");
  {
    std::ofstream out(outside, std::ios::binary);
    out << fixtures::files[0].second;
  }
  std::filesystem::remove(staged.directory / "main.jsbundle.js");
  std::error_code code;
  std::filesystem::create_symlink(outside, staged.directory / "main.jsbundle.js", code);
  if (!code) {
    std::string error;
    EXPECT(!verifyFiles(manifest, staged.directory, error));
  }
  std::filesystem::remove(outside, code);
}

TEST(a_path_that_would_leave_the_update_directory_is_refused) {
  for (const std::string path : {"../escape.js", "/etc/passwd", "a/../../b", "a//b", "./a", "a\\\\b", "C:x", "a/."}) {
    std::string error;
    EXPECT(!parseManifest(withPath(path), error));
    EXPECT(!error.empty());
  }
  std::string error;
  EXPECT(parseManifest(withPath("assets/nested/ok.png"), error).has_value());
}

TEST(a_control_character_in_a_field_is_refused) {
  // The signed message is one field per line; a newline inside a value could
  // otherwise forge another line.
  std::string error;
  EXPECT(!parseManifest(withPath("a\\nfile\\tb"), error));
  const std::string forged = std::string(fixtures::manifest).replace(fixtures::manifest.find("fixture-1"), 9, "x\\nruntime\\ty");
  EXPECT(!parseManifest(forged, error));
}

TEST(a_manifest_missing_a_field_is_an_error_not_a_default) {
  std::string error;
  EXPECT(!parseManifest("{}", error));
  EXPECT(!parseManifest("[]", error));
  EXPECT(!parseManifest("not json", error));
  EXPECT(!parseManifest(R"({"id":"x","runtime":"r","desktop":"d","published":1,"signature":"s","files":[]})", error));
}

TEST(the_same_file_twice_is_refused) {
  const std::string twice = std::string(R"({"id":"x","runtime":"r","desktop":"macos","published":1,"signature":"s","files":[)") +
                            R"({"path":"a","url":"u","size":1,"sha512":")" + std::string(128, 'a') + R"("},)" +
                            R"({"path":"a","url":"v","size":1,"sha512":")" + std::string(128, 'b') + R"("}]})";
  std::string error;
  EXPECT(!parseManifest(twice, error));
}

TEST(a_key_or_signature_of_the_wrong_length_is_refused) {
  Manifest manifest = parsedFixture();
  std::string error;
  EXPECT(!verifySignature(manifest, "c2hvcnQ=", error));
  manifest.signature = "c2hvcnQ=";
  EXPECT(!verifySignature(manifest, fixtures::publicKey, error));
}
