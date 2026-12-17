#include "Staging.h"

#include "UpdateManifest.h"

#include <fstream>

namespace basalt::updates {

namespace fs = std::filesystem;

namespace {

fs::path partialDir(const fs::path &updatesDir) {
  return updatesDir / "next.partial";
}

} // namespace

bool beginStaging(const fs::path &updatesDir, std::string &error) {
  std::error_code code;
  fs::remove_all(partialDir(updatesDir), code);
  fs::create_directories(partialDir(updatesDir), code);
  if (code) {
    error = "couldn't make " + partialDir(updatesDir).string() + ": " + code.message();
    return false;
  }
  return true;
}

bool stageFile(const fs::path &updatesDir, const std::string &path, const std::string &bytes, std::string &error) {
  if (!isContainedPath(path)) {
    error = path + " would leave the update's directory";
    return false;
  }
  const fs::path target = partialDir(updatesDir) / fs::path(path);
  std::error_code code;
  fs::create_directories(target.parent_path(), code);
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  if (!out) {
    error = "couldn't write " + path;
    return false;
  }
  return true;
}

bool commitStaging(const fs::path &updatesDir, const std::string &manifestJson, const AppIdentity &identity,
                   std::string &error) {
  const fs::path partial = partialDir(updatesDir);
  auto fail = [&](const std::string &why) {
    std::error_code ignored;
    fs::remove_all(partial, ignored);
    error = why;
    return false;
  };
  auto manifest = parseManifest(manifestJson, error);
  if (!manifest) {
    return fail(error);
  }
  if (!verifySignature(*manifest, identity.updatesPublicKey, error)) {
    return fail(error);
  }
  if (identity.runtime.empty() || manifest->runtime != identity.runtime) {
    return fail("the update was built for other native code (runtime " + manifest->runtime + ")");
  }
  if (manifest->published <= identity.packagedAt) {
    return fail("the update is older than this app");
  }
  if (!verifyFiles(*manifest, partial, error)) {
    return fail(error);
  }
  {
    std::ofstream out(partial / kManifestFileName, std::ios::binary | std::ios::trunc);
    out << manifestJson;
    out.close();
    if (!out) {
      return fail("couldn't write the update's manifest");
    }
  }
  std::error_code code;
  fs::remove_all(updatesDir / "next", code);
  fs::rename(partial, updatesDir / "next", code);
  if (code) {
    return fail("couldn't move the update into place: " + code.message());
  }
  return true;
}

} // namespace basalt::updates
