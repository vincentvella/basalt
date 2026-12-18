# Design

## Context

- **Where a packaged app's bundle comes from.** It is the `main.jsbundle.js`
  in its resources, found by `packagedBundlePath()` in core
  (`native/core/AppPaths.cpp`). Every host's `main` calls it, so changing what
  it returns changes all three hosts at once.
- **Assets.** Packaging writes the bundle's assets beside it
  (`bundleWithAssets`), and they are resolved relative to the bundle.
- **`app.identity.json`.** It sits beside the bundle and is read through
  `readAppIdentity(bundlePath)`.
- **The app's data directory.** `applicationDataPath()` already gives every
  app one, named after its identifier.
- **The first mount.** It is recorded in `MountingWalk::applyMutations`, the
  one site all three hosts mount through. `BASALT_QUIT_WHEN_SETTLED` already
  relies on it.
- **Auto-update is a package of its own** (DECISIONS.md, the optional
  capabilities list). Core must build and behave without it.

## Goals / Non-Goals

**Goals:**
- An update can never run unless the app's own key signed it and it was built
  for the app's native code. Checked in core, before any of it is evaluated, on
  every launch.
- A broken update costs one failed launch, never a broken app.
- **One update format on any static host.** A GitHub release's `latest/download/`
  address works, since GitHub release assets can't live in folders.

**Non-Goals:**
- Replacing native code, or updating the app while it runs. An update takes
  effect at the next launch.
- **Channels, staged rollouts and rollbacks published by the developer.** An
  app has one address. Publishing an older bundle again as a new update is the
  rollback.
- Hosting or uploading. `publish-update` writes files; the app's release
  process puts them somewhere.
- Expo's `expo-updates`. It stays a mobile module and is unaffected.

## Decisions

### Identity always comes from the resources, never from an update

Core reads the public key, the update address and the runtime fingerprint from
the `app.identity.json` in the app's resources, the one its code signature
covers. It does this even when the bundle comes from an update. An update
carries no identity of its own, so it cannot change the key it is checked
against. `readAppIdentity` stops being "beside whichever bundle runs" and
becomes "beside the bundle the app shipped with".

### The runtime fingerprint is computed from inputs, not from the built binary

The fingerprint is a SHA-256 over:
- the desktop;
- the exact versions of `basalt-core`, the desktop's host package, and every
  capability package compiled in;
- the contents of the app's local native modules (`modules/*/native/**`).

**Alternative rejected:** hashing the built host binary. Builds aren't
reproducible, and the arm64 and x86_64 packages of the same code would differ.
That would need two updates where one bundle serves both, since a desktop's
bundle doesn't depend on the CPU.

`packageApp.ts` and `publish-update` share one function for it, so a package
and its update always agree.

### Ed25519, verified by a vendored verifier in core

The verifier is Monocypher's `crypto_eddsa_check`, a single C file under CC0 or
BSD-2, vendored into core.

**Alternatives rejected:**
- **Platform crypto:** CryptoKit, CNG (whose Ed25519 support depends on the
  Windows version) and OpenSSL or libsodium on Linux. That's three
  implementations that could disagree, against the rule that core decides what
  the hosts would otherwise disagree about.
- **RSA:** larger keys and signatures for no gain.

**Signing** is in the CLI, with Node's built-in `crypto.sign` (Ed25519, no
dependency). `update-keys` writes a key pair. The private key never enters the
app.

### An update is a manifest plus loose files, with no archive

`publish-update` writes `<desktop>-<runtime>.json`, the manifest, and one flat
file per bundle and asset, each named `<id>-<digest-prefix>-<flattened path>`,
so they all sit side by side in one GitHub release.

The manifest lists:
- `id`, `runtime`, `desktop` and `published`;
- for each file: its path in the bundle directory, its URL relative to the
  manifest, its size and its SHA-512 (Monocypher's own hash, so core needs no
  second one);
- `signature`: Ed25519 over a message built from those fields (one line per
  field, then one per file sorted by path), not over the JSON. Node and the
  host's parser would not spell the same JSON the same way. Every value is
  refused if it holds a control character, so no value can forge a line. The
  URL isn't signed: a file is known by its digest, so a URL pointing elsewhere
  can only fail.

