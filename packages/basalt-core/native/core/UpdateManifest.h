#pragma once

// A JavaScript update's manifest, and the checks it has to pass before any of
// the update runs.
//
// An update is a manifest plus loose files (the bundle and its assets) rather
// than an archive, so nothing here unpacks untrusted input; see
// openspec/changes/add-js-updates/design.md.
//
// What is signed is not the manifest's JSON but a message built from its
// fields (updateMessage), because Node and folly escape JSON differently and a
// signature over bytes that two sides spell differently is a signature nobody
// can check. cli/updateSignature.ts builds the same message; the fixtures in
// tests/fixtures/updates/ are made by it and checked here.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace basalt::updates {

// What a staged update's manifest is called, beside its bundle.
inline constexpr const char *kManifestFileName = "update.json";

struct ManifestFile {
  // Where it goes in the update's directory, `/`-separated and relative:
  // `main.jsbundle.js`, `assets/logo.png`.
  std::string path;
  // Where to fetch it, relative to the manifest. Not signed: a file is known by
  // its digest, so a URL pointing elsewhere can only fail.
  std::string url;
  std::uint64_t size = 0;
  // SHA-512, lowercase hex.
  std::string sha512;
};

struct Manifest {
  std::string id;
  // The runtime fingerprint of the native code this update was built for.
  std::string runtime;
  std::string desktop;
  // Milliseconds since the epoch.
  std::int64_t published = 0;
  std::vector<ManifestFile> files;
  // Ed25519 over updateMessage(), base64.
  std::string signature;
};

// Parses a manifest. A missing or mistyped field, or a file path that could
// leave the update's directory, is an error rather than a default.
std::optional<Manifest> parseManifest(const std::string &json, std::string &error);

// The exact bytes the signature covers. One line per field, then one per file
// sorted by path; every value is free of newlines and tabs, which parsing
// enforces, so the lines cannot be forged by a crafted value.
std::string updateMessage(const Manifest &manifest);

// Whether `manifest.signature` is a signature over updateMessage() by the key
// whose 32 raw bytes are `publicKeyBase64`.
bool verifySignature(const Manifest &manifest, const std::string &publicKeyBase64, std::string &error);

// Whether every file the manifest lists is in `directory` with its size and
// digest. A symbolic link is refused, so nothing outside the directory is read.
bool verifyFiles(const Manifest &manifest, const std::filesystem::path &directory, std::string &error);

// A path that stays inside a directory when joined to it: relative, `/`
// separated, no empty, `.` or `..` segments, no backslash or control character.
bool isContainedPath(const std::string &path);

// SHA-512 of a file, lowercase hex; nullopt when it cannot be read.
std::optional<std::string> sha512File(const std::filesystem::path &file);

} // namespace basalt::updates
