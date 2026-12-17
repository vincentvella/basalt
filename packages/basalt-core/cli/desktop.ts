/**
 * `react-native run-linux`, `run-macos` and `run-windows`, which are one
 * command with three names.
 *
 * Everything a desktop run does is the same on all three: find or build a host
 * binary, work out the module name, make sure a packager is running, write a
 * bundle, launch the host in the foreground and hand back its exit status. What
 * differs is four strings -- the platform, the command name, the binary, and
 * where its native sources are -- so that is what a platform package passes in.
 *
 * The same division as the C++ half, for the same reason. Three copies of this
 * file would be three places for `--mode release` to mean something slightly
 * different, and the first anyone would hear of it is an app that bundles
 * without assets on one desktop.
 *
 * @format
 */


import type {ChildProcess} from 'node:child_process';
import {spawn, spawnSync} from 'node:child_process';
import * as crypto from 'node:crypto';
import * as fs from 'node:fs';
import * as path from 'node:path';

import {bundleWithAssets, writeExpoAppConfig} from './bundleWithAssets';
import {packageApp, readAppConfig} from './packageApp';
import type {PackagePlatform} from './packageApp';
import {copyResources, embedLibraries, notarizeApp, notaryCredentials, signApp} from './releaseMacos';
import {isPortTaken, startMetro} from './metro';
import {HOST_PACKAGES} from './init';

const DEFAULT_PORT = 8081;

/**
 * A target is the whole of what a platform package contributes.
 *
 *   platform     what Metro bundles for, and what Platform.OS will say
 *   command      the CLI command name
 *   binary       the host executable, with the extension the platform uses
 *   nativeDir    that package's native/ directory, for --build
 *   coreDir      basalt-core/native, where bootstrap.sh lives
 *   toolchain    one sentence naming what --build needs installed
 *   generator    optional CMake generator, when the default is wrong
 */

/**
 * What a platform package contributes. The fields are documented above; this
 * is the same list, so that a package leaving one out is a compile error
 * rather than an undefined read a long way from here.
 */
export type Target = {
  platform: PackagePlatform;
  command: string;
  binary: string;
  nativeDir: string;
  coreDir: string;
  toolchain: string;
  label?: string;
  generator?: string;
  /** Extra CMake arguments this platform always needs. */
  configureArgs?: string[];
};

/** What React Native's CLI hands a command. Only the fields this file reads. */
/**
 * Where React Native's C++ is, and how to ask bootstrap for it. A checkout and
 * an installed package are different layouts, and the difference is what
 * bootstrap has to be told.
 */
export type ReactNativeSources = {
  layout: 'checkout' | 'installed';
  bootstrapArg: string;
  rnDir: string;
};

/**
 * CMake arguments, and the one-line notes the run prints to say why each is
 * there -- "capability package, from ...". The notes exist so that a build
 * picking something up from the app's dependencies says so rather than doing
 * it silently.
 */
export type ContributedArgs = {
  args: string[];
  notes: string[];
};

export type CliContext = {
  root: string;
  reactNativePath: string;
};

/** The flags a run command accepts. */
export type RunOptions = {
  mode?: string;
  build?: boolean;
  packager?: boolean;
  port?: number;
  entryFile?: string;
  /** `--module`: the name the app registered with AppRegistry. */
  module?: string;
  /** `--host-binary`: a host to run instead of the one that would be found. */
  hostBinary?: string;
  /** `--bundle`: where the bundle is, or should be written. */
  bundle?: string;
  /** `--jobs`: parallelism for the build. */
  jobs?: number | string;
  generator?: string;
};

export class MissingHost extends Error {}

/**
 * Executable, on a platform that has an opinion about it.
 *
 * `X_OK` is meaningless on Windows -- every readable file answers yes -- so the
 * question there is only whether it is a file. Asking the same question of a
 * Unix binary would call a non-executable one runnable, which is worse than
 * either mistake this avoids.
 */
export function isExecutable(file: string): boolean {
  try {
    if (!fs.statSync(file).isFile()) {
      return false;
    }
    if (process.platform !== 'win32') {
      fs.accessSync(file, fs.constants.X_OK);
    }
    return true;
  } catch {
    return false;
  }
}

/**
 * Where to look for the host, in order of how explicit the answer is.
 *
 * The last entry is the development checkout: when the platform package is
 * being used from inside its own repository, the build tree is four
 * directories up. That is what makes the demo app in examples/ work without
 * configuration.
 */
/** Where `--build` puts a host: optimized for a release, unoptimized to develop with. */
/**
 * The app's JavaScript entry point, from its own `package.json`.
 *
 * `index.js` was assumed, which is right for an app from React Native's
 * template and wrong for every expo-router app: those set
 * `"main": "expo-router/entry"`, and assuming index.js failed the release
 * bundle with "The resource .../index.js was not found" *after* building the
 * whole host. React Native's own CLI reads `main`, so this does too.
 *
 * `main` is a module specifier rather than a path -- `expo-router/entry`
 * resolves into node_modules -- so it is resolved and then made relative to
 * the project, which is the form Metro and the dev-server URL both want.
 * Anything unresolvable falls back to index.js, because a wrong guess here
 * should produce Metro's error about a missing entry file and not one of ours
 * about package.json.
 */
export function appEntryFile(projectRoot: string): string {
  let main: unknown;
  try {
    const manifest = JSON.parse(
      fs.readFileSync(path.join(projectRoot, 'package.json'), 'utf8'),
    );
    main = manifest.main;
  } catch {
    return 'index.js';
  }
  if (typeof main !== 'string' || main === '') {
    return 'index.js';
  }

  // A path, relative or absolute, is already the answer.
  if (main.startsWith('.') || path.isAbsolute(main)) {
    return path.normalize(main);
  }

  try {
    const resolved = fs.realpathSync(require.resolve(main, {paths: [projectRoot]}));
    // Both sides realpath'd before they are compared. require.resolve answers
    // with the real path, and a project root is often not one: /var and /tmp
    // are symlinks on macOS, and pnpm symlinks node_modules everywhere. Taking
    // one relative to the other without this produces `../../../../private/...`
    // rather than `node_modules/expo-router/entry.js`.
    const root = fs.realpathSync(projectRoot);
    const relative = path.relative(root, resolved);
    // An entry outside the project -- a hoisted node_modules in a monorepo --
    // has no relative form worth passing on, so it goes absolute.
    return relative.startsWith('..') ? resolved : relative;
  } catch {
    // A specifier that does not resolve. `main: "index.js"` lands here on an
    // app whose index.js is not a module Node can resolve by that name, and it
    // is also the literal default, so it is returned as written.
    return main;
  }
}

export function hostBuildDir(projectRoot: string, target: Target, optimized: boolean): string {
  return path.join(projectRoot, '.basalt', optimized ? 'build-release' : 'build', target.platform);
}

export function candidates(
  projectRoot: string,
  options: RunOptions,
  target: Target,
  {optimized = false}: {optimized?: boolean} = {},
): string[] {
  const found: string[] = [];

  if (options.hostBinary) {
    found.push(path.resolve(projectRoot, options.hostBinary));
  }
  if (process.env.BASALT_HOST) {
    found.push(path.resolve(process.env.BASALT_HOST));
  }
  // A release looks for the optimized host first; see buildHost.
  if (optimized) {
    found.push(path.join(hostBuildDir(projectRoot, target, true), target.binary));
  }
  // Where `--build` puts one, per target; see buildHost.
  found.push(path.join(projectRoot, '.basalt', 'build', target.platform, target.binary));
  // And where it used to, before the directory was split by target. Kept so
  // that a checkout built before that change still runs without rebuilding.
  found.push(path.join(projectRoot, '.basalt', 'build', target.binary));
  found.push(path.join(projectRoot, target.platform, 'build', target.binary));
  found.push(path.join(projectRoot, 'build', target.binary));
  found.push(path.join(target.nativeDir, '..', '..', '..', 'build', target.binary));

  return found.map(entry => path.normalize(entry));
}

export function resolveHost(
  projectRoot: string,
  options: RunOptions,
  target: Target,
  {optimized = false}: {optimized?: boolean} = {},
): string {
  const looked = candidates(projectRoot, options, target, {optimized});
  const found = looked.find(isExecutable);
  if (found) {
    return found;
  }

  throw new MissingHost(
    `could not find ${target.binary}.\n\n` +
      'Looked in:\n' +
      looked.map(entry => `  ${entry}`).join('\n') +
      '\n\n' +
      'Build one with:\n\n' +
      `  react-native ${target.command} --build\n\n` +
      `That needs cmake, ninja, and ${target.toolchain}. ` +
      'Or build it\nyourself and point at it with --host-binary <path> or BASALT_HOST.',
  );
}

function run(
  command: string,
  args: string[],
  options: {cwd?: string; env?: NodeJS.ProcessEnv},
  toolchain: string,
): void {
  const result = spawnSync(command, args, {stdio: 'inherit', ...options});
  if (result.error) {
    if ((result.error as NodeJS.ErrnoException).code === 'ENOENT') {
      throw new Error(
        `${command} is not installed. Building the host needs cmake, ninja, and ${toolchain}.`,
      );
    }
    throw result.error;
  }
  if (result.status !== 0) {
    throw new Error(`${command} ${args[0] ?? ''} failed`);
  }
}

