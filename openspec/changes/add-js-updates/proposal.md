# JavaScript updates for a packaged app

## Why

Most changes to a Basalt app are JavaScript, yet the only way to get one to the
people running it is a whole new release: package, sign, notarize, and for a
second architecture a second build on another machine. Launchbay's Intel build
alone is twenty minutes, and every one of its last few releases changed nothing
native. An Expo app on a phone has expo-updates for exactly this; expo-updates
cannot run here, because it is native code for iOS and Android and loads its
bundle through their hosts.

The backlog already decided against a cross-platform *auto-update* API (Sparkle,
MSIX and the package manager are three answers, not one). A JavaScript update is
a different and smaller thing: the native code stays exactly what was signed and
installed, and only the bundle it runs changes. That is one answer on every
desktop, because the bundle is chosen in core.

The danger is the same reason it is worth doing: whatever replaces the bundle
runs with everything the app can do, and it lives outside the signed app, so the
operating system's checks (code signing, notarization, SmartScreen) no longer
vouch for it. The host has to vouch for it instead, before running it.

## What Changes

- **A packaged app can run a newer bundle than the one it shipped with.** At
  launch, core prefers an update staged in the app's data directory over the
  bundle in its resources, if, and only if:
  - the update was signed by the key the app was packaged with;
  - it was built for the same native code as this app.
- **A bad update can't brick the app.** An update that doesn't get as far as
  rendering is abandoned on the next launch, and the app goes back to the
  bundle it shipped with.
- **A new `basalt-updates` package** lets the app check its update address for
  a newer bundle, download and verify it, and stage it for the next launch. It
  also reports which bundle is running. Following DECISIONS.md, auto-update is
  its own package; core only knows how to choose and verify a staged bundle.
- **Packaging records two things** in `app.identity.json`: the app's *runtime*
  (a fingerprint of its native code) and, for an app that opts in, its update
  address and public key. Both live inside the signed app, so they're vouched
  for the same way as the rest of it.
- **A `publish-update` command** builds the bundle and its assets the same way
  packaging does. It signs them with the developer's private key and writes an
  update (a signed manifest plus the loose files it lists) into a directory. Hosting is left to the
  app: anything that serves files works, a GitHub release included.
- **macOS first, and the others say why not.** Only macOS has a packaged
  release (`package-macos`, with the bundle inside the app). On Linux and
  Windows the host runs `build/main.jsbundle.js` from the project folder, so
  there is no shipped bundle for an update to replace. There, checking for an
  update fails with that reason. Choosing and verifying is shared core code,
  unit-tested on all three, so a desktop that gains a packaged release gets
  updates without new rules.

## Capabilities

### New Capabilities

- `js-updates`: a packaged app running a newer, signed, compatible JavaScript
  bundle than the one it shipped with, how it gets and stages one, and falling
  back when one fails.

### Modified Capabilities

- `packaging`: packaging records the app's runtime and, for an app that opts
  in, its update address and public key. A new command publishes an update for
  a packaged app.

## Impact

- `packages/basalt-core/native/core/AppPaths.cpp`: `packagedBundlePath()` gains
  the staged-update choice and its verification, used by all three hosts' `main`.
- `packages/basalt-core/cli/packageApp.ts`: the runtime fingerprint and update
  settings in `app.identity.json`, and the new `publish-update` command beside
  the packaging commands.
- **New package** `packages/basalt-updates`: JavaScript API and a small native
  module for staging files, on the capability-package contract.
- **Signature checking:** an Ed25519 verifier vendored into core (a single
  public-domain/CC0 file). No platform crypto, so the three hosts agree.
- **Unaffected:** apps that don't opt in. No update address means no check, and
  the bundle in resources runs as today.
