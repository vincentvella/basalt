# Tasks

## 1. Verifying a signature in core

- [x] 1.1 Vendor Monocypher's Ed25519 check (`crypto_ed25519_check`, with its
      SHA-512) under `native/vendor/monocypher/`, with its licence. Not
      `native/third_party/`, which is where bootstrap puts downloaded
      dependencies. Done when `basalt_core` builds with it on the three hosts'
      CI.
- [x] 1.2 `core/UpdateManifest.{h,cpp}`: parse a manifest, build the signed
      message from its fields, check the signature against a public key, and
      check each file's size and SHA-512. Done when
      `tests/test_update_manifest.cpp` passes:
      - a manifest signed by the right key passes;
      - another key fails;
      - an altered field fails;
      - an altered file fails;
      - a missing file fails;
      - a path that leaves the update directory (`..`, absolute) fails.
- [x] 1.3 Test vectors: a manifest and key pair produced by the CLI's signer
      (`cli/updateSignature.ts`), checked in as
      `tests/fixtures/updates/UpdateFixtures.h` by `make_fixtures.ts` from fixed
      seeds. The C++ verifier must accept exactly what Node signs. Done when
      1.2's tests use them.

## 2. The runtime fingerprint and opting in (packaging)

- [x] 2.1 `runtimeFingerprint(projectRoot, desktop)` in `cli/`: SHA-256 over
      the desktop, the exact versions of `basalt-core`, the host package and
      each capability package, and the contents of `modules/*/native/**`.
      Done when `scripts/test_cli.js` covers:
      - a JavaScript edit leaves it unchanged;
      - a capability package or local module changes it;
      - the same inputs on another CPU give the same value.
- [x] 2.2 `packageApp.ts` writes these into `app.identity.json`: `runtime`,
      `packagedAt`, and, when `basalt.updates` declares both, `updates.url`
      and `updates.publicKey`. Done when `scripts/test_cli.js` covers:
      - an app with both declared has them;
      - an app with neither has no `updates`;
      - an app with one declared stops packaging and says which is missing.
- [x] 2.3 `readAppIdentity` reads the identity from the resources even when the
      bundle comes from somewhere else. Done when
      `tests/test_app_identity.cpp` covers a bundle path outside the resources.

## 3. Choosing the bundle at launch (core, all three hosts)

- [x] 3.1 `packagedBundlePath()` runs the promote, abandon, verify and run
      steps from design.md against `<data>/updates/`. It returns the bundled
      path when the app has no `updates` in its identity. Done when
      `tests/test_js_updates.cpp` covers each case, using a temporary data
      directory and the fixtures from 1.3:
      - no updates directory;
      - an update that verifies;
      - wrong key;
      - wrong runtime;
      - published before the package;
      - a tampered file;
      - `pending` left from a failed start;
      - a complete `next/`;
      - a partial `next.partial/`, which is ignored.
- [x] 3.2 The first applied mount in `MountingWalk::applyMutations` removes
      `pending`. Done when a test sees `pending` gone after a first mount and
      present when there was none.
- [x] 3.3 End to end on macOS, the one desktop with a packaged release. An app
      packaged with `package-macos` and updates declared, with a verified
      update staged, renders the update's text. With the update's signature
      corrupted, it renders the bundled text and the update is deleted. Done
      when it runs in the macOS integration suite in CI. (Linux and Windows run
      the shared choice in their unit suites; see the spec's refusal
      requirement and 4.3.)

## 4. The `basalt-updates` package

- [x] 4.1 Package skeleton on the capability-package contract
      (`packages/basalt-updates`, `native/CMakeLists.txt`, portable C++ only).
      Done when an app with it installed builds on the three hosts, and core
      still builds without it.
- [x] 4.2 Native module: write a staged file into `next.partial/`, verify the
      whole set with core's verifier, and rename to `next/` only on success.
      It reports what failed. Done when its unit test stages a good set, and
      refuses a set with one wrong byte, leaving no `next/`.
- [x] 4.3 JavaScript API: `checkForUpdate()`, `fetchUpdate()` and
      `currentUpdate()`, typed, with the README showing the one-call-at-launch
      pattern. Done when a test against a local static server covers:
      - newer: staged;
      - the same: nothing downloaded;
      - a short body: refused with the file named;
      - on Linux or Windows: the check fails saying updates need a packaged
        release, and nothing is downloaded.

## 5. Publishing

- [x] 5.1 `update-keys` command: writes an Ed25519 key pair and prints the
      public key and the `app.json` lines to add. Done when
      `scripts/test_cli.js` checks that the printed key verifies a signature
      made with the written private key.
- [x] 5.2 `publish-update --desktop <d> --key <path> --out <dir>`:
      - bundles as packaging does;
      - writes the flat files and `<desktop>-<runtime>.json`;
      - refuses a key that doesn't match the app's declared public key.

      Done when `scripts/test_cli.js` covers that the manifest's runtime equals
      the packaged app's, the signature verifies over the message the host
      rebuilds (core's verifier accepts this signer's output: 1.3's fixture),
      and a mismatched key writes nothing.
- [x] 5.3 Docs: a "JavaScript updates" page under `website/content/docs/`
      covering:
      - opting in;
      - publishing, including hosting on a GitHub release's `latest/download/`;
      - what triggers a native release instead;
      - keeping and rotating the key.

      Plus a DECISIONS.md entry for JS updates versus native auto-update. Done
      when the site builds.

## 6. End to end with a real app

- [ ] 6.1 Opt Launchbay Runner in and make one native release. Then publish a
      JavaScript-only change as an update to a scratch static server. The
      installed Runner shows the change after one relaunch, and a deliberately
      broken update rolls back after one failed launch. Record it in the
      change's notes.