/**
 * The React Native to build against, in either of the two shapes bootstrap
 * accepts.
 *
 * A checkout, where bootstrap is handed the monorepo root and CMake the
 * packages/react-native beneath it; or an installed package, where both are
 * handed the package itself. The second is what every app has. React Native's
 * npm package ships everything the host compiles against except
 * ReactCxxPlatform, and bootstrap fetches that at the app's exact version --
 * see docs/PORTING.md.
 *
 * This used to refuse an installed package outright, saying the npm package
 * lacked the C++, long after bootstrap and CMake had learned to build from one.
 * The command was the only part that had not.
 */
export function reactNativeSources(reactNativePath: string): ReactNativeSources {
  const root = monorepoRoot(reactNativePath);
  if (root != null) {
    return {
      layout: 'checkout',
      bootstrapArg: root,
      rnDir: path.join(root, 'packages', 'react-native'),
    };
  }

  let real = reactNativePath;
  try {
    real = fs.realpathSync(reactNativePath);
  } catch {
    // Keep the original; the check below reports it.
  }
  if (!fs.existsSync(path.join(real, 'ReactCommon'))) {
    throw new Error(
      `react-native resolves to ${reactNativePath}, which has no ReactCommon: it is ` +
        'neither a React Native checkout nor an installed react-native package.',
    );
  }
  return {layout: 'installed', bootstrapArg: real, rnDir: real};
}

/**
 * A package's directory, found the way Node finds one: node_modules/<name> in
 * `from` or in any directory above it.
 *
 * Walked by hand rather than through require.resolve, because resolving
 * `<name>/package.json` throws for any package whose `exports` does not list
 * it, and the only question here is where the package is on disk.
 */
function findPackage(name: string, from: string): string | null {
  let dir = path.resolve(from);
  for (;;) {
    const candidate = path.join(dir, 'node_modules', name);
    if (fs.existsSync(path.join(candidate, 'package.json'))) {
      return candidate;
    }
    const parent = path.dirname(dir);
    if (parent === dir) {
      return null;
    }
    dir = parent;
  }
}

/**
 * The major version an installed package declares, or null when it does not say
 * one a number can be read out of.
 *
 * Only the major, because that is the granularity of the questions asked of it:
 * a C++ API that moved between 2.x and 3.x is a major's worth of difference by
 * definition, and a platform asking about a minor would be pinning the app's
 * choice of graphics library to a patch release.
 */
function packageMajor(dir: string): number | null {
  let declared;
  try {
    declared = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
  } catch {
    return null;
  }
  const major = Number.parseInt(String(declared?.version ?? ''), 10);
  return Number.isNaN(major) ? null : major;
}

/**
 * The optional native halves an app brings with it, as CMake definitions.
 *
 * Expo's runtime, worklets and Reanimated each compile from the app's own copy
 * of the package (cmake/Expo.cmake and its siblings), and each is off unless
 * named. `--build` never named them, so the host it built for an Expo app had
 * no Expo runtime and the app failed at its first Expo import. Now whatever the
 * app has installed is what gets built.
 *
 * expo-modules-core is looked for beside `expo` as well, since it is `expo`'s
 * dependency rather than the app's, and a package manager that does not hoist
 * leaves it there. Reanimated without worklets is skipped with a note rather
 * than failing the configure: Reanimated 4 is built on worklets and
 * Reanimated.cmake requires both.
 */
/**
 * Capability packages: anything installed that declares native code of its own.
 *
 * A package says so in its own manifest -- `"basalt": {"native": "..."}` -- and
 * the build reads that rather than this file knowing its name. Which is the
 * difference between this and the three special cases below: Expo, worklets and
 * Reanimated are third-party packages that will never carry the key, so they
 * stay hardcoded; anything shipped for this platform does not have to be.
 *
 * Scanned from the app's own dependencies rather than the whole of
 * node_modules: a transitive dependency contributing C++ to the host binary
 * without the app asking is not a thing to make easy.
 */
export function capabilityPackages(projectRoot: string): string[] {
  const manifestPath = path.join(projectRoot, 'package.json');
  if (!fs.existsSync(manifestPath)) {
    return [];
  }
  let manifest;
  try {
    manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
  } catch {
    return [];
  }
  const names = [
    ...Object.keys(manifest.dependencies ?? {}),
    ...Object.keys(manifest.devDependencies ?? {}),
  ];
  const found = [];
  for (const name of names) {
    const dir = findPackage(name, projectRoot);
    if (dir == null) {
      continue;
    }
    let declared;
    try {
      declared = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
    } catch {
      continue;
    }
    const native = declared?.basalt?.native;
    if (typeof native !== 'string') {
      continue;
    }
    if (!fs.existsSync(path.join(dir, native))) {
      throw new Error(
        `${name} declares "basalt.native": ${JSON.stringify(native)} and that file ` +
          `does not exist. A package that says it has native code and does not is a ` +
          `host built without it, which fails later and further away.`,
      );
    }
    found.push(dir);
  }
  return found;
}

/**
 * React Native's codegen, run over the app's own dependencies.
 *
 * A third-party native module ships a TypeScript spec and a `codegenConfig`
 * in its manifest, and every platform generates its native interface from
 * that rather than hand-writing one. Bootstrap already runs codegen for React
 * Native's own specs, because 24 targets need `react_codegen_rncore`; nothing
 * ran it for the app, so a module in `node_modules` had a spec nobody
 * generated and a desktop implementation had nothing to derive from. That was
 * the whole of what stood between this platform and any module with a
 * `codegenConfig`, and `docs/backlog/ecosystem.md` called it the largest
 * unknown in the project.
 *
 * It is one command. React Native's own script takes the app as its project
 * and finds every dependency that declares a spec:
 *
 *     Searching for codegen-enabled libraries in the project dependencies.
 *     Found @react-native-async-storage/async-storage
 *     Processing AsyncStorageSpec
 *
 * `-t android` because the generated C++ is the same for every platform that
 * is not Apple: the per-platform part is the Java or Objective-C glue beside
 * it, and the file this build wants is `<Spec>JSI.h`, a header-only CRTP base
 * class over `ReactCommon/TurboModule.h` and `react/bridging/Bridging.h`.
 * Nothing in the generated tree is compiled: `<Spec>-generated.cpp` is JNI
 * glue and would not compile here, which is why this returns an include
 * directory and not a source list.
 *
 * Returns the directory to put on the include path, or null when the app has
 * no module with a spec, which is most apps and costs them nothing.
 */
export function appCodegen(
  projectRoot: string,
  rnDir: string,
  workDir: string,
  env: NodeJS.ProcessEnv,
): string | null {
  const script = path.join(rnDir, 'scripts', 'generate-codegen-artifacts.js');
  if (!fs.existsSync(script)) {
    return null;
  }
  if (!packagesWithSpecs(projectRoot).length) {
    return null;
  }

  const out = path.join(workDir, 'codegen-app');
  fs.mkdirSync(out, {recursive: true});
  const result = spawnSync(
    process.execPath,
    [script, '-p', projectRoot, '-t', 'android', '-o', out],
    {cwd: projectRoot, env, encoding: 'utf8'},
  );

  // Judged by what it produced rather than by its exit status, the way
  // bootstrap.sh judges the same script: it has been known to write every
  // artifact, print Done, and exit non-zero over an output directory it never
  // used.
  const generated = path.join(out, 'android', 'app', 'build', 'generated', 'source', 'codegen', 'jni');
  if (!fs.existsSync(path.join(generated, 'react'))) {
    const said = `${result.stdout ?? ''}${result.stderr ?? ''}`.trim();
    throw new Error(
      `codegen produced nothing for the app's modules, in ${out}.\n` +
        (said === '' ? '' : `${said}\n`),
    );
  }
  return generated;
}

/**
 * The app's dependencies that ship a codegen spec.
 *
 * Only to decide whether running codegen is worth the seconds: the script
 * finds them itself, and this does not have to agree with it about anything
 * except emptiness.
 */
export function packagesWithSpecs(projectRoot: string): string[] {
  const manifestPath = path.join(projectRoot, 'package.json');
  if (!fs.existsSync(manifestPath)) {
    return [];
  }
  let manifest;
  try {
    manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
  } catch {
    return [];
  }
  const names = [
    ...Object.keys(manifest.dependencies ?? {}),
    ...Object.keys(manifest.devDependencies ?? {}),
  ];
  const found = [];
  for (const name of names) {
    const dir = findPackage(name, projectRoot);
    if (dir == null) {
      continue;
    }
    try {
      const declared = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
      if (declared?.codegenConfig?.name != null) {
        found.push(name);
      }
    } catch {
      // A dependency with an unreadable manifest is not this function's
      // problem: the build will fail on it somewhere that can say why.
    }
  }
  return found;
}

