// What the app calls itself, as the desktop needs to know it.
//
// A host is a generic binary: it is handed a bundle and a module name and has
// no idea what application it is. That is fine for drawing and not fine for
// anything the operating system keys on identity -- a notification's name and
// icon, a taskbar group, a registered URL scheme.
//
// `cli/packageApp.js` writes the answer beside the bundle as `app.identity.json`
// and this reads it. Beside the bundle rather than beside the executable
// because the executable is shared by every app on the machine, and beside it
// rather than passed as an argument because a shortcut the person clicks in a
// month has no environment to carry one.
//
// Everything here degrades rather than fails: an app built by hand, with no
// identity file, gets an empty identity, and each caller decides what that
// means. Windows treats it as "no AppUserModelID, so no toasts", which is the
// same answer it gave before any of this existed.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace basalt {

struct AppIdentity {
  // What a person sees: "The Demo".
  std::string name;
  // Reverse-DNS, and on Windows also the AppUserModelID: "com.example.demo".
  std::string identifier;
  // URL schemes the app claims, without the "://".
  std::vector<std::string> schemes;
  std::string version;
  // The AppRegistry name to start. A development run passes it on the command
  // line; a packaged app launched from Finder has no command line, so the
  // packager records it here. Empty when nothing did.
  std::string module;
  // A fingerprint of the native code this package was built with; a JavaScript
  // update runs only on the runtime it was built for. Empty for an app packaged
  // before updates existed.
  std::string runtime;
  // When the package was made, in milliseconds since the epoch: an update
  // published earlier than this is older than the app and never runs.
  std::int64_t packagedAt = 0;
  // Where the app looks for JavaScript updates, and the Ed25519 public key
  // (base64 of 32 bytes) they must be signed with. Both empty unless the app
  // opted in with `basalt.updates` in app.json.
  std::string updatesUrl;
  std::string updatesPublicKey;

  bool empty() const {
    return identifier.empty();
  }
};

// Reads `app.identity.json` from beside `bundlePath`, with no caching. Returns
// an empty identity when there is none, when it cannot be parsed, or when it
// says nothing useful -- none of which is an error.
//
// Separate from the cached reader below so that it can be tested: the cache is
// process-wide and answers once, which a test cannot work with.
//
// When `bundlePath` is a staged JavaScript update (an `update.json` beside it),
// the identity comes from beside the bundle the app shipped with instead: an
// update carries no identity of its own, so it cannot change the key it is
// checked against. The overload takes that shipped bundle for a test; the other
// asks shippedBundlePath().
AppIdentity readAppIdentity(const std::string &bundlePath);
AppIdentity readAppIdentity(const std::string &bundlePath, const std::string &shippedBundle);

// Reads `app.identity.json` from beside `bundlePath`. Returns an empty identity
// when there is none, which is not an error.
//
// Read once and cached: it is consulted from startup and from the notification
// path, and it cannot change under a running process.
const AppIdentity &appIdentity(const std::string &bundlePath);

// The identity read earlier, or an empty one when nothing has read it yet.
// For the callers that have no bundle path in reach.
const AppIdentity &appIdentity();

// What the main window is called: the app's own name, or `fallback` when it has
// none (a host run by hand, the test harness). An app that never sets a title
// should not ship with this platform's name in its title bar.
std::string titleFor(const AppIdentity &identity, const std::string &fallback);

} // namespace basalt
