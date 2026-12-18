// `NativeModules.BasaltUpdates`, the JavaScript boundary for JavaScript updates.
//
// A TurboModule, like basalt-subprocess: Expo's expo-updates is a mobile module
// with its own native contract that cannot run here, so there is nothing to
// match, and a TurboModule is reachable without Expo installed.
//
// What it does is small on purpose. JavaScript fetches the manifest and the
// files (fetch already works, and the URL logic is easier to read there); this
// writes them into `<data>/updates/next.partial/` and verifies the whole set
// with core's verifier before anything can be promoted -- so JavaScript cannot
// stage an update that doesn't check out, whatever it does.

#pragma once

#include <ReactCommon/CallInvoker.h>
#include <ReactCommon/TurboModule.h>

#include <memory>
#include <string>

namespace basalt {

class UpdatesModule : public facebook::react::TurboModule {
 public:
  static constexpr auto kModuleName = "BasaltUpdates";

  explicit UpdatesModule(std::shared_ptr<facebook::react::CallInvoker> jsInvoker);

 private:
  // {supported, reason?, desktop, url, runtime, packagedAt, running, abandoned}
  static facebook::jsi::Value info(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &module,
                                   const facebook::jsi::Value *args, size_t count);
  // Each answers null on success, or why not.
  static facebook::jsi::Value begin(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &module,
                                    const facebook::jsi::Value *args, size_t count);
  static facebook::jsi::Value stage(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &module,
                                    const facebook::jsi::Value *args, size_t count);
  static facebook::jsi::Value commit(facebook::jsi::Runtime &runtime, facebook::react::TurboModule &module,
                                     const facebook::jsi::Value *args, size_t count);
};

// The factory native/CMakeLists.txt registers; core's generated
// packageTurboModule offers it by name.
std::shared_ptr<facebook::react::TurboModule> makeUpdatesTurboModule(
    const std::string &name, const std::shared_ptr<facebook::react::CallInvoker> &jsInvoker);

} // namespace basalt