/**
 * The app's own native modules: `<projectRoot>/modules/*` with a
 * `native/CMakeLists.txt` in it.
 *
 * Expo's autolinking looks in exactly this directory for an app's local modules
 * -- `expo-module.config.json` there is how `requireNativeModule('KinoProcess')`
 * finds native code that was never published -- and an app that has written an
 * iOS half and an Android half of one has nowhere to put the desktop half. A
 * package would be the alternative, and publishing a package to yourself, so
 * that one binary can compile a file already sitting in the repo, is not a
 * reasonable thing to ask.
 *
 * **Presence is the declaration**, unlike a capability package, which says so in
 * its manifest. A local module has no manifest to say it in: `create-expo-module
 * --local` writes a config, an index and a platform directory, and no
 * package.json. So the desktop half is declared the way the Apple half is --
 * by being there -- and `native/CMakeLists.txt` is the name, because that is
 * already what a host's package loop looks for.
 *
 * The rule capabilityPackages exists to keep is kept here for free: this is the
 * app's own source tree, so nothing gets compiled into the binary that the app
 * did not write.
 */
export function localNativeModules(projectRoot: string): string[] {
  const modulesDir = path.join(projectRoot, 'modules');
  let entries;
  try {
    entries = fs.readdirSync(modulesDir, {withFileTypes: true});
  } catch {
    // No modules directory, which is every app that has not made one.
    return [];
  }
  const found = [];
  for (const entry of entries.sort((a, b) => a.name.localeCompare(b.name))) {
    if (!entry.isDirectory() && !entry.isSymbolicLink()) {
      continue;
    }
    const dir = path.join(modulesDir, entry.name);
    if (fs.existsSync(path.join(dir, 'native', 'CMakeLists.txt'))) {
      found.push(dir);
    }
  }
  return found;
}

/**
 * A fingerprint of the native code a host is built from, for `platform`.
 *
 * A JavaScript update runs only on the runtime it was built for, so this has to
 * change whenever the host binary would and stay put when only JavaScript does.
 * It is computed from the build's inputs rather than the built binary, which
 * isn't reproducible and differs between arm64 and x86_64 for the same code --
 * where one desktop's bundle serves both. The inputs are what optionalNativeModules
 * and the build compile in: React Native, basalt-core and the desktop's host
 * package, Expo's module core, worklets, Reanimated, Skia, every capability
 * package and codegen'd module, by exact version, and the source of the app's
 * own `modules/<name>/native/`, by content.
 */
export function runtimeFingerprint(projectRoot: string, platform: PackagePlatform): string {
  const lines = ['basalt-runtime 1', `desktop ${platform}`];
  const versionOf = (dir: string): string => {
    try {
      const manifest = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
      return `${manifest.name ?? path.basename(dir)}@${manifest.version ?? '?'}`;
    } catch {
      return `${path.basename(dir)}@?`;
    }
  };
  const named = [
    'react-native',
    'basalt-core',
    HOST_PACKAGES[platform],
    'expo-modules-core',
    'react-native-worklets',
    'react-native-reanimated',
    '@shopify/react-native-skia',
  ];
  for (const name of named) {
    let dir = name == null ? null : findPackage(name, projectRoot);
    if (dir == null && name === 'expo-modules-core') {
      const expo = findPackage('expo', projectRoot);
      dir = expo == null ? null : findPackage('expo-modules-core', expo);
    }
    if (dir != null) {
      lines.push(`package ${versionOf(dir)}`);
    }
  }
  for (const dir of capabilityPackages(projectRoot)) {
    lines.push(`package ${versionOf(dir)}`);
  }
  for (const name of packagesWithSpecs(projectRoot)) {
    const dir = findPackage(name, projectRoot);
    lines.push(`package ${dir == null ? `${name}@?` : versionOf(dir)}`);
  }
  for (const dir of localNativeModules(projectRoot)) {
    lines.push(`module ${path.basename(dir)} ${hashTree(path.join(dir, 'native'))}`);
  }
  const unique = [...new Set(lines.slice(2))].sort();
  return crypto
    .createHash('sha256')
    .update([...lines.slice(0, 2), ...unique].join('\n'))
    .digest('hex')
    .slice(0, 32);
}

/** SHA-256 over every file under `dir`, by relative path and content, in a fixed order. */
function hashTree(dir: string): string {
  const hash = crypto.createHash('sha256');
  const walk = (current: string): void => {
    const entries = fs.readdirSync(current, {withFileTypes: true}).sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
    for (const entry of entries) {
      const full = path.join(current, entry.name);
      if (entry.isDirectory()) {
        walk(full);
      } else if (entry.isFile()) {
        hash.update(`${path.relative(dir, full).split(path.sep).join('/')}\0`);
        hash.update(fs.readFileSync(full));
        hash.update('\0');
      }
    }
  };
  walk(dir);
  return hash.digest('hex');
}

/**
 * The app's own modules that have a half for somewhere else and none for here.
 *
 * `localNativeModules` skips these, correctly: a module with no
 * `native/CMakeLists.txt` contributes nothing and must not break the build.
 * But skipping silently is how the gap is found at the worst moment. kino's
 * `kino-process` has a Swift module and no desktop half, and what that looks
 * like from inside the app is `Cannot find native module 'KinoProcess'`,
 * thrown out of `requireNativeModule` on a line that names the module and not
 * the reason -- after a forty-minute build, at the first render.
 *
 * So the configure says it. Named by what is there rather than by what is
 * missing: an `expo-module.config.json` is the thing that makes a directory an
 * Expo local module at all, and a platform directory beside it is the evidence
 * that somebody wrote a half. A directory under `modules/` with neither is not
 * a module anybody forgot to finish.
 *
 * Not an error. An app may have a module it only ever uses on iOS, and an app
 * may route around a missing half in JavaScript -- kino does exactly that,
 * falling back to basalt-subprocess -- so this is a note and the build goes on.
 */
export function localModulesMissingDesktop(projectRoot: string): string[] {
  const modulesDir = path.join(projectRoot, 'modules');
  let entries;
  try {
    entries = fs.readdirSync(modulesDir, {withFileTypes: true});
  } catch {
    return [];
  }
  const missing = [];
  for (const entry of entries.sort((a, b) => a.name.localeCompare(b.name))) {
    if (!entry.isDirectory() && !entry.isSymbolicLink()) {
      continue;
    }
    const dir = path.join(modulesDir, entry.name);
    if (!fs.existsSync(path.join(dir, 'expo-module.config.json'))) {
      continue;
    }
    if (fs.existsSync(path.join(dir, 'native', 'CMakeLists.txt'))) {
      continue;
    }
    // The names Expo's own template uses for a platform half.
    const halves = ['apple', 'ios', 'android'].filter(half =>
      fs.existsSync(path.join(dir, half)),
    );
    if (halves.length > 0) {
      missing.push(`${entry.name} (${halves.join(', ')})`);
    }
  }
  return missing;
}

