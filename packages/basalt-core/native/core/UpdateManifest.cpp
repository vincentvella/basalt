#include "UpdateManifest.h"

#include "BlobModule.h"

#include <folly/json.h>

#include <algorithm>
#include <array>
#include <fstream>

#include "monocypher-ed25519.h"

namespace basalt::updates {

namespace {

bool hasLineBreakOrTab(const std::string &value) {
  return std::any_of(value.begin(), value.end(), [](char c) {
    return static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
  });
}

std::optional<std::string> stringField(const folly::dynamic &object, const char *name, std::string &error) {
  const auto *value = object.get_ptr(name);
  if (!value || !value->isString() || value->getString().empty()) {
    error = std::string("the manifest has no ") + name;
    return std::nullopt;
  }
  if (hasLineBreakOrTab(value->getString())) {
    error = std::string("the manifest's ") + name + " has a control character";
    return std::nullopt;
  }
  return value->getString();
}

bool isLowerHex(const std::string &value, std::size_t length) {
  return value.size() == length &&
         std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string toHex(const std::uint8_t *bytes, std::size_t count) {
  static const char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(count * 2);
  for (std::size_t i = 0; i < count; ++i) {
    out.push_back(digits[bytes[i] >> 4]);
    out.push_back(digits[bytes[i] & 0xf]);
  }
  return out;
}

} // namespace

bool isContainedPath(const std::string &path) {
  if (path.empty() || path.front() == '/' || hasLineBreakOrTab(path) || path.find('\\') != std::string::npos ||
      path.find(':') != std::string::npos) {
    return false;
  }
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = std::min(path.find('/', start), path.size());
    const std::string segment = path.substr(start, end - start);
    if (segment.empty() || segment == "." || segment == "..") {
      return false;
    }
    start = end + 1;
  }
  return true;
}

std::optional<Manifest> parseManifest(const std::string &json, std::string &error) {
  folly::dynamic parsed;
  try {
    parsed = folly::parseJson(json);
  } catch (const std::exception &e) {
    error = std::string("the manifest isn't JSON: ") + e.what();
    return std::nullopt;
  }
  if (!parsed.isObject()) {
    error = "the manifest isn't a JSON object";
    return std::nullopt;
  }
  Manifest manifest;
  auto id = stringField(parsed, "id", error);
  auto runtime = id ? stringField(parsed, "runtime", error) : std::nullopt;
  auto desktop = runtime ? stringField(parsed, "desktop", error) : std::nullopt;
  auto signature = desktop ? stringField(parsed, "signature", error) : std::nullopt;
  if (!signature) {
    return std::nullopt;
  }
  manifest.id = *id;
  manifest.runtime = *runtime;
  manifest.desktop = *desktop;
  manifest.signature = *signature;

  const auto *published = parsed.get_ptr("published");
  if (!published || !published->isInt() || published->getInt() <= 0) {
    error = "the manifest has no publication time";
    return std::nullopt;
  }
  manifest.published = published->getInt();

  const auto *files = parsed.get_ptr("files");
  if (!files || !files->isArray() || files->empty()) {
    error = "the manifest lists no files";
    return std::nullopt;
  }
  for (const auto &entry : *files) {
    if (!entry.isObject()) {
      error = "a file in the manifest isn't an object";
      return std::nullopt;
    }
    ManifestFile file;
    auto path = stringField(entry, "path", error);
    auto url = path ? stringField(entry, "url", error) : std::nullopt;
    auto sha512 = url ? stringField(entry, "sha512", error) : std::nullopt;
    if (!sha512) {
      return std::nullopt;
    }
    if (!isContainedPath(*path)) {
      error = "the manifest's file " + *path + " would leave the update's directory";
      return std::nullopt;
    }
    if (!isLowerHex(*sha512, 128)) {
      error = "the manifest's digest for " + *path + " isn't a SHA-512";
      return std::nullopt;
    }
    const auto *size = entry.get_ptr("size");
    if (!size || !size->isInt() || size->getInt() < 0) {
      error = "the manifest has no size for " + *path;
      return std::nullopt;
    }
    file.path = *path;
    file.url = *url;
    file.sha512 = *sha512;
    file.size = static_cast<std::uint64_t>(size->getInt());
    manifest.files.push_back(std::move(file));
  }
  std::sort(manifest.files.begin(), manifest.files.end(),
            [](const ManifestFile &a, const ManifestFile &b) { return a.path < b.path; });
  for (std::size_t i = 1; i < manifest.files.size(); ++i) {
    if (manifest.files[i].path == manifest.files[i - 1].path) {
      error = "the manifest lists " + manifest.files[i].path + " twice";
      return std::nullopt;
    }
  }
  return manifest;
}

std::string updateMessage(const Manifest &manifest) {
  std::vector<const ManifestFile *> files;
  for (const auto &file : manifest.files) {
    files.push_back(&file);
  }
  std::sort(files.begin(), files.end(), [](const ManifestFile *a, const ManifestFile *b) { return a->path < b->path; });
  std::string message = "basalt-update 1\n";
  message += "id\t" + manifest.id + "\n";
  message += "runtime\t" + manifest.runtime + "\n";
  message += "desktop\t" + manifest.desktop + "\n";
  message += "published\t" + std::to_string(manifest.published) + "\n";
  for (const auto *file : files) {
    message += "file\t" + file->path + "\t" + std::to_string(file->size) + "\t" + file->sha512 + "\n";
  }
  return message;
}

bool verifySignature(const Manifest &manifest, const std::string &publicKeyBase64, std::string &error) {
  const std::string key = basalt::detail::base64Decode(publicKeyBase64);
  if (key.size() != 32) {
    error = "the app's update key isn't an Ed25519 public key";
    return false;
  }
  const std::string signature = basalt::detail::base64Decode(manifest.signature);
  if (signature.size() != 64) {
    error = "the update's signature isn't an Ed25519 signature";
    return false;
  }
  const std::string message = updateMessage(manifest);
  const int result = crypto_ed25519_check(reinterpret_cast<const std::uint8_t *>(signature.data()),
                                          reinterpret_cast<const std::uint8_t *>(key.data()),
                                          reinterpret_cast<const std::uint8_t *>(message.data()), message.size());
  if (result != 0) {
    error = "the update isn't signed by this app's key";
    return false;
  }
  return true;
}

std::optional<std::string> sha512File(const std::filesystem::path &file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  crypto_sha512_ctx context;
  crypto_sha512_init(&context);
  std::array<char, 64 * 1024> buffer{};
  while (in) {
    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto got = in.gcount();
    if (got > 0) {
      crypto_sha512_update(&context, reinterpret_cast<const std::uint8_t *>(buffer.data()),
                           static_cast<std::size_t>(got));
    }
  }
  if (in.bad()) {
    return std::nullopt;
  }
  std::array<std::uint8_t, 64> digest{};
  crypto_sha512_final(&context, digest.data());
  return toHex(digest.data(), digest.size());
}

bool verifyFiles(const Manifest &manifest, const std::filesystem::path &directory, std::string &error) {
  for (const auto &file : manifest.files) {
    if (!isContainedPath(file.path)) {
      error = file.path + " would leave the update's directory";
      return false;
    }
    const auto full = directory / std::filesystem::path(file.path);
    std::error_code code;
    const auto status = std::filesystem::symlink_status(full, code);
    if (code || !std::filesystem::is_regular_file(status)) {
      error = file.path + " is missing from the update";
      return false;
    }
    if (std::filesystem::file_size(full, code) != file.size || code) {
      error = file.path + " isn't the size the update says";
      return false;
    }
    const auto digest = sha512File(full);
    if (!digest || *digest != file.sha512) {
      error = file.path + " isn't the file the update was signed with";
      return false;
    }
  }
  return true;
}

} // namespace basalt::updates
