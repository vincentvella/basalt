#include "UpdatesModule.h"

#include "AppIdentity.h"
#include "AppPaths.h"
#include "BlobModule.h"
#include "JsUpdates.h"
#include "Staging.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace basalt {

namespace {

namespace fs = std::filesystem;
using facebook::jsi::Object;
using facebook::jsi::String;
using facebook::jsi::Value;

const char *desktopName() {
#if defined(__APPLE__)
  return "macos";
#elif defined(_WIN32)
  return "windows";
#else
  return "linux";
#endif
}

// Why updates can't run here, or empty when they can.
std::string unsupportedReason() {
#if !defined(__APPLE__)
  return std::string("JavaScript updates need a packaged release, which ") +
         (desktopName() == std::string("windows") ? "Windows" : "Linux") + " doesn't have yet";
#else
  if (shippedBundlePath().empty()) {
    return "this isn't a packaged app: JavaScript updates replace the bundle a packaged app shipped with";
  }
  const AppIdentity &identity = appIdentity();
  if (identity.updatesUrl.empty() || identity.updatesPublicKey.empty()) {
    return "this app wasn't packaged with basalt.updates in its app.json";
  }
  if (identity.runtime.empty()) {
    return "this app was packaged before updates existed: package it again";
  }
  return {};
#endif
}

fs::path updatesDir() {
  const std::string data = applicationDataPathFor(appIdentity().identifier);
  return data.empty() ? fs::path() : fs::path(data) / "updates";
}

Value result(facebook::jsi::Runtime &runtime, bool ok, const std::string &error) {
  return ok ? Value::null() : Value(String::createFromUtf8(runtime, error));
}

} // namespace

UpdatesModule::UpdatesModule(std::shared_ptr<facebook::react::CallInvoker> jsInvoker)
    : TurboModule(kModuleName, std::move(jsInvoker)) {
  methodMap_["info"] = MethodMetadata{0, info};
  methodMap_["begin"] = MethodMetadata{0, begin};
  methodMap_["stage"] = MethodMetadata{2, stage};
  methodMap_["commit"] = MethodMetadata{1, commit};
}

Value UpdatesModule::info(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &, const Value *, size_t) {
  Object answer(runtime);
  const std::string reason = unsupportedReason();
  answer.setProperty(runtime, "supported", reason.empty());
  answer.setProperty(runtime, "desktop", String::createFromUtf8(runtime, desktopName()));
  if (!reason.empty()) {
    answer.setProperty(runtime, "reason", String::createFromUtf8(runtime, reason));
    return answer;
  }
  const AppIdentity &identity = appIdentity();
  answer.setProperty(runtime, "url", String::createFromUtf8(runtime, identity.updatesUrl));
  answer.setProperty(runtime, "runtime", String::createFromUtf8(runtime, identity.runtime));
  answer.setProperty(runtime, "packagedAt", static_cast<double>(identity.packagedAt));
  const updates::Choice &choice = updates::launchChoice();
  if (choice.isUpdate) {
    Object running(runtime);
    running.setProperty(runtime, "id", String::createFromUtf8(runtime, choice.updateId));
    running.setProperty(runtime, "published", static_cast<double>(choice.published));
    answer.setProperty(runtime, "running", std::move(running));
  } else {
    answer.setProperty(runtime, "running", Value::null());
  }
  std::ifstream abandoned(updatesDir() / "abandoned");
  std::stringstream id;
  id << abandoned.rdbuf();
  answer.setProperty(runtime, "abandoned",
                     id.str().empty() ? Value::null() : Value(String::createFromUtf8(runtime, id.str())));
  return answer;
}

Value UpdatesModule::begin(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &, const Value *, size_t) {
  const std::string reason = unsupportedReason();
  if (!reason.empty()) {
    return String::createFromUtf8(runtime, reason);
  }
  std::string error;
  return result(runtime, updates::beginStaging(updatesDir(), error), error);
}

Value UpdatesModule::stage(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &, const Value *args,
                           size_t count) {
  if (count < 2 || !args[0].isString() || !args[1].isString()) {
    return String::createFromUtf8(runtime, "stage(path, base64) takes two strings");
  }
  const std::string reason = unsupportedReason();
  if (!reason.empty()) {
    return String::createFromUtf8(runtime, reason);
  }
  const std::string bytes = detail::base64Decode(args[1].getString(runtime).utf8(runtime));
  std::string error;
  return result(runtime, updates::stageFile(updatesDir(), args[0].getString(runtime).utf8(runtime), bytes, error),
                error);
}

Value UpdatesModule::commit(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &, const Value *args,
                            size_t count) {
  if (count < 1 || !args[0].isString()) {
    return String::createFromUtf8(runtime, "commit(manifest) takes the manifest's JSON");
  }
  const std::string reason = unsupportedReason();
  if (!reason.empty()) {
    return String::createFromUtf8(runtime, reason);
  }
  std::string error;
  return result(runtime,
                updates::commitStaging(updatesDir(), args[0].getString(runtime).utf8(runtime), appIdentity(), error),
                error);
}

std::shared_ptr<facebook::react::TurboModule> makeUpdatesTurboModule(
    const std::string &name, const std::shared_ptr<facebook::react::CallInvoker> &jsInvoker) {
  if (name != UpdatesModule::kModuleName) {
    return nullptr;
  }
  // Offered on every desktop, even where updates can't run: there, info()
  // says why, which is a better answer to JavaScript than a missing module.
  return std::make_shared<UpdatesModule>(jsInvoker);
}

} // namespace basalt