export function optionalNativeModules(
  projectRoot: string,
  platform: PackagePlatform,
): ContributedArgs {
  const args = [];
  const notes = [];
  // Forward slashes: CMake reads a backslash in a -D value as an escape.
  const define = (name: string, dir: string): number =>
    args.push(`-D${name}=${dir.split(path.sep).join('/')}`);

  const expo = findPackage('expo', projectRoot);
  const expoCore =
    findPackage('expo-modules-core', projectRoot) ??
    (expo != null ? findPackage('expo-modules-core', expo) : null);
  if (expoCore != null) {
    define('BASALT_EXPO_MODULES_CORE', expoCore);
    notes.push(`Expo's runtime, from ${expoCore}`);
  }

  const worklets = findPackage('react-native-worklets', projectRoot);
  if (worklets != null) {
    define('BASALT_WORKLETS', worklets);
    notes.push(`worklets, from ${worklets}`);
  }

  // Skia, if the archives for this target are there and the major is one this
  // platform's host half can build.
  //
  // A question about the *archives*, not the platform. macOS has published
  // ones; Linux and Windows have whatever scripts/build_skia_linux.sh and its
  // Windows counterpart put in the package, laid out the way the package lays
  // out Android's. Asking the filesystem is what lets a host that built them
  // use them, and still says the useful thing to one that has not.
  //
  // It replaced a platform gate, which is worth remembering for the shape of
  // the bug rather than the bug. That gate first asked `process.platform`,
  // which is the machine doing the building and not the thing being built, so
  // a GTK or Win32 build started from a Mac was handed Apple's archives and
  // said nothing. Fixing it to ask about the target was right and was still
  // only right until somebody built Skia for the other two, at which point
  // "which platform is this" had become the wrong question entirely and
  // "what is on disk" was the one underneath it all along.
  //
  // The note matters as much as the define. A missing native module is not
  // missing quietly here: the package reaches for
  // TurboModuleRegistry.getEnforcing in its own JavaScript, so an app that
  // merely imports it does not start, and that exception carries nothing about
  // the build decision behind it. This is the only place it can be explained.
  //
  // ## Two names and two major versions, which are different questions
  //
  // The library moved house: `react-native-skia`, unscoped, is the same project
  // under its maintainer's own name, and `@shopify/react-native-skia` is the
  // 2.x line it left behind. The unscoped one publishes both -- a `release-2.x`
  // tag at 2.15.1 and a `latest` of 3.x -- so the name does not tell you the
  // major and the major is what decides whether this platform can build it.
  //
  // 3.x replaced Ganesh with Skia Graphite over Dawn. That is not a flag: the
  // six Apple sources cmake/Skia.cmake borrows are deleted in it, and the
  // replacement takes a `CAMetalLayer` or an `ANativeWindow` and nothing else.
  // So a 3.x install is found, named, and declined here, which is the whole
  // reason this reads the version at all -- handing a 3.x path to Skia.cmake
  // fails on a missing MetalContext.mm, which reads like a broken install.
  const skia =
    findPackage('react-native-skia', projectRoot) ??
    findPackage('@shopify/react-native-skia', projectRoot);
  const skiaMajor = skia == null ? null : packageMajor(skia);
  const skiaArchive: Record<string, string> = {
    macos: path.join('libs', 'macos', 'libskia.xcframework'),
    windows: path.join('libs', 'windows', 'x86_64', 'skia.lib'),
    // Per architecture, because an ELF archive is. The build machine's
    // architecture is the right one to ask about here and nowhere else in
    // this function: a Linux host is built natively, so the machine doing
    // the building is the machine that will run it.
    linux: path.join(
      'libs',
      'linux',
      process.arch === 'arm64' ? 'aarch64' : 'x86_64',
      'libskia.a',
    ),
  };
  const archive = skia != null ? path.join(skia, skiaArchive[platform] ?? '') : null;
  // basalt-skia is the Graphite half this note used to say did not exist.
  // With it installed, declining here is the correct outcome rather than a
  // loss -- exactly one Skia is ever compiled into the host, and on a 3.x
  // install it is that package's -- and the old wording sent a reader who had
  // done everything right to downgrade. An app running kino's first Windows
  // build read it and believed it.
  const graphite = findPackage('basalt-skia', projectRoot);
  if (skia != null && skiaMajor != null && skiaMajor >= 3 && graphite != null) {
    notes.push(
      `Skia ${skiaMajor}.x (${skia}), through basalt-skia rather than this half: ` +
        '3.x is Graphite over Dawn and this one is Ganesh. Nothing is missing -- ' +
        'two of them would be two RNSkiaModules.',
    );
  } else if (skia != null && skiaMajor != null && skiaMajor >= 3) {
    notes.push(
      `not building Skia (${skia}, ${skiaMajor}.x): this platform's half is ` +
        'Ganesh, and 3.x is Graphite over Dawn -- MetalContext, MetalWindowContext, ' +
        'RNSkMetalCanvasProvider, RNSkAppleView, RNSkAppleVideo and ' +
        'SkiaCVPixelBufferUtils are all deleted in it, and RNSkWindowSurface ' +
        'replaces them over a CAMetalLayer. Install basalt-skia, which carries ' +
        'the Graphite half, or the 2.x line (`react-native-skia@release-2.x`, or ' +
        '`@shopify/react-native-skia`) for this one. As it stands this host will ' +
        'have no RNSkiaModule, and importing the package at all -- not rendering ' +
        "with it, importing it -- ends the app at getEnforcing('RNSkiaModule').",
    );
  } else if (skia != null && archive != null && fs.existsSync(archive)) {
    define('BASALT_SKIA', skia);
    notes.push(`Skia, from ${skia}`);
  } else if (skia != null) {
    const how =
      platform === 'macos'
        ? 'Run the app\'s pod install, or `yarn install-skia` inside the package.'
        : `Nobody publishes any for ${platform}: the package ships Apple and ` +
          'Android archives and nothing else. scripts/build_skia_linux.sh builds ' +
          'them, and puts them where this looked.';
    notes.push(
      `not building Skia (${skia}): no archives at ` +
        `${archive}. ${how} This host will have no RNSkiaModule, and importing ` +
        'the package at all -- not rendering with it, importing it -- ends the ' +
        "app at getEnforcing('RNSkiaModule'). Import it behind a check if this " +
        'target matters.',
    );
  }

  const reanimated = findPackage('react-native-reanimated', projectRoot);
  if (reanimated != null && worklets != null) {
    define('BASALT_REANIMATED', reanimated);
    notes.push(`Reanimated, from ${reanimated}`);
  } else if (reanimated != null) {
    notes.push(
      `not building react-native-reanimated (${reanimated}): it needs ` +
        'react-native-worklets, which is not installed',
    );
  }

  // And anything that declares native code: a dependency that says so in its own
  // manifest, and a module the app wrote under `modules/`. One -D holding a list,
  // because CMake reads a semicolon-separated value as a list and the root
  // CMakeLists iterates it.
  // And anything the app wrote itself under `modules/`, which is where Expo's
  // autolinking looks for an app's own native modules.
  const packages = [...capabilityPackages(projectRoot), ...localNativeModules(projectRoot)];
  if (packages.length > 0) {
    const dirs = packages.map(dir => dir.split(path.sep).join('/'));
    args.push(`-DBASALT_PACKAGES=${dirs.join(';')}`);
    for (const dir of packages) {
      notes.push(`capability package, from ${dir}`);
    }
  }

  const unfinished = localModulesMissingDesktop(projectRoot);
  if (unfinished.length > 0) {
    notes.push(
      `${unfinished.length === 1 ? 'a local module has' : 'local modules have'} ` +
        `no desktop half: ${unfinished.join(', ')}. Each is an Expo module with a ` +
        'platform directory and no `native/CMakeLists.txt`, so nothing here ' +
        'compiles it and `requireNativeModule` will not find it -- which an app ' +
        'sees as "Cannot find native module", naming the module and not this. ' +
        'Write the desktop half beside the others, or reach it another way: an ' +
        "app that does neither is one render away from that error.",
    );
  }

  return {args, notes};
}

/**
 * What the configure step has to name rather than leave to CMake's defaults.
 *
 * **The compiler.** React Native's C++ is built -Wall -Werror -Wpedantic and is
 * warning-clean only under clang, which is why bootstrap's own configure line,
 * CI and CONTRIBUTING.md all name it. Left alone, CMake picks the system default --
 * g++ on Ubuntu, cl on Windows -- and `--build` left it alone: a fresh Expo
 * app's first build on Ubuntu 24.04 compiled Hermes (bootstrap names clang)
 * and then stopped in ReactCommon on GCC's class-memaccess and pedantic
 * __int128 errors. CC and CXX still win, as they would for a plain cmake.
 *
 * **On Windows, two more.** CMAKE_BUILD_TYPE, because unset MSVC picks the debug
 * runtime and vcpkg follows it, while Hermes was built Release, and lld-link's
 * complaint about _ITERATOR_DEBUG_LEVEL names neither. And vcpkg's toolchain
 * file, found the way bootstrap.sh finds vcpkg: by a header it cannot do
 * without, not by VCPKG_ROOT, which vcvars64.bat points at an empty copy.
 */
export function compilerArgs(
  platform: string,
  env: NodeJS.ProcessEnv = process.env,
): string[] {
  const args: string[] = [];
  const named = Boolean(env.CC || env.CXX);

  if (platform !== 'windows') {
    if (!named) {
      args.push('-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++');
    }
    return args;
  }

  if (!named) {
    args.push('-DCMAKE_C_COMPILER=clang-cl', '-DCMAKE_CXX_COMPILER=clang-cl');
  }
  // And the linker by name, which naming the compiler does not settle.
  //
  // CMake picks a linker by searching PATH, and a machine with MSYS2, MinGW or
  // Git's own toolchain installed has a GNU `ld` on it -- which it will
  // happily choose for a clang-cl build and then fail on the first MSVC flag
  // it is handed:
  //
  //     ld.exe: cannot find /nologo: No such file or directory
  //
  // A confusing error, because nothing is wrong with the project and the
  // compiler it names is correct. lld-link ships beside clang-cl in the same
  // Visual Studio component, so if one was found the other is there too.
  if (!env.LD) {
    args.push('-DCMAKE_LINKER=lld-link');
  }
  args.push('-DCMAKE_BUILD_TYPE=RelWithDebInfo');

  const home = env.USERPROFILE || env.HOME || '';
  const roots = [
    env.VCPKG_ROOT,
    home && path.join(home, 'Tools', 'vcpkg'),
    home && path.join(home, 'vcpkg'),
    'C:/vcpkg',
  ].filter((root): root is string => typeof root === 'string' && root.length > 0);
  for (const root of roots) {
    const toolchain = path.join(root, 'scripts', 'buildsystems', 'vcpkg.cmake');
    const glog = path.join(root, 'installed', 'x64-windows', 'include', 'glog', 'logging.h');
    if (fs.existsSync(toolchain) && fs.existsSync(glog)) {
      args.push(`-DCMAKE_TOOLCHAIN_FILE=${toolchain.split(path.sep).join('/')}`);
      break;
    }
  }
  return args;
}