The app fetches `<update address>/<desktop>-<runtime>.json`. Scoping the
manifest by runtime means an app never even sees updates for other native code.

Verifying is then one signature and one hash per file. Core never unpacks an
archive, which avoids a parser over untrusted input and a fourth format to
agree on.

**Alternative rejected:** a zip or tar archive. It's simpler to upload, but
core would need an extractor that handles hostile paths (`../`, links), on
every desktop.

### Staging and launch in the data directory

`<data>/updates/` holds three things:
- `next/`: a downloaded, verified update waiting for the next launch;
- `current/`: the update that is running;
- `pending`: a file, present while a launch of `current/` hasn't yet rendered.

At launch, core runs these steps:

1. **Promote:** if `next/` is complete (its manifest is written last), it
   replaces `current/` and `pending` is removed.
2. **Abandon a failed start:** if `pending` exists, the last launch of
   `current/` never rendered. Delete `current/` and run the bundled bundle.
3. **Verify:**
   - the signature, against the key in the resources;
   - `runtime`, against the resources' fingerprint;
   - every file's digest;
   - `published`, which must be later than the package's own packaging time
     (recorded in `app.identity.json`), so an update older than the installed
     app never runs.

   Anything that fails is deleted.
4. **Run:** write `pending` and return `current/main.jsbundle.js`.

The first applied mount removes `pending`. That signal already exists in
`MountingWalk`, so it is one code site for all three hosts.

**Why verify on every launch, not once at download:** anything else that can
write the user's files can rewrite the data directory between launches. The
check costs one hash pass over a few megabytes.

### `basalt-updates` downloads and stages; core verifies again

The package's JavaScript API:
- `checkForUpdate()`: fetches the manifest and compares `published` with the
  running update's, or the package's.
- `fetchUpdate()`: downloads each file into `next.partial/`.
- `currentUpdate()`.

Its native module, which is portable C++ on `std::filesystem` with no per-host
code:
- writes the files;
- verifies them with core's verifier;
- moves the manifest in last, by renaming `next.partial/` to `next/`.

So a half-finished download is never promoted, and JavaScript can't stage
anything that doesn't verify.

Checking is the app's call: nothing happens until it calls `checkForUpdate()`.
Most apps will call it once at launch and `fetchUpdate()` when there's
something. **Alternative rejected:** checking by itself as soon as the package
is installed, which spends a request the app didn't ask for, at a moment it
didn't choose.

## Risks / Trade-offs

- **[Risk]** A leaked private key lets anyone ship code to every installed app.
  → It's the same trust as the Developer ID certificate, and is kept the same
  way. Rotating the key needs a native release (the public key is in the signed
  app). Document both.
- **[Risk]** An update that renders and then breaks isn't caught, since only a
  failure before the first mount rolls back.
  → Accepted for v1. The developer publishes a fixed or earlier bundle as a new
  update. `currentUpdate()` lets an app report which update it's on.
- **[Risk]** Binary `fetch` bodies may be incomplete
  (`fix-response-bodies-and-headers` is in progress).
  → `fetchUpdate()` checks each file's size and digest before staging, so a
  short body fails loudly. If bodies turn out to be unreliable, the native
  module downloads instead.
- **[Risk]** If the fingerprint misses a native input, an incompatible update
  could run.
  → Inputs are versions and file contents, not guesses. The `packaging` spec's
  scenarios (a JavaScript edit keeps it, a native module changes it) are tests.
  A missed input fails as a crash before rendering, which rolls back.
- **[Trade-off]** Launch hashes the update's files: a few milliseconds for a
  few megabytes. It's negligible, and only for apps running an update.

## Migration Plan

Nothing for existing apps: with no `basalt.updates`, packaging writes no
address, and core never reads the updates directory. An app opts in by:

1. running `update-keys` and adding the public key and address to `app.json`;
2. making one native release with them;
3. from then on, publishing JavaScript-only releases with `publish-update`.
