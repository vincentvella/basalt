#include "JsUpdates.h"

#include "UpdateManifest.h"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>

namespace basalt::updates {

namespace {

namespace fs = std::filesystem;

std::mutex &stateMutex() {
  static std::mutex mutex;
  return mutex;
}

Choice &lastChoice() {
  static Choice choice;
  return choice;
}

fs::path &pendingPath() {
  static fs::path path;
  return path;
}

std::atomic<bool> &started() {
  static std::atomic<bool> value{false};
  return value;
}

std::string readFile(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

void writeFile(const fs::path &file, const std::string &contents) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out << contents;
}

void removeAll(const fs::path &path) {
  std::error_code ignored;
  fs::remove_all(path, ignored);
}

Choice shipped(const std::string &bundle, std::string refused = {}) {
  Choice choice;
  choice.bundlePath = bundle;
  choice.refused = std::move(refused);
  return choice;
}

// Why the update in `directory` may not run here, or empty when it may.
std::string refusal(const fs::path &directory, const AppIdentity &identity, Manifest &manifest) {
  std::string error;
  auto parsed = parseManifest(readFile(directory / kManifestFileName), error);
  if (!parsed) {
    return error;
  }
  manifest = *parsed;
  if (!verifySignature(manifest, identity.updatesPublicKey, error)) {
    return error;
  }
  if (identity.runtime.empty() || manifest.runtime != identity.runtime) {
    return "it was built for other native code (runtime " + manifest.runtime + ", this app is " +
           (identity.runtime.empty() ? "unrecorded" : identity.runtime) + ")";
  }
  if (manifest.published <= identity.packagedAt) {
    return "it is older than this app";
  }
  bool hasBundle = false;
  for (const auto &file : manifest.files) {
    hasBundle = hasBundle || file.path == "main.jsbundle.js";
  }
  if (!hasBundle) {
    return "it has no main.jsbundle.js";
  }
  if (!verifyFiles(manifest, directory, error)) {
    return error;
  }
  return {};
}

} // namespace

static Choice decide(const std::string &shippedBundle, const AppIdentity &identity, const fs::path &updatesDir) {
  if (shippedBundle.empty() || identity.updatesUrl.empty() || identity.updatesPublicKey.empty()) {
    return shipped(shippedBundle);
  }
  std::error_code code;
  if (!fs::is_directory(updatesDir, code)) {
    return shipped(shippedBundle);
  }
  const fs::path next = updatesDir / "next";
  const fs::path current = updatesDir / "current";
  const fs::path pending = updatesDir / "pending";

  // 1. Promote a completely staged update: its manifest is written last.
  if (fs::is_regular_file(next / kManifestFileName, code)) {
    removeAll(current);
    fs::rename(next, current, code);
    fs::remove(pending, code);
    if (code) {
      removeAll(next);
    }
  }

  // 2. The last launch of current/ never rendered: give it up.
  if (fs::exists(pending, code)) {
    std::string id;
    std::string ignored;
    if (auto parsed = parseManifest(readFile(current / kManifestFileName), ignored)) {
      writeFile(updatesDir / "abandoned", parsed->id);
      id = parsed->id;
    }
    removeAll(current);
    fs::remove(pending, code);
    return shipped(shippedBundle, "update " + (id.empty() ? std::string("in current/") : id) +
                                      " didn't start last time, so it was abandoned");
  }

  if (!fs::is_regular_file(current / kManifestFileName, code)) {
    return shipped(shippedBundle);
  }

  // 3. Every check, every launch.
  Manifest manifest;
  const std::string why = refusal(current, identity, manifest);
  if (!why.empty()) {
    removeAll(current);
    return shipped(shippedBundle, "the staged update was deleted: " + why);
  }

  // 4. Run it, pending until it renders.
  writeFile(pending, manifest.id);
  Choice choice;
  choice.bundlePath = (current / "main.jsbundle.js").string();
  choice.isUpdate = true;
  choice.updateId = manifest.id;
  choice.published = manifest.published;
  {
    std::lock_guard<std::mutex> lock(stateMutex());
    pendingPath() = pending;
  }
  started().store(false);
  return choice;
}

Choice chooseBundle(const std::string &shippedBundle, const AppIdentity &identity, const fs::path &updatesDir) {
  {
    std::lock_guard<std::mutex> lock(stateMutex());
    pendingPath().clear();
  }
  Choice choice = decide(shippedBundle, identity, updatesDir);
  if (!choice.refused.empty()) {
    std::fprintf(stderr, "basalt: running the bundle the app shipped with: %s\n", choice.refused.c_str());
  }
  std::lock_guard<std::mutex> lock(stateMutex());
  lastChoice() = choice;
  return choice;
}

void markStarted() {
  // On every mount transaction, so one relaxed load once it has happened.
  if (started().load(std::memory_order_relaxed) || started().exchange(true)) {
    return;
  }
  fs::path pending;
  {
    std::lock_guard<std::mutex> lock(stateMutex());
    pending = pendingPath();
  }
  if (!pending.empty()) {
    std::error_code ignored;
    fs::remove(pending, ignored);
  }
}

const Choice &launchChoice() {
  std::lock_guard<std::mutex> lock(stateMutex());
  return lastChoice();
}

} // namespace basalt::updates