/**
 * Git Bash, found rather than assumed.
 *
 * bootstrap.sh runs under Git Bash on Windows, and `bash` by name is not it on
 * any machine with WSL: System32\bash.exe and WindowsApps\bash.exe both come
 * first on PATH, and both launch Linux. Run there, bootstrap sees a Linux host
 * and a Windows checkout and fails in ways that name neither.
 *
 * So: BASALT_BASH if set; else the bash.exe beside whichever git.exe is on PATH
 * (Git for Windows puts git.exe in <Git>\cmd and bash.exe in <Git>\bin); else
 * the standard install locations. Anything under System32 or WindowsApps is
 * refused wherever it came from.
 */
export function findGitBash(env: NodeJS.ProcessEnv = process.env): string | null {
  // Either separator: a path handed in through BASALT_BASH or PATH may use
  // forward slashes, and the tests run this on Linux too.
  const isLauncher = (candidate: string): boolean =>
    /[\\/](system32|windowsapps)[\\/]/i.test(candidate);
  const usable = (candidate: string | undefined): boolean =>
    candidate != null && !isLauncher(candidate) && fs.existsSync(candidate);

  if (env.BASALT_BASH) {
    return usable(env.BASALT_BASH) ? env.BASALT_BASH : null;
  }

  const found = [];
  for (const dir of (env.PATH || env.Path || '').split(';').filter(Boolean)) {
    if (fs.existsSync(path.join(dir, 'git.exe'))) {
      // <Git>\cmd\git.exe, or <Git>\mingw64\bin\git.exe.
      found.push(path.join(dir, '..', 'bin', 'bash.exe'));
      found.push(path.join(dir, '..', '..', 'bin', 'bash.exe'));
    }
  }
  for (const root of [env.ProgramW6432, env.ProgramFiles, env.LOCALAPPDATA && path.join(env.LOCALAPPDATA, 'Programs')]) {
    if (root) {
      found.push(path.join(root, 'Git', 'bin', 'bash.exe'));
    }
  }
  return found.map(candidate => path.normalize(candidate)).find(usable) ?? null;
}

/**
 * The environment `set` prints, as an object. Only lines of the form NAME=value;
 * cmd prints nothing else there, but a banner from a profile script might.
 */
export function parseSetOutput(output: string): Record<string, string> {
  const env: Record<string, string> = {};
  for (const line of output.split(/\r?\n/)) {
    const match = /^([^=\s][^=]*)=(.*)$/.exec(line);
    if (match) {
      env[match[1] as string] = match[2] as string;
    }
  }
  return env;
}

/**
 * The MSVC environment, loaded the way a Developer Command Prompt loads it.
 *
 * clang-cl needs the Windows SDK's headers and libraries, and only
 * vcvars64.bat puts them on INCLUDE and LIB; the Visual Studio CMake component
 * it also puts on PATH brings cmake and ninja. Without this, `--build` worked
 * only from a shell somebody had already prepared, and preparing one from
 * PowerShell meant a wrapper script -- which is how an example app came to
 * forward its arguments into npm's npx.ps1 with @args, and lose every one of
 * them.
 *
 * Skipped when the shell already has it (VCToolsInstallDir is vcvars' own
 * marker). VCPKG_ROOT is left as it was: vcvars points it at the copy bundled
 * with Visual Studio, which has nothing installed in it.
 */
export function msvcEnvironment(env: NodeJS.ProcessEnv = process.env): NodeJS.ProcessEnv {
  if (env.VCToolsInstallDir) {
    return env;
  }
  const programFilesX86 = env['ProgramFiles(x86)'] || 'C:\\Program Files (x86)';
  const vswhere = path.join(programFilesX86, 'Microsoft Visual Studio', 'Installer', 'vswhere.exe');
  if (!fs.existsSync(vswhere)) {
    throw new Error(
      'no Visual Studio found (vswhere.exe is missing). Building the host on Windows needs ' +
        'the Visual Studio Build Tools with the C++ workload and clang-cl.',
    );
  }
  const where = spawnSync(
    vswhere,
    ['-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Llvm.Clang', '-property', 'installationPath'],
    {encoding: 'utf8'},
  );
  const installation = (where.stdout || '').trim().split(/\r?\n/)[0];
  if (!installation) {
    throw new Error(
      'no Visual Studio with clang-cl found. Add "C++ Clang Compiler for Windows" to the ' +
        'Build Tools installation.',
    );
  }
  const vcvars = path.join(installation, 'VC', 'Auxiliary', 'Build', 'vcvars64.bat');
  // Quoted twice over. With /s, cmd strips the first and last quote from what
  // follows /c and runs the rest, so a single pair around the path -- which has
  // spaces in it, under Program Files (x86) -- loses both of its quotes and
  // runs `C:\Program`. The outer pair is the one cmd removes.
  const loaded = spawnSync('cmd.exe', ['/d', '/s', '/c', `""${vcvars}" >nul 2>&1 && set"`], {
    encoding: 'utf8',
    env,
    windowsVerbatimArguments: true,
  });
  if (loaded.status !== 0) {
    throw new Error(`${vcvars} failed`);
  }
  const merged = {...env, ...parseSetOutput(loaded.stdout || '')};
  if (env.VCPKG_ROOT === undefined) {
    delete merged.VCPKG_ROOT;
  } else {
    merged.VCPKG_ROOT = env.VCPKG_ROOT;
  }
  return merged;
}

/**
 * The React Native monorepo root, when `reactNativePath` is inside a checkout.
 *
 * `reactNativePath` is the package directory, two levels below the root in a
 * checkout. An installed react-native has no monorepo above it, and this
 * returns null for one; reactNativeSources above decides what to do then.
 */
export function monorepoRoot(reactNativePath: string): string | null {
  // Through the symlink first. A workspace, a pnpm store and `npm link` all
  // put a link in node_modules, and walking up from the link lands in the app
  // rather than in the checkout it points at.
  let real = reactNativePath;
  try {
    real = fs.realpathSync(reactNativePath);
  } catch {
    // Keep the original and let the check below decide.
  }

  const candidate = path.resolve(real, '..', '..');
  if (fs.existsSync(path.join(candidate, 'packages', 'react-native'))) {
    return candidate;
  }
  return null;
}

/**
 * Building the host from an app.
 *
 * This is what `run-android` gets from Gradle and `run-ios` from Xcode. There
 * is no equivalent to hand it to, so the work is here: vendor React Native's
 * C++ dependencies, configure CMake against the app's own React Native, and
 * build.
 *
 * Two things about where output goes. It goes under the app, in `.basalt`, not
 * into `node_modules`, because npm rewrites node_modules on install and a
 * Hermes build is not something to lose that way. And `third_party` is shared
 * between builds of the same app rather than per configuration, because it
 * depends on the React Native version and nothing else; the version stamp
 * inside it is what keeps that honest.
 *
 * The first build is slow in a way `run-android` is not. It compiles Hermes and
 * React Native's C++ core. Saying so before it starts is better than a silent
 * half hour.
 */
/**
 * A build failure, with what was in the build.
 *
 * A capability package -- or one of the app's own modules -- compiles into the
 * same binary as the platform, so its compiler errors arrive looking exactly
 * like the platform's own: a path, in a node_modules directory nobody was
 * thinking about. Naming what contributed is the part that cannot be read off
 * the error.
 *
 * Which package broke it is deliberately not claimed. The build output is
 * streamed rather than captured, because a person watching a twenty-minute
 * compile should see it happen, and buffering it to grep for a directory would
 * trade that for a guess. Naming the contributors is what can be said honestly
 * without giving that up.
 */
export function explainContributedFailure(projectRoot: string, error: Error): Error {
  let contributors: string[] = [];
  try {
    contributors = [...capabilityPackages(projectRoot), ...localNativeModules(projectRoot)];
  } catch {
    // The packages could not even be listed, which is its own error and not
    // one to raise from inside the handler for a different one.
    return error;
  }
  if (contributors.length === 0) {
    return error;
  }
  const names = contributors.map(dir => path.basename(dir)).join(', ');
  return new Error(
    `${error.message}\n\n` +
      `This host was built with native code from ${contributors.length} ` +
      `contributor${contributors.length === 1 ? '' : 's'}: ${names}. ` +
      `A compiler error naming a path inside one of those is that contributor's ` +
      `rather than the platform's.`,
  );
}

/**
 * Clears a build directory from before it was split by target.
 *
 * `.basalt/build` used to be the build directory itself; it is now a directory
 * of them, one per target. The old one cannot become the new one: a CMake build
 * directory records its own path, and moving it produces "The current
 * CMakeCache.txt directory ... is different than the directory ..." -- which was
 * this function's first shape, and it did not work.
 *
 * So it is moved aside rather than salvaged, and the target is built once more.
 * That costs less than it sounds: the expensive vendoring -- Hermes, folly,
 * ReactCxxPlatform -- lives in `.basalt/third_party`, which is untouched, and
 * ccache carries most of the rest.
 *
 * Kept rather than deleted, because it is hundreds of megabytes of someone
 * else's disk and the CLI is not the right thing to decide that. The line it
 * prints says where it went.
 */
export function migrateBuildDirectory(workDir: string, log: (line: string) => void): void {
  const build = path.join(workDir, 'build');
  if (!fs.existsSync(path.join(build, 'CMakeCache.txt'))) {
    return;
  }

  const parked = path.join(workDir, 'build.before-split');
  fs.rmSync(parked, {recursive: true, force: true});
  fs.renameSync(build, parked);
  fs.mkdirSync(build, {recursive: true});
  log(
    `builds are per target now, and a CMake build directory cannot be moved. ` +
      `The previous one is at ${parked} -- this target builds once more, then ` +
      `incrementally. Delete it when you are happy.`,
  );
}

/**
 * Builds the host into `.basalt/build/<platform>`, or with `optimized` into
 * `.basalt/build-release/<platform>` with CMAKE_BUILD_TYPE=Release.
 *
 * Two directories rather than one reconfigured, because switching a build
 * type rebuilds every translation unit, both ways, every time: a development
 * run after a release would pay the whole build again. Hermes is in
 * third_party and already Release, so the second directory costs React
 * Native's and this platform's C++ once, and incremental builds after that.
 *
 * A development host stays unoptimized (no build type: -O0), which is what a
 * debugger wants. A release host used to be that same binary, so a shipped
 * app ran unoptimized C++ for layout, mounting and every TurboModule.
 */
export function buildHost(
  context: CliContext,
  options: RunOptions,
  target: Target,
  {optimized = false}: {optimized?: boolean} = {},
): string {
  const projectRoot = context.root;
  const workDir = path.join(projectRoot, '.basalt');
  // One per target, because a build directory belongs to the host it was
  // configured for. CMake refuses to reuse one whose source directory has
  // changed -- it says the two paths do not match and explains neither -- so a
  // single `.basalt/build` meant that building for a second desktop from one
  // checkout destroyed the first. Found by building a macOS app for Linux.
  const buildDir = hostBuildDir(projectRoot, target, optimized);
  const thirdParty = path.join(workDir, 'third_party');

  const sources = reactNativeSources(context.reactNativePath);
  const nativeModules = optionalNativeModules(projectRoot, target.platform);

  fs.mkdirSync(workDir, {recursive: true});
  migrateBuildDirectory(workDir, line => console.log(`    ${line}`));

  console.log(`==> React Native from ${sources.layout === 'installed' ? 'the installed package' : 'a checkout'}: ${sources.rnDir}`);
  for (const note of nativeModules.notes) {
    console.log(`    ${note}`);
  }

  console.log("==> vendoring React Native's C++ dependencies");
  console.log('    The first run compiles Hermes and takes a while.');
  const bootstrap = path.join(target.coreDir, 'bootstrap.sh');
  // Through bash by name, everywhere. On Windows a .sh file is not executable
  // and there is no shebang handling, and the shell that runs it is Git Bash,
  // which is what bootstrap.sh detects and expects. And on Linux and macOS the
  // executable bit is only there if whoever packed the package had one to
  // give: a tarball packed on Windows has none, and running the script directly
  // would fail with EACCES for exactly the people installing from npm.
  //
  // On Windows it has to be Git Bash specifically, and everything from here on
  // needs the MSVC environment; see findGitBash and msvcEnvironment.
  let buildEnv = process.env;
  let bash = 'bash';
  if (process.platform === 'win32') {
    buildEnv = msvcEnvironment(process.env);
    const found = findGitBash(buildEnv);
    if (found == null) {
      throw new Error(
        'building the host on Windows needs Git Bash, and none was found -- only a WSL ' +
          'launcher, or nothing. Install Git for Windows, or set BASALT_BASH to its bash.exe.',
      );
    }
  }
  run(
    bash,
    [bootstrap, sources.bootstrapArg],
    {cwd: workDir, env: {...buildEnv, BASALT_THIRD_PARTY: thirdParty}},
    target.toolchain,
  );

  // Codegen for whatever the app installed that ships a spec. After
  // bootstrap, which is what put React Native's own codegen in place, and
  // before configure, which is what has to know where it landed.
  const appSpecs = packagesWithSpecs(projectRoot);
  let appCodegenDir: string | null = null;
  if (appSpecs.length > 0) {
    console.log(`==> codegen for ${appSpecs.join(', ')}`);
    appCodegenDir = appCodegen(projectRoot, sources.rnDir, workDir, buildEnv);
  }

  console.log('==> configuring');
  run(
    'cmake',
    [
      '-S',
      target.nativeDir,
      '-B',
      buildDir,
      '-G',
      target.generator ?? 'Ninja',
      `-DRN_DIR=${sources.rnDir}`,
      ...(appCodegenDir == null
        ? []
        : [`-DBASALT_APP_CODEGEN=${appCodegenDir.split(path.sep).join('/')}`]),
      ...nativeModules.args,
      ...compilerArgs(target.platform),
      `-DBASALT_THIRD_PARTY=${thirdParty}`,
      // Where the shared half is. CMake has a default that covers a checkout
      // and a hoisted node_modules, and naming it here covers pnpm's store too,
      // where the two packages are not siblings on disk at all.
      `-DBASALT_CORE_DIR=${target.coreDir}`,
      ...(target.configureArgs ?? []),
      // Last, so that it wins over compilerArgs' RelWithDebInfo on Windows.
      ...(optimized ? ['-DCMAKE_BUILD_TYPE=Release'] : []),
    ],
    {env: buildEnv},
    target.toolchain,
  );

  console.log('==> building');
  const jobs = options.jobs ? ['-j', String(options.jobs)] : [];
  try {
    run('cmake', ['--build', buildDir, ...jobs], {env: buildEnv}, target.toolchain);
  } catch (error) {
    throw explainContributedFailure(projectRoot, error as Error);
  }

  const binary = path.join(buildDir, target.binary);
  if (!isExecutable(binary)) {
    throw new Error(`the build produced no ${target.binary} at ${binary}`);
  }
  return binary;
}

/**
 * The name the app registered with AppRegistry.
 *
 * app.json's `name`, which is what every bare React Native template passes to
 * `registerRootComponent`, and what run-android reads for the same purpose.
 *
 * **An Expo app is "main", whatever its app.json says.** `registerRootComponent`
 * calls `AppRegistry.registerComponent('main', ...)` and nothing else, so the
 * name in app.json is the *display* name and registering under it would be a
 * lie. This used to be a sentence in this comment and not a line of code, and
 * the result was that a brand new Expo app built and then refused to run:
 *
 *     error  no module name: add a "name" to app.json, or pass --module <name>
 *
 * on an app.json that had a name all along, under `expo` -- which is where
 * `create-expo-app` puts it. Worse, the advice led further astray: adding a
 * top-level name made the error become `"smoke" has not been registered`,
 * because the only name registered was ever "main".
 *
 * Expo is detected the way cli/init.ts detects it -- the `expo` dependency in
 * package.json -- rather than by the `expo` key in app.json, so that the two
 * halves of this CLI cannot disagree about what an Expo app is.
 */
export function resolveModuleName(projectRoot: string, options: RunOptions): string {
  if (typeof options.module === 'string') {
    return options.module;
  }
  if (dependsOnExpo(projectRoot)) {
    return 'main';
  }
  const appJson = path.join(projectRoot, 'app.json');
  if (fs.existsSync(appJson)) {
    try {
      const parsed = JSON.parse(fs.readFileSync(appJson, 'utf8'));
      if (typeof parsed.name === 'string' && parsed.name.length > 0) {
        return parsed.name;
      }
    } catch (error) {
      throw new Error(`could not read ${appJson}: ${(error as Error).message}`);
    }
  }
  throw new Error(
    'no module name: add a "name" to app.json, or pass --module <name>.\n' +
      'It is the name the app passes to AppRegistry.registerComponent.',
  );
}

/**
 * Whether this app is an Expo app, by the same test cli/init.ts uses.
 *
 * The dependency rather than the `expo` key in app.json: a bare React Native
 * app can carry that key for `expo-modules-core` without registering "main".
 */
function dependsOnExpo(projectRoot: string): boolean {
  const manifestPath = path.join(projectRoot, 'package.json');
  if (!fs.existsSync(manifestPath)) {
    return false;
  }
  try {
    const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
    return (
      manifest.dependencies?.expo != null ||
      manifest.devDependencies?.expo != null ||
      manifest.peerDependencies?.expo != null
    );
  } catch {
    return false;
  }
}

/**
 * One bundler for every app.
 *
 * React Native's CLI could do this, and did, but only an app that has that CLI
 * can reach it -- an Expo app cannot. Since the same code has to exist for
 * them, it may as well be the only path, so both kinds of app get identical
 * output and there is one place where assets can go wrong.
 */
async function bundleForRelease(
  context: CliContext,
  options: RunOptions,
  outputPath: string,
  target: Target,
): Promise<void> {
  const result = await bundleWithAssets({
    projectRoot: context.root,
    entryFile: options.entryFile ?? appEntryFile(context.root),
    bundleOutput: outputPath,
    platform: target.platform,
    dev: false,
  });
  console.log(
    `    ${result.files} asset file${result.files === 1 ? '' : 's'} beside the bundle`,
  );
}

/**
 * Runs the host in the foreground.
 *
 * Foreground on purpose: this is a desktop application, and the terminal that
 * launched it is where its output belongs and where Ctrl-C should reach it.
 */
type LaunchOptions = {
  bundlePath?: string;
  moduleName: string;
  dev: boolean;
  port: number;
  entry?: string;
  cwd: string;
};

function launch(
  hostBinary: string,
  {bundlePath, moduleName, dev, port, entry, cwd}: LaunchOptions,
): Promise<number> {
  const env = {...process.env};
  if (dev) {
    env.BASALT_DEV = '1';
    env.BASALT_DEV_PORT = String(port);
    env.BASALT_DEV_ENTRY = entry;
  } else {
    delete env.BASALT_DEV;
  }

  return new Promise((resolve, reject) => {
    const child = spawn(hostBinary, [bundlePath ?? '', moduleName], {
      cwd,
      env,
      stdio: 'inherit',
    });
    child.on('error', reject);
    child.on('exit', (code, signal) => {
      // A signal is how a windowed app normally ends here, and Ctrl-C reaches
      // the child directly because it shares this terminal's process group.
      resolve(signal != null ? 0 : (code ?? 0));
    });
  });
}

/**
 * Whether React Native's `start` command can load its Metro configuration in
 * this app. Null when it can; otherwise the message to show.
 *
 * Development runs start Metro through that command, and its loader requires
 * @react-native/metro-config from the app whatever the app's own
 * metro.config.js says. A React Native template lists it. An Expo app does
 * not -- Expo's CLI brings its own configuration -- so every Expo app's first
 * development run died inside Metro with "Cannot resolve
 * `@react-native/metro-config`", and only after the port timeout. Asked up
 * front, the answer can name the version to install: the app's react-native
 * version, which is what @react-native/community-cli-plugin pins it to.
 */
export function missingMetroConfig(projectRoot: string): string | null {
  if (findPackage('@react-native/metro-config', projectRoot) != null) {
    return null;
  }
  let spec = '@react-native/metro-config';
  const reactNative = findPackage('react-native', projectRoot);
  if (reactNative != null) {
    try {
      const {version} = JSON.parse(fs.readFileSync(path.join(reactNative, 'package.json'), 'utf8'));
      if (version) {
        spec = `@react-native/metro-config@${version}`;
      }
    } catch {
      // No version to name; the bare package name is still the right advice.
    }
  }
  return (
    "a development run starts Metro through React Native's `start` command, which " +
    'needs @react-native/metro-config installed in the app, and this app has none. ' +
    'Expo apps do not ship it. Install it with:\n\n' +
    `  npm install --save-dev ${spec}\n\n` +
    'or run a bundle, which needs no Metro, with --mode release.'
  );
}

async function runDesktop(
  _argv: string[],
  context: CliContext,
  options: RunOptions,
  target: Target,
): Promise<void> {
  const projectRoot = context.root;
  const port = Number(options.port) || DEFAULT_PORT;
  const dev = options.mode !== 'release';

  // --build is explicit rather than automatic. A first build compiles Hermes
  // and React Native's C++ core, which is not something a command should start
  // on its own because a binary happened to be missing.
  let hostBinary;
  if (options.build) {
    hostBinary = buildHost(context, options, target);
  } else {
    hostBinary = resolveHost(projectRoot, options, target);
  }
  const moduleName = resolveModuleName(projectRoot, options);

  // Named relative to the project so that the message is readable, but passed
  // to the host as an absolute path, since it runs with the project as its
  // working directory and a relative bundle would resolve differently.
  const bundlePath = path.resolve(
    projectRoot,
    options.bundle ?? path.join('build', 'main.jsbundle.js'),
  );

  // The binary becomes an application before it is run, on every run rather
  // than only for a release.
  //
  // That is not thoroughness, it is the only way the two agree: on macOS
  // `NSBundle.mainBundle` comes from where the executable sits, so a host run
  // out of a build directory has no bundle identifier and cannot notify, while
  // the same code inside a `.app` can. Packaging only for release would mean a
  // feature that works in production and not in development, which is the worse
  // half of a difference between them. See cli/packageApp.js.
  const packaged = packageApp({
    platform: target.platform,
    hostBinary,
    outputDir: path.resolve(projectRoot, 'build'),
    projectRoot,
    bundlePath,
    runtime: runtimeFingerprint(projectRoot, target.platform),
  });
  hostBinary = packaged.launchPath;
  if (packaged.appPath != null) {
    console.log(`==> ${path.relative(projectRoot, packaged.appPath)}`);
  }
  if (packaged.desktopPath != null) {
    const relative = path.relative(projectRoot, packaged.desktopPath);
    console.log(
      `==> wrote ${relative}\n` +
        `    install it to give this app its own name and icon on notifications:\n` +
        `      desktop-file-install --dir="$HOME/.local/share/applications" ${relative}`,
    );
  }


  if (dev) {
    if (options.packager === false) {
      console.log(`==> not starting Metro; expecting one on port ${port}`);
    } else if (await isPortTaken(port)) {
      console.log(`==> reusing the packager already on port ${port}`);
    } else {
      const problem = missingMetroConfig(projectRoot);
      if (problem != null) {
        throw new Error(problem);
      }
      const {logPath} = await startMetro(context, port);
      console.log(
        `==> started Metro on port ${port}, logging to ${path.relative(projectRoot, logPath)}`,
      );
    }

    // Still needed in development: the host falls back to this file when Metro
    // cannot be reached, and a missing one turns a packager problem into a
    // confusing failure to load anything at all.
    if (!fs.existsSync(bundlePath)) {
      console.log('==> writing a fallback bundle for when Metro is unreachable');
      fs.mkdirSync(path.dirname(bundlePath), {recursive: true});
      await bundleForRelease(context, options, bundlePath, target);
    }

    // Every dev run, not only the one that wrote the fallback bundle: the host
    // reads app.config.json from beside the bundle, and an app.json edited
    // since would otherwise be invisible in development and applied in release
    // -- the worse half of a difference between the two.
    await writeExpoAppConfig(projectRoot, bundlePath);
  } else {
    console.log('==> bundling for release');
    await bundleForRelease(context, options, bundlePath, target);
  }

  console.log(`==> ${path.basename(hostBinary)} ${moduleName}${dev ? ' (dev)' : ''}`);
  const status = await launch(hostBinary, {
    bundlePath,
    moduleName,
    dev,
    port,
    entry: (options.entryFile ?? appEntryFile(projectRoot)).replace(/\.[^.]+$/, ''),
    cwd: projectRoot,
  });
  if (status !== 0) {
    throw new Error(`the app exited with status ${status}`);
  }
}

export type PackageOptions = RunOptions & {
  /** `--sign`: a codesigning identity. Falls back to BASALT_SIGN_IDENTITY, then ad hoc. */
  sign?: string;
  /** `--out`: the directory the `.app` goes in. */
  out?: string;
  /** `--notarize`: send the signed app to Apple's notary service and staple the ticket. */
  notarize?: boolean;
};

/**
 * `package-macos`: an `.app` that runs on a Mac other than this one, and is
 * not launched. The run command's packaging plus the four things a development
 * `.app` lacks: its bundle inside it, its libraries inside it, the resources
 * app.json declares, and a real signature. See cli/releaseMacos.ts.
 *
 * Rebuilt from nothing every time. A release is the product of this run, and
 * a leftover file from an older one inside a signed bundle is the kind of
 * thing nobody finds until it is shipped.
 */
export async function packageDesktop(
  context: CliContext,
  options: PackageOptions,
  target: Target,
): Promise<string> {
  if (target.platform !== 'macos') {
    throw new Error(`packaging for ${target.label ?? target.platform} is not written yet; only macOS is`);
  }
  // Checked before the build rather than after it: the build takes minutes.
  const {identity, credentials} = signingPlan(options);
  const projectRoot = context.root;
  const hostBinary = options.build
    ? buildHost(context, options, target, {optimized: true})
    : resolveHost(projectRoot, options, target, {optimized: true});
  const optimizedHost = path.join(hostBuildDir(projectRoot, target, true), target.binary);
  if (path.resolve(hostBinary) !== optimizedHost && !options.hostBinary && !process.env.BASALT_HOST) {
    console.warn(
      `==> packaging an unoptimized development host (${path.relative(projectRoot, hostBinary)});\n` +
        '    pass --build for an optimized one',
    );
  }
  const module = resolveModuleName(projectRoot, options);
  const outputDir = path.resolve(projectRoot, options.out ?? path.join('build', 'release'));
  const config = readAppConfig(projectRoot);
  const appDir = path.join(outputDir, `${config.name}.app`);
  fs.rmSync(appDir, {recursive: true, force: true});

  const bundlePath = path.join(appDir, 'Contents', 'Resources', 'main.jsbundle.js');
  const packaged = packageApp({
    platform: target.platform,
    hostBinary,
    outputDir,
    projectRoot,
    bundlePath,
    module,
    runtime: runtimeFingerprint(projectRoot, target.platform),
  });
  const resourcesDir = path.dirname(bundlePath);

  console.log('==> bundling into the app');
  await bundleForRelease(context, options, bundlePath, target);

  const resources = copyResources(projectRoot, config.resources, resourcesDir);
  if (resources.length > 0) {
    console.log(`==> resources: ${resources.join(', ')}`);
  }

  const libraries = embedLibraries(appDir, packaged.launchPath);
  console.log(`==> embedded ${libraries.length} libraries: ${libraries.join(', ')}`);

  signApp(appDir, {
    identity,
    entitlements: config.entitlements && path.resolve(projectRoot, config.entitlements),
  });
  console.log(`==> signed ${identity ? `as ${identity}` : 'ad hoc (pass --sign to distribute)'}`);
  if (credentials) {
    console.log('==> notarizing (Apple usually answers within a few minutes)');
    const zip = notarizeApp(appDir, credentials);
    console.log(`==> notarized and stapled; ${path.relative(projectRoot, zip)} is the one to hand out`);
  }
  console.log(`==> ${path.relative(projectRoot, appDir)}`);
  return appDir;
}

/**
 * The identity to sign with and, for `--notarize`, the notary credentials, refused up front when
 * notarizing can't work: an ad hoc signature, or no credentials in the environment.
 */
function signingPlan(options: {sign?: string; notarize?: boolean}): {
  identity: string | undefined;
  credentials: string[] | null;
} {
  const identity = options.sign ?? process.env.BASALT_SIGN_IDENTITY;
  const credentials = options.notarize ? notaryCredentials(process.env) : null;
  if (options.notarize && (!identity || identity === '-')) {
    throw new Error('--notarize needs a Developer ID signature: pass --sign, or set BASALT_SIGN_IDENTITY');
  }
  if (options.notarize && !credentials) {
    throw new Error(
      '--notarize needs credentials: BASALT_NOTARY_PROFILE (a profile from `xcrun notarytool store-credentials`), ' +
        'or BASALT_NOTARY_KEY, BASALT_NOTARY_KEY_ID and BASALT_NOTARY_ISSUER (an App Store Connect API key)',
    );
  }
  return {identity, credentials};
}

export type SignOptions = {
  /** `--sign`: a codesigning identity; else BASALT_SIGN_IDENTITY. `-` signs ad hoc. */
  sign?: string;
  /** `--notarize`: send the signed app to Apple's notary service and staple the ticket. */
  notarize?: boolean;
  /** `--entitlements`: a plist to sign into the executables; else app.json's, when run in the app. */
  entitlements?: string;
};

/**
 * `sign-macos`: signs, and with `--notarize` notarizes and staples, an `.app` that was built
 * somewhere else -- a CI machine with no signing identity, an Intel runner for an Intel build --
 * the same way `package-macos --sign --notarize` does its own. Signing doesn't care which CPU the
 * code is for, so one Mac with the identity signs every architecture's build. Returns the zip to
 * hand out when notarized, else the app.
 */
export function signDesktopApp(
  context: CliContext,
  appArg: string | undefined,
  options: SignOptions,
  target: Target,
): string {
  if (target.platform !== 'macos') {
    throw new Error(`signing for ${target.label ?? target.platform} is not written yet; only macOS is`);
  }
  if (!appArg) {
    throw new Error('name the app to sign: sign-macos path/to/Your App.app');
  }
  const appDir = path.resolve(context.root, appArg);
  if (!appDir.endsWith('.app') || !fs.existsSync(path.join(appDir, 'Contents', 'Info.plist'))) {
    throw new Error(`${appDir} is not an app bundle (no Contents/Info.plist)`);
  }
  const {identity, credentials} = signingPlan(options);
  if (!identity) {
    throw new Error('sign-macos needs an identity: pass --sign (or `--sign -` for ad hoc), or set BASALT_SIGN_IDENTITY');
  }
  // app.json's entitlements when this runs in the app's project, as package-macos signs with.
  let entitlements = options.entitlements && path.resolve(context.root, options.entitlements);
  if (!entitlements) {
    try {
      const config = readAppConfig(context.root);
      entitlements = config.entitlements && path.resolve(context.root, config.entitlements);
    } catch {
      // Not in a Basalt project: no entitlements, as for an app that declares none.
    }
  }
  signApp(appDir, {identity, entitlements});
  console.log(`==> signed ${path.basename(appDir)} ${identity === '-' ? 'ad hoc' : `as ${identity}`}`);
  if (credentials) {
    console.log('==> notarizing (Apple usually answers within a few minutes)');
    const zip = notarizeApp(appDir, credentials);
    console.log(`==> notarized and stapled; ${zip} is the one to hand out`);
    return zip;
  }
  return appDir;
}

/** The `sign-<platform>` command object: signs and notarizes an app built elsewhere. */
export function makeSignCommand(target: Target) {
  return {
    name: `${target.command.replace(/^run-/, 'sign-')} <app>`,
    description: `signs, and with --notarize notarizes, a ${target.label} app built elsewhere (a CI build, another architecture's)`,
    func: async (argv: string[], context: CliContext, options: SignOptions): Promise<void> => {
      try {
        signDesktopApp(context, argv[0], options, target);
      } catch (error) {
        console.error(`\nerror: ${(error as Error).message}\n`);
        process.exitCode = 1;
      }
    },
    options: [
      {name: '--sign <identity>', description: 'codesigning identity; else BASALT_SIGN_IDENTITY; `-` for ad hoc'},
      {name: '--notarize', description: 'notarize and staple the signed app (needs a Developer ID and BASALT_NOTARY_* credentials)'},
      {name: '--entitlements <path>', description: "entitlements to sign in; else app.json's basalt.entitlements"},
    ],
  };
}

/** The `package-<platform>` command object, beside `run-<platform>`. */
export function makePackageCommand(target: Target) {
  return {
    name: target.command.replace(/^run-/, 'package-'),
    description: `builds a self-contained, signed app for ${target.label}, and does not run it`,
    func: async (_argv: string[], context: CliContext, options: PackageOptions): Promise<void> => {
      try {
        await packageDesktop(context, options, target);
      } catch (error) {
        console.error(`\nerror: ${(error as Error).message}\n`);
        process.exitCode = 1;
      }
    },
    options: [
      {name: '--build', description: 'build an optimized host first, into .basalt/build-release'},
      {name: '--jobs <number>', description: 'parallelism for --build'},
      {name: '--host-binary <path>', description: `the ${target.binary} to package`},
      {name: '--module <string>', description: "the AppRegistry name, if it is not app.json's"},
      {name: '--entry-file <path>', description: "the app entry point; else package.json's main"},
      {name: '--sign <identity>', description: 'codesigning identity; else BASALT_SIGN_IDENTITY, else ad hoc'},
      {name: '--out <path>', description: 'where the app goes', default: path.join('build', 'release')},
      {name: '--notarize', description: 'notarize and staple the signed app (needs --sign and BASALT_NOTARY_* credentials)'},
    ],
  };
}

/**
 * The CLI command object React Native's CLI expects, for one target.
 */
export function makeRunCommand(target: Target) {
  return {
    name: target.command,
    description: `builds nothing and runs your app on ${target.label}, against a packager`,
    func: async (argv: string[], context: CliContext, options: RunOptions): Promise<void> => {
      try {
        await runDesktop(argv, context, options, target);
      } catch (error) {
        if (error instanceof MissingHost) {
          // Its message is the instructions; a stack trace on top would bury
          // them.
          console.error(`\nerror: ${error.message}\n`);
          process.exitCode = 1;
          return;
        }
        throw error;
      }
    },
    options: [
      {
        name: '--port <number>',
        description: 'the port Metro is or should be on',
        default: DEFAULT_PORT,
      },
      {
        name: '--mode <string>',
        description: '"dev" to run against Metro, "release" to run a bundle',
        default: 'dev',
      },
      {
        name: '--no-packager',
        description: 'do not start Metro, and do not check for one',
      },
      {
        name: '--build',
        description: 'build the host before running it, into .basalt/build',
      },
      {
        name: '--jobs <number>',
        description: 'parallelism for --build',
      },
      {
        name: '--host-binary <path>',
        description: `the ${target.binary} to run, if it is not somewhere obvious`,
      },
      {
        name: '--module <string>',
        description: "the AppRegistry name to start, if it is not app.json's",
      },
      {
        name: '--bundle <path>',
        description: 'where the release bundle is written and read',
      },
      {
        // No default. A default here is not a fallback -- the CLI fills the
        // option in, so `options.entryFile ?? appEntryFile(root)` would never
        // reach the right-hand side and every expo-router app would look for
        // an index.js it does not have.
        name: '--entry-file <path>',
        description: "the app entry point; else package.json's main",
      },
    ],
  };
}
