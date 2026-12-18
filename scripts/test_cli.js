/**
 * Tests for the desktop CLI: `run-linux`, `run-macos` and `run-windows`.
 *
 * The three are one command with three names, and everything they share lives
 * in basalt-core's cli/desktop.js. That sharing is the thing worth
 * testing: a change made for one desktop lands on all three, and the failure
 * mode is an app that bundles for the wrong platform or looks for the wrong
 * binary -- neither of which any C++ test can see.
 *
 * Pure functions only. Nothing here spawns cmake, starts Metro or launches a
 * host; what is checked is the decisions those steps are handed.
 *
 * Run with:  node --test scripts/test_cli.js
 *
 * @format
 */

'use strict';

const assert = require('node:assert');
const crypto = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {test} = require('node:test');

const REPO = path.resolve(__dirname, '..');

// The built package, not the source. basalt-core is TypeScript and
// `main` points into dist/; requiring the source would either miss a
// conversion or fail on a .ts import. scripts/build_ts.sh runs before this in
// both CI and test_all.sh.
const DIST = path.join(REPO, 'packages/basalt-core/dist');
if (!fs.existsSync(DIST)) {
  throw new Error(`${DIST} does not exist. Run scripts/build_ts.sh first.`);
}
const desktop = require(path.join(DIST, 'cli/desktop.js'));

// The three real command modules, loaded the way React Native's CLI loads them:
// through each platform package's react-native.config.js. That this resolves at
// all is half the test -- the shared half is reached by a two-step require that
// only works in the two layouts described in cli/shared.js.
const CONFIGS = {
  linux: path.join(REPO, 'packages/basalt-gtk/react-native.config.js'),
  macos: path.join(REPO, 'packages/basalt-appkit/react-native.config.js'),
  windows: path.join(REPO, 'packages/basalt-win32/react-native.config.js'),
};

const EXPECTED = {
  linux: {command: 'run-linux', binary: 'basalt_gtk'},
  macos: {command: 'run-macos', binary: 'basalt_appkit'},
  windows: {command: 'run-windows', binary: 'basalt_win32.exe'},
};

function scratch() {
  // Resolved, because the code under test resolves too. `monorepoRoot` calls
  // realpathSync deliberately -- a workspace, a pnpm store and `npm link` all
  // put a symlink in node_modules, and walking up from the link lands in the
  // app rather than in the checkout it points at -- so it returns a real path
  // and a test comparing against an unresolved one fails.
  //
  // Only on macOS, where os.tmpdir() is /var/folders/... and /var is a symlink
  // to /private/var. Linux's /tmp is not a symlink and Windows has no such
  // thing, so this passed in CI and failed on the machine the macOS work was
  // being done on.
  return fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-cli-')));
}

// A target of the shape a platform package passes in, for the pieces that take
// one directly.
function target(platform) {
  return {
    platform,
    label: platform,
    command: EXPECTED[platform].command,
    binary: EXPECTED[platform].binary,
    nativeDir: path.join(REPO, 'packages', 'somewhere', 'native'),
    coreDir: path.join(REPO, 'packages/basalt-core/native'),
    toolchain: 'a compiler',
  };
}

test('every platform package contributes its run command, and macOS its packaging, signing and update commands too', () => {
  for (const [platform, configPath] of Object.entries(CONFIGS)) {
    const config = require(configPath);
    // package-macos, sign-macos, update-keys and publish-update exist only where
    // packaging is written; see cli/releaseMacos.ts and cli/publishUpdate.ts.
    const expected = platform === 'macos' ? 5 : 1;
    assert.equal(config.commands.length, expected, `${platform} should export ${expected} command(s)`);

    const command = config.commands[0];
    assert.equal(command.name, EXPECTED[platform].command);
    assert.equal(typeof command.func, 'function');

    // The binary name reaches the user, in --host-binary's help and in the
    // message when no host is found. Getting it wrong sends them looking for a
    // file that was never going to exist.
    const hostOption = command.options.find(option =>
      option.name.startsWith('--host-binary'),
    );
    assert.ok(
      hostOption.description.includes(EXPECTED[platform].binary),
      `${platform} should name ${EXPECTED[platform].binary}`,
    );
  }
});

test('the three commands offer the same options', () => {
  const names = platform =>
    require(CONFIGS[platform]).commands[0].options.map(option => option.name).sort();

  // Not a tautology now that they are one function, but it is the property the
  // sharing exists to guarantee -- and the one a future per-platform special
  // case would quietly break.
  assert.deepEqual(names('linux'), names('macos'));
  assert.deepEqual(names('linux'), names('windows'));
  assert.ok(names('linux').includes('--mode <string>'));
  assert.ok(names('linux').includes('--build'));
});

test('a directory is not an executable, and a missing file is not either', () => {
  const directory = scratch();
  assert.equal(desktop.isExecutable(directory), false);
  assert.equal(desktop.isExecutable(path.join(directory, 'nothing')), false);

  const file = path.join(directory, 'basalt_win32.exe');
  fs.writeFileSync(file, '');
  // Executable on Windows, where the question is only whether it is a file;
  // not on Unix, where it was written without the bit.
  assert.equal(desktop.isExecutable(file), process.platform === 'win32');

  fs.rmSync(directory, {recursive: true, force: true});
});

test('the host is looked for in the explicit places first', () => {
  const project = scratch();
  const looked = desktop.candidates(project, {hostBinary: 'somewhere/host'}, target('linux'));

  assert.equal(looked[0], path.join(project, 'somewhere', 'host'));
  // .basalt/build is where --build puts one, and it must beat the checkout's
  // build tree or a developer's stale binary would win over their fresh one.
  assert.ok(looked.some(entry => entry.includes(path.join('.basalt', 'build'))));
  assert.ok(looked.every(entry => entry.endsWith('basalt_gtk') || entry.endsWith('host')));

  fs.rmSync(project, {recursive: true, force: true});
});

test('the per-target build directory is looked in first, and the old one still counts', () => {
  // `.basalt/build` was the build directory; it is now a directory of them, one
  // per target, because CMake refuses to reuse one configured for a different
  // host -- so building a macOS app for Linux used to destroy the macOS build.
  const project = scratch();
  const looked = desktop.candidates(project, {}, target('linux'));

  const perTarget = path.join(project, '.basalt', 'build', 'linux', 'basalt_gtk');
  const old = path.join(project, '.basalt', 'build', 'basalt_gtk');
  assert.ok(looked.includes(perTarget), 'the per-target path is looked in');
  assert.ok(looked.includes(old), 'and the old one, so an existing build still runs');
  assert.ok(
    looked.indexOf(perTarget) < looked.indexOf(old),
    'the per-target one first: a fresh build must beat one from before the split',
  );

  fs.rmSync(project, {recursive: true, force: true});
});

test('two targets do not share a build directory', () => {
  const project = scratch();
  const forLinux = desktop.candidates(project, {}, target('linux'))[0];
  const forWindows = desktop.candidates(project, {}, target('windows'))[0];

  assert.notEqual(path.dirname(forLinux), path.dirname(forWindows));

  fs.rmSync(project, {recursive: true, force: true});
});

test('a build from before the split is moved aside, not salvaged', () => {
  // It cannot be salvaged: a CMake build directory records its own path and
  // refuses to run from anywhere else. Moving it under its target was the first
  // attempt and produced "The current CMakeCache.txt directory ... is different
  // than the directory ..." on the very next configure.
  const work = scratch();
  const build = path.join(work, 'build');
  fs.mkdirSync(build, {recursive: true});
  fs.writeFileSync(path.join(build, 'CMakeCache.txt'), 'CMAKE_HOME_DIRECTORY:INTERNAL=/x-appkit/native\n');
  fs.writeFileSync(path.join(build, 'basalt_appkit'), '');

  const said = [];
  desktop.migrateBuildDirectory(work, line => said.push(line));

  assert.ok(fs.existsSync(path.join(work, 'build.before-split', 'basalt_appkit')), 'kept');
  assert.ok(!fs.existsSync(path.join(build, 'CMakeCache.txt')), 'and out of the way');
  assert.ok(fs.existsSync(build), 'leaving a directory for the per-target ones');
  assert.ok(said.some(line => line.includes('build.before-split')), 'and said where it went');

  fs.rmSync(work, {recursive: true, force: true});
});

test('the new layout is left alone', () => {
  // It runs on every build, so doing nothing when there is nothing to do is the
  // case that matters most.
  const work = scratch();
  const linux = path.join(work, 'build', 'linux');
  fs.mkdirSync(linux, {recursive: true});
  fs.writeFileSync(path.join(linux, 'CMakeCache.txt'), 'CMAKE_HOME_DIRECTORY:INTERNAL=/x-gtk/native\n');

  const said = [];
  desktop.migrateBuildDirectory(work, line => said.push(line));

  assert.ok(fs.existsSync(path.join(linux, 'CMakeCache.txt')), 'untouched');
  assert.equal(said.length, 0, 'and silent');

  fs.rmSync(work, {recursive: true, force: true});
});

test('a missing host explains how to make one rather than printing a path', () => {
  const project = scratch();
  // The package's native directory is a scratch one too. The last place the
  // host is looked for is the development checkout's build tree, found from
  // nativeDir -- and with nativeDir inside this repository, that is this
  // repository's build/, which on CI holds a real basalt_win32.exe by the time
  // this runs. The test passed for as long as it ran before the build, and
  // failed the first time it ran after one.
  const windows = {...target('windows'), nativeDir: path.join(project, 'pkg', 'native')};
  const previous = process.env.BASALT_HOST;
  delete process.env.BASALT_HOST;
  let thrown = null;
  try {
    desktop.resolveHost(project, {}, windows);
  } catch (error) {
    thrown = error;
  } finally {
    if (previous !== undefined) {
      process.env.BASALT_HOST = previous;
    }
  }

  assert.ok(thrown instanceof desktop.MissingHost);
  assert.ok(thrown.message.includes('react-native run-windows --build'));
  assert.ok(thrown.message.includes('basalt_win32.exe'));
  // The toolchain sentence is the platform's own, and it is the only part of
  // that message a reader can act on if they have nothing installed.
  assert.ok(thrown.message.includes('a compiler'));

  fs.rmSync(project, {recursive: true, force: true});
});

test('BASALT_HOST wins over everything but --host-binary', () => {
  const project = scratch();
  const host = path.join(project, 'from-the-environment');
  fs.writeFileSync(host, '');
  fs.chmodSync(host, 0o755);

  const previous = process.env.BASALT_HOST;
  process.env.BASALT_HOST = host;
  try {
    assert.equal(desktop.resolveHost(project, {}, target('linux')), path.normalize(host));
  } finally {
    if (previous === undefined) {
      delete process.env.BASALT_HOST;
    } else {
      process.env.BASALT_HOST = previous;
    }
    fs.rmSync(project, {recursive: true, force: true});
  }
});

test('the module name comes from --module, then app.json', () => {
  const project = scratch();

  assert.equal(desktop.resolveModuleName(project, {module: 'Explicit'}), 'Explicit');

  // No app.json and no --module: the error has to say what a module name *is*,
  // because "no module name" is meaningless to someone who has never written
  // an AppRegistry call by hand.
  assert.throws(
    () => desktop.resolveModuleName(project, {}),
    /AppRegistry\.registerComponent/,
  );

  fs.writeFileSync(path.join(project, 'app.json'), JSON.stringify({name: 'FromAppJson'}));
  assert.equal(desktop.resolveModuleName(project, {}), 'FromAppJson');
  // Still second to --module: an Expo app's app.json says one thing and
  // registerRootComponent registers "main".
  assert.equal(desktop.resolveModuleName(project, {module: 'main'}), 'main');

  fs.writeFileSync(path.join(project, 'app.json'), 'not json');
  assert.throws(() => desktop.resolveModuleName(project, {}), /could not read/);

  fs.rmSync(project, {recursive: true, force: true});
});

test('an Expo app is "main", whatever its app.json says', () => {
  const project = scratch();

  // What `create-expo-app` writes: the name is under `expo`, because that is
  // where Expo keeps it. Nothing is at the top level.
  fs.writeFileSync(
    path.join(project, 'app.json'),
    JSON.stringify({expo: {name: 'smoke', slug: 'smoke'}}),
  );
  fs.writeFileSync(
    path.join(project, 'package.json'),
    JSON.stringify({name: 'smoke', dependencies: {expo: '~57.0.27'}}),
  );

  // Before this was a line of code rather than a sentence in a comment, this
  // threw -- so a brand new Expo app built and then would not run.
  assert.equal(desktop.resolveModuleName(project, {}), 'main');

  // And "main" wins over a top-level name, because registerRootComponent
  // registers "main" and nothing else. Taking the app.json name here is what
  // turns a clear error into `"smoke" has not been registered`.
  fs.writeFileSync(
    path.join(project, 'app.json'),
    JSON.stringify({name: 'smoke', expo: {name: 'smoke'}}),
  );
  assert.equal(desktop.resolveModuleName(project, {}), 'main');

  // --module still wins over everything: an app that registers something else
  // on purpose has to be able to say so.
  assert.equal(desktop.resolveModuleName(project, {module: 'Other'}), 'Other');

  // A bare React Native app is unaffected: no expo dependency, so app.json
  // still decides.
  fs.writeFileSync(path.join(project, 'package.json'), JSON.stringify({
    name: 'bare',
    dependencies: {'react-native': '0.86.3'},
  }));
  fs.writeFileSync(path.join(project, 'app.json'), JSON.stringify({name: 'Bare'}));
  assert.equal(desktop.resolveModuleName(project, {}), 'Bare');

  fs.rmSync(project, {recursive: true, force: true});
});

test('a monorepo root is only found above a real checkout', () => {
  const root = scratch();

  // What an installed react-native looks like: no packages/react-native above.
  const installed = path.join(root, 'app', 'node_modules', 'react-native');
  fs.mkdirSync(installed, {recursive: true});
  assert.equal(desktop.monorepoRoot(installed), null);

  // And what a checkout looks like.
  const checkout = path.join(root, 'checkout', 'packages', 'react-native');
  fs.mkdirSync(checkout, {recursive: true});
  assert.equal(desktop.monorepoRoot(checkout), path.join(root, 'checkout'));

  fs.rmSync(root, {recursive: true, force: true});
});

test('an installed react-native is built from, not refused', () => {
  const project = scratch();

  // What every app has: the package, with ReactCommon in it and no monorepo
  // above it.
  const installed = path.join(project, 'node_modules', 'react-native');
  fs.mkdirSync(path.join(installed, 'ReactCommon'), {recursive: true});
  const fromPackage = desktop.reactNativeSources(installed);
  assert.equal(fromPackage.layout, 'installed');
  assert.equal(fromPackage.bootstrapArg, fs.realpathSync(installed));
  assert.equal(fromPackage.rnDir, fs.realpathSync(installed));

  // A checkout still hands bootstrap the root and CMake the package under it.
  const checkout = path.join(project, 'react-native');
  fs.mkdirSync(path.join(checkout, 'packages', 'react-native', 'ReactCommon'), {recursive: true});
  const fromCheckout = desktop.reactNativeSources(
    path.join(checkout, 'packages', 'react-native'),
  );
  assert.equal(fromCheckout.layout, 'checkout');
  assert.equal(fromCheckout.bootstrapArg, fs.realpathSync(checkout));
  assert.equal(
    fromCheckout.rnDir,
    path.join(fs.realpathSync(checkout), 'packages', 'react-native'),
  );

  // Neither: say so, rather than handing bootstrap a directory it will refuse.
  const empty = path.join(project, 'empty');
  fs.mkdirSync(empty);
  assert.throws(() => desktop.reactNativeSources(empty), /no ReactCommon/);

  fs.rmSync(project, {recursive: true, force: true});
});

test('the native halves an app has installed are the ones built', () => {
  const project = scratch();
  const install = (under, name, version) => {
    const dir = path.join(under, 'node_modules', name);
    fs.mkdirSync(dir, {recursive: true});
    fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify({name, version}));
    return dir;
  };
  const cmakePath = dir => dir.split(path.sep).join('/');

  // A plain React Native app builds none of them.
  assert.deepEqual(desktop.optionalNativeModules(project, 'macos').args, []);

  // expo-modules-core beneath expo, where a package manager that does not
  // hoist leaves it -- found all the same.
  const expo = install(project, 'expo');
  const expoCore = install(expo, 'expo-modules-core');
  assert.deepEqual(desktop.optionalNativeModules(project, 'macos').args, [
    `-DBASALT_EXPO_MODULES_CORE=${cmakePath(expoCore)}`,
  ]);

  // Reanimated without worklets is skipped with a note, not passed to a
  // configure that would refuse it.
  const reanimated = install(project, 'react-native-reanimated');
  let found = desktop.optionalNativeModules(project, 'macos');
  assert.ok(!found.args.some(arg => arg.startsWith('-DBASALT_REANIMATED')));
  assert.ok(found.notes.some(note => note.includes('react-native-worklets')));

  const worklets = install(project, 'react-native-worklets');
  found = desktop.optionalNativeModules(project, 'macos');
  assert.ok(found.args.includes(`-DBASALT_WORKLETS=${cmakePath(worklets)}`));
  assert.ok(found.args.includes(`-DBASALT_REANIMATED=${cmakePath(reanimated)}`));

  // Skia, found under its scope. Whether it is built is a question about the
  // archives on disk, not about the platform: macOS has published ones, and
  // Linux and Windows have whatever scripts/build_skia_linux.sh and its
  // Windows counterpart left in the package. Asking the filesystem is what
  // lets a host that built them use them.
  //
  // This test used to assert the opposite -- that Linux and Windows never get
  // Skia -- which was true of the platform gate it was written against and
  // became false the day those hosts got an RNSkiaModule. Asserting a rule
  // rather than the behaviour behind it is how a test outlives its subject.
  const skia = install(project, '@shopify/react-native-skia', '2.11.1');
  const archives = {
    macos: ['libs', 'macos', 'libskia.xcframework'],
    windows: ['libs', 'windows', 'x86_64', 'skia.lib'],
    // The same derivation the CLI makes: an ELF archive is per architecture,
    // and a Linux host is built natively, so this machine's architecture is
    // the one that matters.
    linux: [
      'libs',
      'linux',
      process.arch === 'arm64' ? 'aarch64' : 'x86_64',
      'libskia.a',
    ],
  };

  // The package is installed but nobody has built or downloaded anything, so
  // no target gets Skia and each says where it looked.
  for (const platform of ['macos', 'linux', 'windows']) {
    found = desktop.optionalNativeModules(project, platform);
    assert.ok(
      !found.args.some(arg => arg.startsWith('-DBASALT_SKIA')),
      `${platform} was configured with Skia it does not have`,
    );
    const note = found.notes.find(n => n.includes('react-native-skia'));
    assert.ok(note, `${platform} dropped Skia without saying so`);
    assert.ok(
      note.includes(archives[platform][archives[platform].length - 1]),
      'the note does not say which archive was missing',
    );
    assert.ok(note.includes('RNSkiaModule'), 'the note does not name the failure');
  }

  // Put the archive where each target looks, one at a time, and that target --
  // and only that target -- builds Skia.
  for (const platform of ['macos', 'linux', 'windows']) {
    const archive = path.join(skia, ...archives[platform]);
    fs.mkdirSync(path.dirname(archive), {recursive: true});
    // macOS's is a directory and the other two are files; existsSync is happy
    // with either, and so is the check it stands in for.
    if (platform === 'macos') {
      fs.mkdirSync(archive, {recursive: true});
    } else {
      fs.writeFileSync(archive, '');
    }
    found = desktop.optionalNativeModules(project, platform);
    assert.ok(
      found.args.includes(`-DBASALT_SKIA=${cmakePath(skia)}`),
      `${platform} has its archive and still did not build Skia`,
    );
    fs.rmSync(archive, {recursive: true, force: true});
  }

  // The unscoped name, which is where the library lives now. Installed beside
  // the scoped one and preferred over it, because an app with both has the
  // scoped one only as somebody's transitive dependency.
  const unscoped = install(project, 'react-native-skia', '2.15.1');
  const unscopedArchive = path.join(unscoped, ...archives.macos);
  fs.mkdirSync(unscopedArchive, {recursive: true});
  found = desktop.optionalNativeModules(project, 'macos');
  assert.ok(
    found.args.includes(`-DBASALT_SKIA=${cmakePath(unscoped)}`),
    'the unscoped package was installed with its archive and was not the one built',
  );

  // 3.x, which is a different graphics backend rather than a newer one: it is
  // found, named with its major, and declined. Declining it here is the point.
  // Handing the path to Skia.cmake fails on a MetalContext.mm that 3.x deleted,
  // which reads like a broken install rather than a version this host's half
  // cannot build.
  fs.writeFileSync(
    path.join(unscoped, 'package.json'),
    JSON.stringify({name: 'react-native-skia', version: '3.4.0'}),
  );
  found = desktop.optionalNativeModules(project, 'macos');
  assert.ok(
    !found.args.some(arg => arg.startsWith('-DBASALT_SKIA')),
    'a 3.x install was handed to the Ganesh half',
  );
  const graphite = found.notes.find(note => note.includes('react-native-skia'));
  assert.ok(graphite, '3.x was declined without saying so');
  assert.ok(graphite.includes('3.x'), 'the note does not say which major was declined');
  assert.ok(graphite.includes('Graphite'), 'the note does not say why');
  assert.ok(
    graphite.includes('release-2.x'),
    'the note does not say what to install instead',
  );

  // The same 3.x install, with basalt-skia beside it: still declined here,
  // and now that is the right answer rather than a shortfall. The note has to
  // say so, because the old one told a reader who had installed exactly the
  // right thing to go and downgrade Skia.
  const graphitePackage = install(project, 'basalt-skia', '0.2.1');
  found = desktop.optionalNativeModules(project, 'macos');
  assert.ok(
    !found.args.some(arg => arg.startsWith('-DBASALT_SKIA')),
    'a 3.x install was handed to the Ganesh half with basalt-skia installed',
  );
  const handed = found.notes.find(note => note.includes('react-native-skia'));
  assert.ok(handed, '3.x with basalt-skia was passed over without saying so');
  assert.ok(handed.includes('basalt-skia'), 'the note does not say what builds it');
  assert.ok(
    !handed.includes('release-2.x'),
    'the note still asks for a downgrade with basalt-skia installed',
  );
  fs.rmSync(graphitePackage, {recursive: true, force: true});

  // A package that declares no version is not a 3.x package. The archive is
  // still there, so the only thing that could have changed the answer is the
  // version having gone missing, and an unreadable version must not read as a
  // major this platform declines.
  fs.writeFileSync(
    path.join(unscoped, 'package.json'),
    JSON.stringify({name: 'react-native-skia'}),
  );
  found = desktop.optionalNativeModules(project, 'macos');
  assert.ok(
    found.args.includes(`-DBASALT_SKIA=${cmakePath(unscoped)}`),
    'a package with no declared version was treated as one this host cannot build',
  );

  fs.rmSync(project, {recursive: true, force: true});
});

test('the build names clang rather than taking the system compiler', () => {
  // Linux and macOS: clang, unless the environment names a compiler itself.
  assert.deepEqual(desktop.compilerArgs('linux', {}), [
    '-DCMAKE_C_COMPILER=clang',
    '-DCMAKE_CXX_COMPILER=clang++',
  ]);
  assert.deepEqual(desktop.compilerArgs('macos', {CXX: 'g++-14'}), []);

  // Windows: clang-cl and a build type always; the compiler yields to CC/CXX,
  // the build type does not.
  const bare = desktop.compilerArgs('windows', {});
  assert.ok(bare.includes('-DCMAKE_CXX_COMPILER=clang-cl'));
  assert.ok(bare.includes('-DCMAKE_BUILD_TYPE=RelWithDebInfo'));
  const named = desktop.compilerArgs('windows', {CC: 'cl', CXX: 'cl'});
  assert.ok(!named.some(arg => arg.startsWith('-DCMAKE_CXX_COMPILER')));
  assert.ok(named.includes('-DCMAKE_BUILD_TYPE=RelWithDebInfo'));

  // vcpkg is chosen by whether its packages are installed, not by VCPKG_ROOT:
  // vcvars64.bat points that at Visual Studio's empty copy, and the one with
  // glog in it is elsewhere.
  const home = scratch();
  const empty = path.join(home, 'vs-bundled-vcpkg');
  fs.mkdirSync(path.join(empty, 'scripts', 'buildsystems'), {recursive: true});
  fs.writeFileSync(path.join(empty, 'scripts', 'buildsystems', 'vcpkg.cmake'), '');
  const real = path.join(home, 'Tools', 'vcpkg');
  fs.mkdirSync(path.join(real, 'scripts', 'buildsystems'), {recursive: true});
  fs.writeFileSync(path.join(real, 'scripts', 'buildsystems', 'vcpkg.cmake'), '');
  fs.mkdirSync(path.join(real, 'installed', 'x64-windows', 'include', 'glog'), {recursive: true});
  fs.writeFileSync(path.join(real, 'installed', 'x64-windows', 'include', 'glog', 'logging.h'), '');

  const toolchain = desktop
    .compilerArgs('windows', {VCPKG_ROOT: empty, USERPROFILE: home})
    .find(arg => arg.startsWith('-DCMAKE_TOOLCHAIN_FILE='));
  assert.equal(
    toolchain,
    `-DCMAKE_TOOLCHAIN_FILE=${path.join(real, 'scripts', 'buildsystems', 'vcpkg.cmake').split(path.sep).join('/')}`,
  );

  fs.rmSync(home, {recursive: true, force: true});
});

test('Git Bash is found beside git, and a WSL launcher is never it', () => {
  const root = scratch();
  const make = file => {
    fs.mkdirSync(path.dirname(file), {recursive: true});
    fs.writeFileSync(file, '');
    return file;
  };

  // Git for Windows: git.exe in <Git>\cmd, bash.exe in <Git>\bin.
  const gitCmd = path.join(root, 'Git', 'cmd');
  make(path.join(gitCmd, 'git.exe'));
  const bash = make(path.join(root, 'Git', 'bin', 'bash.exe'));
  // WSL's launcher, first on PATH the way it is on a real machine.
  const system32 = path.join(root, 'Windows', 'System32');
  make(path.join(system32, 'bash.exe'));

  const found = desktop.findGitBash({PATH: [system32, gitCmd].join(';')});
  assert.equal(found, path.normalize(bash));

  // BASALT_BASH wins, but not if it names a launcher.
  assert.equal(desktop.findGitBash({BASALT_BASH: bash, PATH: ''}), bash);
  assert.equal(
    desktop.findGitBash({BASALT_BASH: path.join(system32, 'bash.exe'), PATH: gitCmd}),
    null,
  );

  // Nothing but a launcher: no answer, rather than the wrong one.
  assert.equal(desktop.findGitBash({PATH: system32}), null);

  fs.rmSync(root, {recursive: true, force: true});
});

test('the environment vcvars prints is read as NAME=value lines only', () => {
  const parsed = desktop.parseSetOutput(
    '**********\r\n' +
      'INCLUDE=C:\SDK\include;C:\VC\include\r\n' +
      'ProgramFiles(x86)=C:\Program Files (x86)\r\n' +
      'EMPTY=\r\n' +
      '=C:=C:\\r\n',
  );
  assert.equal(parsed.INCLUDE, 'C:\SDK\include;C:\VC\include');
  assert.equal(parsed['ProgramFiles(x86)'], 'C:\Program Files (x86)');
  assert.equal(parsed.EMPTY, '');
  // cmd's hidden per-drive variables start with "=", and are not variables a
  // child process can be given.
  assert.ok(!Object.keys(parsed).some(name => name.startsWith('=')));
});

test('a Metro that dies on start is reported at once, with its own error', async () => {
  const {startMetro} = require(path.join(DIST, 'cli/metro.js'));
  const project = scratch();

  // A stand-in for react-native's cli.js that fails the way Metro does in an
  // Expo app with no @react-native/metro-config: one error line, then exit.
  const reactNative = path.join(project, 'node_modules', 'react-native');
  fs.mkdirSync(reactNative, {recursive: true});
  fs.writeFileSync(
    path.join(reactNative, 'cli.js'),
    "console.error('error Cannot resolve `@react-native/metro-config`.'); process.exit(1);\n",
  );

  // A port nothing listens on, so only the child's exit can end the wait.
  const port = await new Promise(resolve => {
    const server = require('node:net').createServer();
    server.listen(0, () => {
      const {port: free} = server.address();
      server.close(() => resolve(free));
    });
  });

  const started = Date.now();
  let thrown = null;
  try {
    await startMetro({root: project, reactNativePath: reactNative}, port);
  } catch (error) {
    thrown = error;
  }
  const elapsed = Date.now() - started;

  assert.ok(thrown, 'startMetro should reject when Metro exits');
  assert.ok(elapsed < 15000, `reported after ${elapsed}ms, not at once`);
  assert.match(thrown.message, /exited before listening/);
  assert.match(thrown.message, /Cannot resolve `@react-native\/metro-config`/);

  fs.rmSync(project, {recursive: true, force: true});
});

test('a development run names the Metro config to install before starting Metro', () => {
  const project = scratch();
  const install = (name, version) => {
    const dir = path.join(project, 'node_modules', ...name.split('/'));
    fs.mkdirSync(dir, {recursive: true});
    fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify({name, version}));
  };

  // What an Expo app has: react-native, and no @react-native/metro-config.
  install('react-native', '0.86.3');
  const message = desktop.missingMetroConfig(project);
  assert.ok(
    message.includes('npm install --save-dev @react-native/metro-config@0.86.3'),
    message,
  );
  assert.ok(message.includes('--mode release'));

  install('@react-native/metro-config', '0.86.3');
  assert.equal(desktop.missingMetroConfig(project), null);

  fs.rmSync(project, {recursive: true, force: true});
});

// ---------------------------------------------------------------------------
// Packaging: turning the host binary into what each desktop calls an app
// ---------------------------------------------------------------------------

const packageApp = require(
  path.join(DIST, 'cli/packageApp.js'),
);

/** A throwaway project directory with the given files in it. */
function projectWith(files) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-package-'));
  for (const [name, contents] of Object.entries(files)) {
    const file = path.join(root, name);
    fs.mkdirSync(path.dirname(file), {recursive: true});
    fs.writeFileSync(file, contents);
  }
  return root;
}

/**
 * The files that make a fixture look like an Expo app.
 *
 * `readAppConfig` reaches Expo through `createRequire(<root>/package.json)`, so
 * a fixture without one resolves no Expo config at all, `exp` stays null, and a
 * test of "does the Expo value or the basalt value win" passes whichever way
 * the code reads it. Standing a real module there is what makes it able to fail.
 */
function expoConfig(exp) {
  return {
    'package.json': JSON.stringify({name: 'fixture'}),
    'node_modules/expo/package.json': JSON.stringify({
      name: 'expo',
      exports: {'./config': './config.js'},
    }),
    'node_modules/expo/config.js':
      `exports.getConfig = () => ({exp: ${JSON.stringify(exp)}});`,
  };
}

test('an app that names itself is not given a derived identifier', () => {
  const root = projectWith({
    'app.json': JSON.stringify({
      name: 'demo',
      displayName: 'The Demo',
      basalt: {identifier: 'com.example.demo', scheme: 'demo'},
    }),
  });
  const config = packageApp.readAppConfig(root);
  assert.strictEqual(config.name, 'The Demo');
  assert.strictEqual(config.identifier, 'com.example.demo');
  assert.deepStrictEqual(config.schemes, ['demo']);
});

test('basalt.* overrides the Expo config, for the scheme as well as the id', () => {
  // These read opposite ways until 2026-10-02: `basalt.identifier` beat Expo's
  // and `expo.scheme` beat `basalt.scheme`, so an app that set both basalt keys
  // had one honoured and the other silently dropped.
  const root = projectWith({
    ...expoConfig({
      name: 'From Expo',
      scheme: 'from-expo',
      ios: {bundleIdentifier: 'com.expo.demo'},
    }),
    'app.json': JSON.stringify({
      basalt: {identifier: 'com.example.demo', scheme: 'from-basalt'},
    }),
  });
  const config = packageApp.readAppConfig(root);
  assert.strictEqual(config.identifier, 'com.example.demo');
  assert.deepStrictEqual(config.schemes, ['from-basalt']);
});

test('the Expo config still answers when basalt says nothing', () => {
  const root = projectWith({
    ...expoConfig({
      name: 'From Expo',
      scheme: ['a', 'b'],
      ios: {bundleIdentifier: 'com.expo.demo'},
    }),
    'app.json': JSON.stringify({}),
  });
  const config = packageApp.readAppConfig(root);
  assert.strictEqual(config.name, 'From Expo');
  assert.strictEqual(config.identifier, 'com.expo.demo');
  assert.deepStrictEqual(config.schemes, ['a', 'b']);
});

test('an app that names nothing still gets a usable identifier', () => {
  // Derived rather than absent, and deliberately recognisable: an app shipping
  // as com.basalt.<slug> should be able to tell that nobody chose it.
  const root = projectWith({'app.json': JSON.stringify({name: 'My App'})});
  const config = packageApp.readAppConfig(root);
  assert.strictEqual(config.identifier, 'com.basalt.my-app');
  assert.deepStrictEqual(config.schemes, []);
});

test('the Info.plist carries the identity macOS needs to notify', () => {
  const config = {
    name: 'The Demo',
    identifier: 'com.example.demo',
    schemes: ['demo', 'demo2'],
    version: '2.1.0',
  };
  const plist = packageApp.infoPlist(config, 'basalt_appkit');
  // The identifier is the whole point: without one UNUserNotificationCenter
  // raises rather than failing. See appkit/AppKitNotifications.mm.
  assert.match(plist, /<key>CFBundleIdentifier<\/key>\s*<string>com\.example\.demo<\/string>/);
  assert.match(plist, /<key>CFBundleExecutable<\/key>\s*<string>basalt_appkit<\/string>/);
  assert.match(plist, /<string>2\.1\.0<\/string>/);
  // Both schemes, so a link opens the app.
  assert.match(plist, /<string>demo<\/string>/);
  assert.match(plist, /<string>demo2<\/string>/);
});

test('a name with an ampersand in it does not produce broken XML', () => {
  const plist = packageApp.infoPlist(
    {name: 'Ben & Co', identifier: 'com.example.benco', schemes: [], version: '1.0.0'},
    'basalt_appkit',
  );
  assert.match(plist, /<string>Ben &amp; Co<\/string>/);
  assert.doesNotMatch(plist, /<string>Ben & Co<\/string>/);
});

test('packaging for macOS returns the executable inside the bundle', {
  skip: process.platform !== 'darwin' ? 'needs macOS, for codesign' : false,
}, () => {
  const root = projectWith({'app.json': JSON.stringify({name: 'demo'})});
  const binary = path.join(root, 'basalt_appkit');
  fs.writeFileSync(binary, '#!/bin/sh\nexit 0\n');
  fs.chmodSync(binary, 0o755);

  const out = path.join(root, 'build');
  const result = packageApp.packageApp({
    platform: 'macos',
    hostBinary: binary,
    outputDir: out,
    projectRoot: root,
  });

  // What is launched has to be the copy *inside* the bundle: NSBundle.mainBundle
  // comes from where the executable sits, so running the original would be
  // running an unbundled process with a bundle sitting beside it.
  assert.strictEqual(
    result.launchPath,
    path.join(out, 'demo.app', 'Contents', 'MacOS', 'basalt_appkit'),
  );
  assert.ok(fs.existsSync(path.join(out, 'demo.app', 'Contents', 'Info.plist')));
  assert.ok(fs.existsSync(result.launchPath));
});

test('packaging for Linux writes a desktop entry and launches the binary itself', () => {
  const root = projectWith({
    'app.json': JSON.stringify({name: 'demo', basalt: {identifier: 'com.example.demo', scheme: 'demo'}}),
  });
  const binary = path.join(root, 'basalt_gtk');
  fs.writeFileSync(binary, '');

  const out = path.join(root, 'build');
  const result = packageApp.packageApp({
    platform: 'linux',
    hostBinary: binary,
    outputDir: out,
    projectRoot: root,
  });

  // Unlike macOS, nothing about where the binary sits decides anything, so the
  // original is what runs.
  assert.strictEqual(result.launchPath, binary);
  const entry = fs.readFileSync(result.desktopPath, 'utf8');
  assert.match(entry, /^Name=demo$/m);
  // Compared as a string rather than as a pattern: a temporary directory's path
  // is full of backslashes on Windows, and a RegExp built from one is a regex
  // full of escapes. This test runs in the Windows job too, because the CLI is
  // one command with three names.
  assert.ok(
    entry.split('\n').includes(`Exec=${binary} %U`),
    `no Exec line for ${binary} in:\n${entry}`,
  );
  // The scheme, which is what makes a link open the app.
  assert.match(entry, /^MimeType=x-scheme-handler\/demo;$/m);
});

test('packaging for Windows changes nothing, because the host does it', () => {
  const root = projectWith({'app.json': JSON.stringify({name: 'demo'})});
  const binary = path.join(root, 'basalt_win32.exe');
  fs.writeFileSync(binary, '');
  const result = packageApp.packageApp({
    platform: 'windows',
    hostBinary: binary,
    outputDir: path.join(root, 'build'),
    projectRoot: root,
  });
  // A Start Menu shortcut carrying an AppUserModelID needs IPropertyStore,
  // which is COM; win32/Win32Packaging.h does it at startup instead.
  assert.strictEqual(result.launchPath, binary);
  assert.strictEqual(result.appPath, undefined);
  assert.strictEqual(result.desktopPath, undefined);
});

// --- Capability packages ----------------------------------------------------
//
// A package that ships native code says so in its own manifest, and the build
// reads that rather than the CLI knowing its name. This is the mechanism that
// lets a capability live outside core; see
// openspec/changes/split-optional-capabilities-into-packages.

function appWith(dependencies, packages) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-packages-'));
  fs.writeFileSync(
    path.join(root, 'package.json'),
    JSON.stringify({name: 'an-app', dependencies}),
  );
  for (const [name, manifest] of Object.entries(packages)) {
    const dir = path.join(root, 'node_modules', name);
    fs.mkdirSync(dir, {recursive: true});
    fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify(manifest));
    if (typeof manifest?.basalt?.native === 'string' && manifest.present !== false) {
      const target = path.join(dir, manifest.basalt.native);
      fs.mkdirSync(path.dirname(target), {recursive: true});
      fs.writeFileSync(target, '# native\n');
    }
  }
  return root;
}

// Codegen for the app's own modules. A third-party native module ships a
// spec and a `codegenConfig`, and until this existed nothing generated the
// C++ interface for one, which docs/backlog/ecosystem.md called the largest
// unknown in the project. The scan below only decides whether running codegen
// is worth the seconds; React Native's script finds the modules itself.
test('a dependency shipping a codegen spec is found, and one without is not', () => {
  const root = appWith(
    {'@react-native-async-storage/async-storage': '*', 'left-pad': '*'},
    {
      '@react-native-async-storage/async-storage': {
        name: '@react-native-async-storage/async-storage',
        codegenConfig: {name: 'AsyncStorageSpec', type: 'modules', jsSrcsDir: 'src'},
      },
      'left-pad': {name: 'left-pad'},
    },
  );
  assert.deepEqual(desktop.packagesWithSpecs(root), [
    '@react-native-async-storage/async-storage',
  ]);
});

test('an app whose dependencies ship no spec runs no codegen', () => {
  // The common case, and it has to cost nothing: codegen is seconds, and most
  // apps have no module with a spec at all.
  const root = appWith({'left-pad': '*'}, {'left-pad': {name: 'left-pad'}});
  assert.deepEqual(desktop.packagesWithSpecs(root), []);
  assert.equal(
    desktop.appCodegen(root, path.join(root, 'nowhere'), root, process.env),
    null,
    'and no script is looked for either',
  );
});

test('a codegen spec that generated nothing fails loudly', () => {
  // Judged by what it produced rather than by its exit status, the way
  // bootstrap.sh judges the same script. A silent failure here would be a
  // host built without a module the app asked for, failing at the first call
  // with "TurboModuleRegistry.getEnforcing" and no clue why.
  const root = appWith(
    {'thing-with-a-spec': '*'},
    {
      'thing-with-a-spec': {
        name: 'thing-with-a-spec',
        codegenConfig: {name: 'ThingSpec', type: 'modules', jsSrcsDir: 'src'},
      },
    },
  );
  const rn = path.join(root, 'react-native');
  fs.mkdirSync(path.join(rn, 'scripts'), {recursive: true});
  // A script that does nothing and says it succeeded.
  fs.writeFileSync(path.join(rn, 'scripts', 'generate-codegen-artifacts.js'), 'process.exit(0);\n');
  assert.throws(
    () => desktop.appCodegen(root, rn, root, process.env),
    /codegen produced nothing/,
  );
});

test('a package declaring native code is discovered by its manifest', () => {
  const root = appWith(
    {'basalt-notifications': '*', 'left-pad': '*'},
    {
      'basalt-notifications': {
        name: 'basalt-notifications',
        basalt: {native: 'native/CMakeLists.txt'},
      },
      'left-pad': {name: 'left-pad'},
    },
  );
  const found = desktop.capabilityPackages(root);
  assert.equal(found.length, 1, 'only the package declaring native code');
  assert.ok(found[0].endsWith('basalt-notifications'));
});

// A capability package compiles into the same binary, so its compiler errors
// arrive looking exactly like the platform's own -- a path, in a node_modules
// directory nobody was thinking about. The build cannot say which package
// broke it, because the output is streamed rather than captured, but it can
// say what was in it.
test('a failed build names the packages that contributed native code', () => {
  const root = appWith(
    {'basalt-notifications': '*'},
    {
      'basalt-notifications': {
        name: 'basalt-notifications',
        basalt: {native: 'native/CMakeLists.txt'},
      },
    },
  );

  const explained = desktop.explainContributedFailure(root, new Error('cmake --build failed'));
  assert.match(explained.message, /cmake --build failed/, 'the original error survives');
  assert.match(explained.message, /basalt-notifications/);
  assert.match(explained.message, /1 contributor:/, 'singular for one');
});

test('a failed build with no contributing packages says nothing extra', () => {
  const root = appWith({'left-pad': '*'}, {'left-pad': {name: 'left-pad'}});
  const original = new Error('cmake --build failed');

  // The same error object, not a copy that happens to read the same: there is
  // nothing to add, and wrapping it would lose its stack for no reason.
  assert.equal(desktop.explainContributedFailure(root, original), original);
});

test('a package that declares native code and has none fails the build early', () => {
  // Rather than a host quietly built without the capability, which fails later
  // and further away -- at `requireNativeModule`, in JavaScript, at runtime.
  const root = appWith(
    {'basalt-core-ghost': '*'},
    {
      'basalt-core-ghost': {
        name: 'basalt-core-ghost',
        basalt: {native: 'native/CMakeLists.txt'},
        present: false,
      },
    },
  );
  assert.throws(() => desktop.capabilityPackages(root), /does not exist/);
});

test('a transitive dependency does not contribute native code on its own', () => {
  // Installed, declaring native code, and not asked for by the app. Compiling
  // C++ into the host binary is not something a dependency of a dependency
  // should be able to arrange.
  const root = appWith(
    {'left-pad': '*'},
    {
      'left-pad': {name: 'left-pad'},
      'basalt-core-sneaky': {
        name: 'basalt-core-sneaky',
        basalt: {native: 'native/CMakeLists.txt'},
      },
    },
  );
  assert.deepEqual(desktop.capabilityPackages(root), []);
});

// --- The app's own native modules -------------------------------------------
//
// `<projectRoot>/modules/*` is where Expo's autolinking looks for a module the
// app wrote and never published. A desktop half there is declared by being
// there, because a local module has no manifest to declare it in.

function appWithLocalModules(modules) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-local-modules-'));
  fs.writeFileSync(path.join(root, 'package.json'), JSON.stringify({name: 'an-app'}));
  for (const [name, files] of Object.entries(modules)) {
    for (const file of files) {
      const target = path.join(root, 'modules', name, file);
      fs.mkdirSync(path.dirname(target), {recursive: true});
      fs.writeFileSync(target, '# native\n');
    }
  }
  return root;
}

test("a local module with a native/CMakeLists.txt is the app's own capability", () => {
  const root = appWithLocalModules({
    'kino-process': ['expo-module.config.json', 'native/CMakeLists.txt'],
  });
  assert.deepEqual(desktop.localNativeModules(root), [
    path.join(root, 'modules', 'kino-process'),
  ]);
});

test('a local module with no desktop half contributes nothing', () => {
  // The shape every Expo local module starts as: an iOS half, an Android half,
  // and nothing for a desktop. It must not break the build, and it must not be
  // claimed as contributing either.
  const root = appWithLocalModules({
    'kino-audio': ['expo-module.config.json', 'ios/KinoAudioModule.swift'],
  });
  assert.deepEqual(desktop.localNativeModules(root), []);
});

test('a local module with no desktop half is said out loud', () => {
  // Contributing nothing is right; contributing nothing *quietly* is how the
  // gap is found at the first render, as `Cannot find native module`, which
  // names the module and not the reason. kino's kino-process is this exact
  // shape.
  const root = appWithLocalModules({
    'kino-audio': ['expo-module.config.json', 'ios/KinoAudioModule.swift'],
    'kino-process': ['expo-module.config.json', 'apple/KinoProcessModule.swift'],
  });
  assert.deepEqual(desktop.localModulesMissingDesktop(root), [
    'kino-audio (ios)',
    'kino-process (apple)',
  ]);
  const note = desktop
    .optionalNativeModules(root, 'macos')
    .notes.find(n => n.includes('no desktop half'));
  assert.ok(note, 'the configure said nothing about an unfinished module');
  assert.ok(note.includes('kino-audio'), note);
  assert.ok(note.includes('Cannot find native module'), 'the note does not name the symptom');
});

test('a finished local module is not reported as missing one', () => {
  const root = appWithLocalModules({
    'kino-audio': [
      'expo-module.config.json',
      'ios/KinoAudioModule.swift',
      'native/CMakeLists.txt',
    ],
  });
  assert.deepEqual(desktop.localModulesMissingDesktop(root), []);
  assert.ok(
    !desktop
      .optionalNativeModules(root, 'macos')
      .notes.some(n => n.includes('no desktop half')),
  );
});

test('a directory under modules/ that is not an Expo module is nobody business', () => {
  // Named by what is there rather than by what is missing: without an
  // expo-module.config.json there is no module anybody forgot to finish, and a
  // note about one would be this platform inventing a convention.
  const root = appWithLocalModules({
    scratch: ['ios/Whatever.swift'],
    notes: ['README.md'],
  });
  assert.deepEqual(desktop.localModulesMissingDesktop(root), []);
});

test('an app with no modules directory is not an error', () => {
  const root = appWithLocalModules({});
  assert.deepEqual(desktop.localNativeModules(root), []);
});

test("the app's own modules are configured alongside its packages", () => {
  // Both lists reach CMake through the one -D, because the host's loop over
  // BASALT_PACKAGES does not care which of the two a directory came from.
  const root = appWithLocalModules({
    'kino-process': ['native/CMakeLists.txt'],
    'kino-audio': ['native/CMakeLists.txt'],
  });
  const packages = desktop.optionalNativeModules(root, 'macos').args.filter(arg =>
    arg.startsWith('-DBASALT_PACKAGES='),
  );
  assert.equal(packages.length, 1);
  // Sorted, so that two machines configure the same build: readdir order is the
  // filesystem's and CMake compiles in the order it is given.
  assert.equal(
    packages[0],
    `-DBASALT_PACKAGES=${[
      path.join(root, 'modules', 'kino-audio'),
      path.join(root, 'modules', 'kino-process'),
    ]
      .map(dir => dir.split(path.sep).join('/'))
      .join(';')}`,
  );
});

test("a compiler error names the app's own module as a contributor", () => {
  // The whole point of the note: an error with `modules/kino-process` in the
  // path reads exactly like one from the platform itself.
  const root = appWithLocalModules({'kino-process': ['native/CMakeLists.txt']});
  const explained = desktop.explainContributedFailure(root, new Error('cmake --build failed'));
  assert.match(explained.message, /kino-process/);
});

// --------------------------------------------------------------------------
// `init`
// --------------------------------------------------------------------------
//
// The command that puts this package into somebody else's app, which is the
// one place a mistake lands in a repository that is not ours. Run against a
// real temporary directory rather than a mocked filesystem: what is being
// tested is what it writes.

const init = require(path.join(DIST, 'cli/init.js')).init;

function scratchApp(contents) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-init-'));
  for (const [name, body] of Object.entries(contents)) {
    fs.writeFileSync(path.join(dir, name), body);
  }
  return dir;
}

const EXPO_APP = {
  'package.json': JSON.stringify({
    name: 'my-app',
    version: '1.0.0',
    dependencies: {expo: '^54.0.0', 'react-native': '0.87.1'},
  }),
  'metro.config.js':
    "const {getDefaultConfig} = require('expo/metro-config');\n\n" +
    'const config = getDefaultConfig(__dirname);\n\n' +
    'module.exports = config;\n',
};

function manifestOf(dir) {
  return JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
}

test('init configures an app that has none', () => {
  const dir = scratchApp(EXPO_APP);
  const result = init(dir);
  assert.equal(result.ok, true);

  const manifest = manifestOf(dir);
  assert.ok(manifest.dependencies['basalt-core'] != null);
  assert.ok(manifest.devDependencies['@react-native/metro-config'] != null);
  assert.ok(manifest.devDependencies['@react-native-community/cli'] != null);
  for (const platform of ['linux', 'macos', 'windows']) {
    assert.equal(manifest.scripts[platform], `react-native run-${platform}`);
  }

  const metro = fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8');
  assert.match(metro, /withDesktopPlatforms/);
  assert.match(metro, /module\.exports = withDesktopPlatforms\(config\);/);
  // What was already in the file is still in it, and so is its last newline:
  // a command that reformats a file it was asked to edit one line of is a
  // command people stop trusting.
  assert.match(metro, /expo\/metro-config/);
  assert.ok(metro.endsWith('\n'));
});

test('init pins itself to a real version, from either layout', () => {
  const dir = scratchApp(EXPO_APP);
  init(dir);
  // Not '*'. It reads its own package.json by walking up, because this file
  // runs from dist/cli once built and cli/ in a checkout, and any fixed number
  // of `..` is wrong in one of the two.
  assert.match(manifestOf(dir).dependencies['basalt-core'], /^\^\d/);
});

test('init changes nothing the second time', () => {
  const dir = scratchApp(EXPO_APP);
  init(dir);
  const after = fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8');
  const manifest = JSON.stringify(manifestOf(dir));

  const again = init(dir);
  assert.equal(again.ok, true);
  assert.ok(again.steps.every(([, step]) => step.state === 'done'));
  assert.equal(fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8'), after);
  assert.equal(JSON.stringify(manifestOf(dir)), manifest);
});

test('init refuses a directory that is not an app, and writes nothing', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-init-'));
  const result = init(dir);
  assert.equal(result.ok, false);
  assert.match(result.reason, /no package\.json/);
  assert.deepEqual(fs.readdirSync(dir), []);
});

test('init refuses an app that is not a React Native one', () => {
  const dir = scratchApp({
    'package.json': JSON.stringify({name: 'x', version: '1.0.0', dependencies: {lodash: '*'}}),
  });
  const result = init(dir);
  assert.equal(result.ok, false);
  assert.match(result.reason, /neither react-native nor expo/);
  // Untouched, rather than half-configured.
  assert.equal(manifestOf(dir).devDependencies, undefined);
});

test('init reports a metro config it cannot safely edit', () => {
  const dir = scratchApp({
    'package.json': JSON.stringify({
      name: 'x',
      version: '1.0.0',
      dependencies: {'react-native': '0.87.1'},
    }),
    'metro.config.ts': 'module.exports = {};\n',
  });
  const result = init(dir);
  assert.equal(result.ok, true);
  const [name, step] = result.steps.find(([label]) => label === 'metro config');
  assert.equal(name, 'metro config');
  assert.equal(step.state, 'blocked');
  assert.match(step.message, /metro\.config\.ts/);
  // And it did not rewrite the TypeScript config it just said it could not edit.
  assert.equal(fs.readFileSync(path.join(dir, 'metro.config.ts'), 'utf8'), 'module.exports = {};\n');
});

// An app with no metro.config.js at all, which is what a stock
// `create-expo-app --template blank` is: Expo's default is implicit, and an
// app only grows the file when it has something to say. Every fixture above
// hands init a config to edit, which is how the command came to report by
// hand the single step it exists to do -- found by running it against a real
// create-expo-app rather than by reading it.
test('init writes a metro config for an app that has none', () => {
  const dir = scratchApp({
    'package.json': JSON.stringify({
      name: 'my-app',
      version: '1.0.0',
      dependencies: {expo: '^54.0.0'},
    }),
  });
  const result = init(dir);
  assert.equal(result.ok, true);

  const [, step] = result.steps.find(([label]) => label === 'metro config');
  assert.equal(step.state, 'changed');

  const metro = fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8');
  assert.match(metro, /withDesktopPlatforms/);
  assert.match(metro, /module\.exports = withDesktopPlatforms\(getDefaultConfig\(__dirname\)\);/);
  // Expo's defaults, because this app is an Expo app: expo/metro-config reads
  // app.json and the Expo plugins, and @react-native/metro-config does not.
  assert.match(metro, /require\('expo\/metro-config'\)/);
  assert.ok(metro.endsWith('\n'));
});

test('init writes a bare React Native app the React Native defaults', () => {
  const dir = scratchApp({
    'package.json': JSON.stringify({
      name: 'my-app',
      version: '1.0.0',
      dependencies: {'react-native': '0.87.1'},
    }),
  });
  init(dir);

  const metro = fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8');
  assert.match(metro, /require\('@react-native\/metro-config'\)/);
  // Not `/expo/`, which `module.exports` contains.
  assert.doesNotMatch(metro, /expo\/metro-config/);
});

// And what it writes is what it can read back: a second run reports the
// config as already wrapped rather than writing a second one.
test('init leaves the metro config it wrote alone', () => {
  const dir = scratchApp({
    'package.json': JSON.stringify({
      name: 'my-app',
      version: '1.0.0',
      dependencies: {expo: '^54.0.0'},
    }),
  });
  init(dir);
  const written = fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8');

  const again = init(dir);
  const [, step] = again.steps.find(([label]) => label === 'metro config');
  assert.equal(step.state, 'done');
  assert.equal(fs.readFileSync(path.join(dir, 'metro.config.js'), 'utf8'), written);
});

// `npx basalt-core init` is how the README spells it, and `init` is
// the verb rather than the directory to configure. The command used to
// resolve ./init, find no package.json there, and refuse to configure the app
// it was standing in -- which is every invocation the documentation gives.
test('the init verb is not mistaken for a directory', () => {
  const dir = scratchApp(EXPO_APP);
  const cli = path.join(DIST, 'cli/init.js');
  const run = (args) =>
    require('node:child_process').spawnSync(process.execPath, [cli, ...args], {
      cwd: dir,
      encoding: 'utf8',
    });

  const withVerb = run(['init']);
  assert.equal(withVerb.status, 0, withVerb.stderr);
  assert.match(withVerb.stdout, /metro config/);

  // And a directory argument still works, which is what the verb must not
  // have taken away.
  const elsewhere = scratchApp(EXPO_APP);
  const withPath = run(['init', elsewhere]);
  assert.equal(withPath.status, 0, withPath.stderr);
  assert.match(
    fs.readFileSync(path.join(elsewhere, 'metro.config.js'), 'utf8'),
    /withDesktopPlatforms/,
  );
});

// The host packages carry the `run-<desktop>` commands -- React Native's CLI
// reads a react-native.config.js out of every dependency, and they live beside
// the host they need rather than in core. So an app given core alone has no
// desktop commands at all, while `init` signs off by telling the person to run
// one. Found by installing the tarballs by hand during verification, which is
// exactly what hid it.
test('init adds a host package per desktop', () => {
  const dir = scratchApp(EXPO_APP);
  init(dir);

  const manifest = manifestOf(dir);
  for (const host of [
    'basalt-gtk',
    'basalt-appkit',
    'basalt-win32',
  ]) {
    assert.ok(manifest.dependencies[host] != null, `${host} is a dependency`);
  }
  // The same version as core: they share a C++ ABI with the host.
  assert.equal(
    manifest.dependencies['basalt-gtk'],
    manifest.dependencies['basalt-core'],
  );
});

// All three by default, because package.json is committed and which desktops
// an app builds for is the project's business rather than that of whoever ran
// the command. An app that wants fewer says so.
test('app.json narrows which desktops are installed', () => {
  const dir = scratchApp({
    ...EXPO_APP,
    'app.json': JSON.stringify({name: 'my-app', basalt: {desktops: ['macos']}}),
  });
  init(dir);

  const manifest = manifestOf(dir);
  assert.ok(manifest.dependencies['basalt-appkit'] != null);
  assert.equal(manifest.dependencies['basalt-gtk'], undefined);
  assert.equal(manifest.dependencies['basalt-win32'], undefined);
});

// A typo would otherwise install one package fewer and fail much later, at the
// command that is missing -- the failure this step exists to prevent.
test('a misspelled desktop is reported rather than ignored', () => {
  const dir = scratchApp({
    ...EXPO_APP,
    'app.json': JSON.stringify({name: 'my-app', basalt: {desktops: ['mac']}}),
  });
  const result = init(dir);

  const found = result.steps.find(([label]) => label === 'desktops');
  assert.ok(found != null, 'the bad field is reported');
  assert.equal(found[1].state, 'blocked');
  assert.match(found[1].message, /mac/);

  // And it fell back to all three rather than to none, so the app is still
  // configured while the person fixes the field.
  assert.ok(manifestOf(dir).dependencies['basalt-gtk'] != null);
});

// `doctor`
//
// The machine checks take their "is this program here" question as a
// parameter, so the interesting cases -- a missing cmake, a Linux box with no
// GTK headers -- are testable from a Mac. Asking the real PATH would make
// these tests say different things on different machines, which is the one
// thing a test of a diagnostic must not do.

const doctorCli = require(path.join(DIST, 'cli/doctor.js'));

const VERSIONS = path.join(
  __dirname,
  '..',
  'packages',
  'basalt-core',
  'supported-versions.json',
);

function stateOf(steps, name) {
  const found = steps.find(([label]) => label === name);
  return found == null ? null : found[1].state;
}

test('doctor reports a missing build tool and does not pass it', () => {
  const steps = doctorCli.checkBuildTools(program => program !== 'ninja');
  assert.equal(stateOf(steps, 'cmake'), 'done');
  assert.equal(stateOf(steps, 'ninja'), 'blocked');
  const [, ninja] = steps.find(([name]) => name === 'ninja');
  assert.match(ninja.message, /ninja-build/, 'says how to install it');
});

test('doctor does not claim a desktop it cannot check', () => {
  const steps = doctorCli.checkDesktop('macos', ['linux', 'macos', 'windows'], () => true);
  // Neither passing nor failing: a Mac cannot answer for GTK's headers, and
  // saying either would be worse than saying nothing.
  assert.equal(stateOf(steps, 'linux'), 'unchecked');
  assert.equal(stateOf(steps, 'windows'), 'unchecked');
  assert.equal(stateOf(steps, 'command line tools'), 'done');
});

test('doctor checks GTK on Linux and says how to get it', () => {
  const steps = doctorCli.checkDesktop('linux', ['linux'], () => false);
  assert.equal(stateOf(steps, 'gtk4'), 'blocked');
  const [, gtk] = steps.find(([name]) => name === 'gtk4');
  assert.match(gtk.message, /libgtk-4-dev/);
  assert.equal(stateOf(steps, 'clang'), 'blocked');
});

test('the entry file comes from package.json main, not from index.js', () => {
  // An expo-router app. Assuming index.js failed the release bundle after the
  // whole host had been built, which is the worst place to learn it.
  const dir = scratchApp({'package.json': JSON.stringify({main: 'expo-router/entry'})});
  const entry = path.join(dir, 'node_modules', 'expo-router');
  fs.mkdirSync(entry, {recursive: true});
  fs.writeFileSync(path.join(entry, 'package.json'), JSON.stringify({name: 'expo-router'}));
  fs.writeFileSync(path.join(entry, 'entry.js'), '');

  assert.equal(
    desktop.appEntryFile(dir),
    path.join('node_modules', 'expo-router', 'entry.js'),
    'resolved into node_modules and made relative to the app',
  );
});

test('the entry file falls back to index.js, and takes a path as written', () => {
  // React Native's own template declares no main at all.
  assert.equal(desktop.appEntryFile(scratchApp({'package.json': '{}'})), 'index.js');
  // Not an app. Metro should be the one to complain, not this.
  assert.equal(desktop.appEntryFile(scratchApp({})), 'index.js');
  // A relative path is already an answer and is not resolved.
  assert.equal(
    desktop.appEntryFile(scratchApp({'package.json': JSON.stringify({main: './src/main.js'})})),
    path.join('src', 'main.js'),
  );
  // A specifier that resolves to nothing is returned as written, so the error
  // a reader gets names their entry rather than our resolution.
  assert.equal(
    desktop.appEntryFile(scratchApp({'package.json': JSON.stringify({main: 'index.js'})})),
    'index.js',
  );
});

test('doctor blocks on a missing C++ library and says how to get it', () => {
  // Nothing on the path, nothing on disk: every library is missing, which is
  // the state a fresh Mac with only cmake and ninja was actually in.
  const steps = doctorCli.checkCxxLibraries('macos', () => false, () => false, {});
  assert.equal(stateOf(steps, 'glog'), 'blocked');
  const [, glog] = steps.find(([name]) => name === 'glog');
  assert.match(glog.message, /brew install glog/, 'says how to install it');
  assert.match(glog.message, /CMake stops/, 'and why it matters');
  // The release run that prompted this died on exactly this library.
  for (const name of ['boost', 'fmt', 'double-conversion', 'openssl']) {
    assert.equal(stateOf(steps, name), 'blocked', name);
  }
});

test('doctor does not ask a Mac for curl, which macOS ships', () => {
  const mac = doctorCli.checkCxxLibraries('macos', () => false, () => false, {});
  assert.equal(
    mac.find(([name]) => name === 'curl'),
    undefined,
    'not even as a blocked step',
  );
  const linux = doctorCli.checkCxxLibraries('linux', () => false, () => false, {});
  assert.equal(stateOf(linux, 'curl'), 'blocked');
  const [, curl] = linux.find(([name]) => name === 'curl');
  assert.match(curl.message, /libcurl4-openssl-dev/);
});

test('doctor takes a header as proof where pkg-config has no answer', () => {
  // Boost ships no .pc file anywhere, and Homebrew's double-conversion ships
  // none either, so a header on disk has to be enough or those two would
  // report missing on a machine that can build.
  //
  // The path is built with path.join rather than written out, because this
  // test passes 'linux' from whatever machine is running it and the check
  // joins paths with the host's separator. A literal '/usr/include/...' here
  // passed on Linux and macOS and failed the Windows shard.
  const header = path.join('/usr/include', 'boost', 'version.hpp');
  const steps = doctorCli.checkCxxLibraries('linux', () => false, file => file === header, {});
  assert.equal(stateOf(steps, 'boost'), 'done');
  const [, boost] = steps.find(([name]) => name === 'boost');
  // The message is the path it found, compared as a path rather than matched
  // against a pattern with separators in it -- the same trap one line up.
  assert.equal(boost.message, header, 'and says where it found it');
  assert.equal(stateOf(steps, 'fmt'), 'blocked', 'the others are still missing');
});

test('doctor looks for Windows libraries where vcpkg puts them', () => {
  const header = path.join('C:', 'vcpkg', 'installed', 'x64-windows', 'include', 'glog', 'logging.h');
  const steps = doctorCli.checkCxxLibraries('windows', () => false, file => file === header, {
    VCPKG_INSTALLATION_ROOT: path.join('C:', 'vcpkg'),
  });
  assert.equal(stateOf(steps, 'glog'), 'done');
  const [, fmt] = steps.find(([name]) => name === 'fmt');
  assert.match(fmt.message, /vcpkg install/, 'and tells a Windows user to use vcpkg');
});

test('doctor reports an unsupported React Native with what is supported', () => {
  const dir = scratchApp({'package.json': JSON.stringify({name: 'x'})});
  fs.mkdirSync(path.join(dir, 'node_modules', 'react-native'), {recursive: true});
  fs.writeFileSync(
    path.join(dir, 'node_modules', 'react-native', 'package.json'),
    JSON.stringify({name: 'react-native', version: '0.71.0'}),
  );

  const outcome = doctorCli.checkReactNative(dir, VERSIONS);
  assert.equal(outcome.state, 'blocked');
  assert.match(outcome.message, /0\.71\.0/, 'the version it found');
  assert.match(outcome.message, /0\.87/, 'and one that is supported');
});

test('doctor accepts a React Native that is supported', () => {
  const dir = scratchApp({'package.json': JSON.stringify({name: 'x'})});
  fs.mkdirSync(path.join(dir, 'node_modules', 'react-native'), {recursive: true});
  fs.writeFileSync(
    path.join(dir, 'node_modules', 'react-native', 'package.json'),
    JSON.stringify({name: 'react-native', version: '0.87.1'}),
  );

  assert.equal(doctorCli.checkReactNative(dir, VERSIONS).state, 'done');
});

// The website renders its version matrix straight out of this file, so the
// fields that table reads are part of the file's shape rather than notes
// somebody left. Without this a field could be dropped and the only symptom
// would be a blank column on a published page.
test('the version table carries what the published matrix reads', () => {
  const table = JSON.parse(fs.readFileSync(VERSIONS, 'utf8'));

  assert.ok(table.supported.length > 0, 'something has to be supported');
  for (const entry of table.supported) {
    assert.equal(
      typeof entry.fastRefresh,
      'boolean',
      `${entry.reactNative} does not say whether it has Fast Refresh`,
    );
    assert.match(entry.verified ?? '', /^\d+\.\d+\.\d+/, `${entry.reactNative} names no release it was verified on`);
    assert.ok(entry.notes, `${entry.reactNative} has no note for somebody choosing a version`);
  }
  for (const entry of table['known-unsupported']) {
    assert.ok(entry.why, `${entry.reactNative} does not say why not`);
  }
});

test('doctor names a host package that is a dependency but not installed', () => {
  const dir = scratchApp(EXPO_APP);
  const steps = doctorCli.checkHostPackages(dir, ['macos']);
  assert.equal(stateOf(steps, 'basalt-appkit'), 'blocked');
  const [, host] = steps[0];
  assert.match(host.message, /run-macos/, 'says what is missing, not just what');
});

test('doctor changes nothing in an app it has never configured', () => {
  const dir = scratchApp({
    'package.json': JSON.stringify({name: 'x', dependencies: {expo: '^54.0.0'}}),
  });
  const before = fs.readFileSync(path.join(dir, 'package.json'), 'utf8');

  const result = doctorCli.doctor(dir, VERSIONS);
  assert.equal(result.ok, false, 'an app with nothing installed is not ready');
  assert.equal(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'), before);
  assert.ok(!fs.existsSync(path.join(dir, 'metro.config.js')), 'and wrote no config');

  // And what it would do is phrased as such, because a read-only command that
  // reports "added" is the one thing it must never say.
  const [, deps] = result.steps.find(([name]) => name === 'dependencies');
  assert.match(deps.message, /would add/);
});

test('doctor refuses a directory that is not an app', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-doctor-'));
  const result = doctorCli.doctor(dir, VERSIONS);
  assert.equal(result.ok, false);
  assert.match(result.reason, /no package.json/);
});

// ---------------------------------------------------------------------------
// package-macos: what a release .app needs that a development one does not.
// The steps that run otool, install_name_tool and codesign are exercised by
// packaging a real app; what is checked here is the parsing they act on.

const release = require(path.join(DIST, 'cli/releaseMacos.js'));

test('the icon, resources and entitlements come from app.json basalt.*', () => {
  const root = projectWith({
    'app.json': JSON.stringify({
      name: 'demo',
      expo: {icon: './assets/phone-icon.png'},
      basalt: {
        icon: './assets/desktop-icon.png',
        resources: {'bin/tool': './vendor/tool'},
        entitlements: './entitlements.plist',
      },
    }),
  });
  const config = packageApp.readAppConfig(root);
  // The desktop icon wins: a phone icon is drawn for a mask the desktop has not got.
  assert.strictEqual(config.icon, './assets/desktop-icon.png');
  assert.deepStrictEqual(config.resources, {'bin/tool': './vendor/tool'});
  assert.strictEqual(config.entitlements, './entitlements.plist');
});

test('an app with no icon gets no CFBundleIconFile, and one with an icon names AppIcon', () => {
  const bare = packageApp.readAppConfig(projectWith({'app.json': '{"name":"demo"}'}));
  assert.ok(!packageApp.infoPlist(bare, 'basalt_appkit').includes('CFBundleIconFile'));
  const withIcon = {...bare, icon: './icon.png'};
  assert.match(
    packageApp.infoPlist(withIcon, 'basalt_appkit'),
    /<key>CFBundleIconFile<\/key>\s*<string>AppIcon<\/string>/,
  );
});

test('the iconset has the ten files iconutil expects', () => {
  const entries = packageApp.iconsetEntries();
  assert.strictEqual(entries.length, 10);
  assert.deepStrictEqual(entries.slice(0, 2), [
    {file: 'icon_16x16.png', pixels: 16},
    {file: 'icon_16x16@2x.png', pixels: 32},
  ]);
  assert.deepStrictEqual(entries[entries.length - 1], {file: 'icon_512x512@2x.png', pixels: 1024});
});

test('a packaged launch finds its module in app.identity.json', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-identity-'));
  const config = packageApp.readAppConfig(projectWith({'app.json': '{"name":"demo"}'}));
  const written = packageApp.writeIdentity(path.join(dir, 'main.jsbundle.js'), config, 'main');
  assert.strictEqual(JSON.parse(fs.readFileSync(written, 'utf8')).module, 'main');
  // A development run passes the module on the command line and records none.
  const plain = packageApp.writeIdentity(path.join(dir, 'main.jsbundle.js'), config);
  assert.ok(!('module' in JSON.parse(fs.readFileSync(plain, 'utf8'))));
});

// JavaScript updates (openspec/changes/add-js-updates). An update runs only on
// the native code it was built for, which packaging records as a fingerprint,
// and only for an app that opted in with both an address and a key.

/** An app whose dependencies are the platform's own packages, at fixed versions. */
function runtimeApp(extra = {}) {
  const deps = {'react-native': '0.87.0', 'basalt-core': '0.2.16', 'basalt-appkit': '0.2.16', ...extra};
  const root = appWith(
    Object.fromEntries(Object.keys(deps).map(name => [name, '*'])),
    Object.fromEntries(Object.entries(deps).map(([name, version]) => [name, {name, version}])),
  );
  fs.writeFileSync(path.join(root, 'App.tsx'), 'export default () => null;\n');
  return root;
}

test('the runtime fingerprint does not change when only JavaScript does', () => {
  const root = runtimeApp();
  const before = desktop.runtimeFingerprint(root, 'macos');
  fs.writeFileSync(path.join(root, 'App.tsx'), 'export default () => "changed";\n');
  fs.mkdirSync(path.join(root, 'assets'), {recursive: true});
  fs.writeFileSync(path.join(root, 'assets', 'logo.png'), 'png');
  assert.strictEqual(desktop.runtimeFingerprint(root, 'macos'), before);
});

test('the runtime fingerprint changes with any native input', () => {
  const root = runtimeApp();
  const base = desktop.runtimeFingerprint(root, 'macos');
  // Another desktop is other native code.
  assert.notStrictEqual(desktop.runtimeFingerprint(root, 'linux'), base);
  // A new React Native.
  const newerRn = runtimeApp({'react-native': '0.88.0'});
  assert.notStrictEqual(desktop.runtimeFingerprint(newerRn, 'macos'), base);
  // A capability package added.
  const withPackage = runtimeApp();
  fs.writeFileSync(
    path.join(withPackage, 'package.json'),
    JSON.stringify({name: 'an-app', dependencies: {'react-native': '*', 'basalt-core': '*', 'basalt-appkit': '*', 'basalt-notifications': '*'}}),
  );
  const notify = path.join(withPackage, 'node_modules', 'basalt-notifications');
  fs.mkdirSync(path.join(notify, 'native'), {recursive: true});
  fs.writeFileSync(path.join(notify, 'package.json'), JSON.stringify({name: 'basalt-notifications', version: '0.2.16', basalt: {native: 'native/CMakeLists.txt'}}));
  fs.writeFileSync(path.join(notify, 'native', 'CMakeLists.txt'), '# native\n');
  const packaged = desktop.runtimeFingerprint(withPackage, 'macos');
  assert.notStrictEqual(packaged, base);
  // A local native module added, then its source edited.
  const native = path.join(withPackage, 'modules', 'Thing', 'native');
  fs.mkdirSync(native, {recursive: true});
  fs.writeFileSync(path.join(native, 'CMakeLists.txt'), '# thing\n');
  fs.writeFileSync(path.join(native, 'Thing.cpp'), 'int thing() { return 1; }\n');
  const withModule = desktop.runtimeFingerprint(withPackage, 'macos');
  assert.notStrictEqual(withModule, packaged);
  fs.writeFileSync(path.join(native, 'Thing.cpp'), 'int thing() { return 2; }\n');
  assert.notStrictEqual(desktop.runtimeFingerprint(withPackage, 'macos'), withModule);
});

test('the runtime fingerprint is the same on either CPU', () => {
  // One desktop's bundle serves arm64 and x86_64, so one update must too.
  const root = runtimeApp();
  const here = desktop.runtimeFingerprint(root, 'macos');
  const arch = Object.getOwnPropertyDescriptor(process, 'arch');
  Object.defineProperty(process, 'arch', {value: process.arch === 'arm64' ? 'x64' : 'arm64'});
  try {
    assert.strictEqual(desktop.runtimeFingerprint(root, 'macos'), here);
  } finally {
    Object.defineProperty(process, 'arch', arch);
  }
});

test('a package records its runtime, when it was made, and an update opt-in only when declared in full', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-identity-'));
  const bundle = path.join(dir, 'main.jsbundle.js');
  const key = Buffer.alloc(32, 7).toString('base64');

  const opted = packageApp.readAppConfig(
    projectWith({'app.json': JSON.stringify({name: 'demo', basalt: {updates: {url: 'https://example.com/u/', publicKey: key}}})}),
  );
  const before = Date.now();
  const written = JSON.parse(fs.readFileSync(packageApp.writeIdentity(bundle, opted, 'main', 'abc123'), 'utf8'));
  assert.strictEqual(written.runtime, 'abc123');
  assert.ok(written.packagedAt >= before && written.packagedAt <= Date.now());
  assert.deepStrictEqual(written.updates, {url: 'https://example.com/u', publicKey: key});

  const plain = packageApp.readAppConfig(projectWith({'app.json': '{"name":"demo"}'}));
  assert.ok(!('updates' in JSON.parse(fs.readFileSync(packageApp.writeIdentity(bundle, plain), 'utf8'))));
});

test('half an update opt-in stops packaging and says which half is missing', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-identity-'));
  const bundle = path.join(dir, 'main.jsbundle.js');
  const config = updates => packageApp.readAppConfig(projectWith({'app.json': JSON.stringify({name: 'demo', basalt: {updates}})}));
  assert.throws(() => packageApp.writeIdentity(bundle, config({url: 'https://example.com/u'})), /a url but no publicKey/);
  assert.throws(() => packageApp.writeIdentity(bundle, config({publicKey: Buffer.alloc(32).toString('base64')})), /a publicKey but no url/);
  assert.throws(() => packageApp.writeIdentity(bundle, config({url: 'https://example.com/u', publicKey: 'c2hvcnQ='})), /32 bytes/);
  assert.throws(() => packageApp.writeIdentity(bundle, config({url: 'ftp://example.com', publicKey: Buffer.alloc(32).toString('base64')})), /http\(s\) address/);
  assert.ok(!fs.existsSync(path.join(dir, 'app.identity.json')), 'nothing written for a refused opt-in');
});

const publishUpdate = require(path.join(DIST, 'cli/publishUpdate.js'));
const updateSignature = require(path.join(DIST, 'cli/updateSignature.js'));

test('update-keys writes a private key that signs what its printed public key verifies', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-keys-'));
  const keyPath = path.join(dir, 'nested', 'app.pem');
  const {publicKey} = publishUpdate.makeUpdateKeys(keyPath);
  // Windows has no Unix permission bits to read back; the key is written with
  // mode 0600 there too, which Node maps to what NTFS can express.
  if (process.platform !== 'win32') {
    assert.strictEqual(fs.statSync(keyPath).mode & 0o777, 0o600, 'the private key is readable by its owner only');
  }
  assert.strictEqual(Buffer.from(publicKey, 'base64').length, 32);

  const message = Buffer.from('basalt-update 1\n');
  const signature = crypto.sign(null, message, crypto.createPrivateKey(fs.readFileSync(keyPath, 'utf8')));
  const raw = crypto.createPublicKey({
    key: {kty: 'OKP', crv: 'Ed25519', x: Buffer.from(publicKey, 'base64').toString('base64url')},
    format: 'jwk',
  });
  assert.ok(crypto.verify(null, message, raw, signature));
});

test('update-keys never overwrites a key', () => {
  const keyPath = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-keys-')), 'app.pem');
  publishUpdate.makeUpdateKeys(keyPath);
  const before = fs.readFileSync(keyPath, 'utf8');
  assert.throws(() => publishUpdate.makeUpdateKeys(keyPath), /already exists/);
  assert.strictEqual(fs.readFileSync(keyPath, 'utf8'), before);
});

/** A bundle directory as Metro leaves it: the bundle, an asset, and an Expo config. */
function bundleDirWith() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-bundle-'));
  fs.writeFileSync(path.join(dir, 'main.jsbundle.js'), 'globalThis.x = 1;\n');
  fs.mkdirSync(path.join(dir, 'assets', 'images'), {recursive: true});
  fs.writeFileSync(path.join(dir, 'assets', 'images', 'logo.png'), 'png bytes');
  fs.writeFileSync(path.join(dir, 'app.config.json'), '{}');
  return dir;
}

test("publish-update names the packaged app's runtime, signs every file, and writes them flat", () => {
  const app = runtimeApp();
  const keyPath = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-keys-')), 'app.pem');
  const {publicKey} = publishUpdate.makeUpdateKeys(keyPath);
  const out = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-updates-out-'));
  const runtime = desktop.runtimeFingerprint(app, 'macos');

  const manifest = publishUpdate.writeUpdate({
    bundleDir: bundleDirWith(),
    outDir: out,
    desktop: 'macos',
    runtime,
    privateKeyPem: fs.readFileSync(keyPath, 'utf8'),
    publicKey,
  });

  // The packaged app records the same fingerprint, so it takes this update.
  assert.strictEqual(manifest.runtime, runtime);
  const written = JSON.parse(fs.readFileSync(path.join(out, `macos-${runtime}.json`), 'utf8'));
  assert.deepStrictEqual(written, manifest);
  assert.deepStrictEqual(manifest.files.map(f => f.path), ['app.config.json', 'assets/images/logo.png', 'main.jsbundle.js']);

  // Flat, so a GitHub release can host them, and each the file it names.
  for (const file of manifest.files) {
    assert.ok(!file.url.includes('/'), `${file.url} is flat`);
    assert.strictEqual(updateSignature.sha512Hex(fs.readFileSync(path.join(out, file.url))), file.sha512);
  }

  // The signature covers the message the host rebuilds (the host's verifier is
  // checked against this signer in native/tests/test_update_manifest.cpp).
  const {signature, ...unsigned} = manifest;
  const raw = crypto.createPublicKey({
    key: {kty: 'OKP', crv: 'Ed25519', x: Buffer.from(publicKey, 'base64').toString('base64url')},
    format: 'jwk',
  });
  assert.ok(crypto.verify(null, updateSignature.updateMessage(unsigned), raw, Buffer.from(signature, 'base64')));
});

test("publish-update refuses a key that doesn't match the app's and writes nothing", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-keys-'));
  publishUpdate.makeUpdateKeys(path.join(dir, 'a.pem'));
  const {publicKey: other} = publishUpdate.makeUpdateKeys(path.join(dir, 'b.pem'));
  const out = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-updates-out-')), 'out');
  assert.throws(
    () =>
      publishUpdate.writeUpdate({
        bundleDir: bundleDirWith(),
        outDir: out,
        desktop: 'macos',
        runtime: 'r',
        privateKeyPem: fs.readFileSync(path.join(dir, 'a.pem'), 'utf8'),
        publicKey: other,
      }),
    /doesn't match the publicKey/,
  );
  assert.ok(!fs.existsSync(out), 'nothing written');
});

test("otool's listing is read as dependencies, not counting a library's own id", () => {
  const listing = [
    '/x/lib/libglog.1.dylib:',
    '\t/opt/homebrew/opt/glog/lib/libglog.1.dylib (compatibility version 1.0.0, current version 0.6.0)',
    '\t/opt/homebrew/opt/gflags/lib/libgflags.2.2.dylib (compatibility version 2.2.0, current version 2.2.2)',
    '\t/usr/lib/libc++.1.dylib (compatibility version 1.0.0, current version 1700.255.0)',
    '',
  ].join('\n');
  const deps = release.parseLinkedLibraries(listing, '/opt/homebrew/opt/glog/lib/libglog.1.dylib');
  assert.deepStrictEqual(deps, [
    '/opt/homebrew/opt/gflags/lib/libgflags.2.2.dylib',
    '/usr/lib/libc++.1.dylib',
  ]);
  assert.deepStrictEqual(deps.filter(d => !release.isSystemLibrary(d)), [
    '/opt/homebrew/opt/gflags/lib/libgflags.2.2.dylib',
  ]);
});

test("the rpaths are read out of otool's load commands", () => {
  const commands = [
    'Load command 30',
    '          cmd LC_RPATH',
    '      cmdsize 88',
    '         path /Users/me/app/.basalt/third_party/hermes-build/lib (offset 12)',
    'Load command 31',
    '          cmd LC_RPATH',
    '      cmdsize 48',
    '         path @executable_path/../Frameworks (offset 12)',
  ].join('\n');
  assert.deepStrictEqual(release.parseRpaths(commands), [
    '/Users/me/app/.basalt/third_party/hermes-build/lib',
    '@executable_path/../Frameworks',
  ]);
});

test('basalt.resources cannot write outside the app', () => {
  const root = projectWith({'tool': 'x'});
  const resourcesDir = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-resources-'));
  assert.throws(() => release.copyResources(root, {'../escape': './tool'}, resourcesDir), /outside/);
  assert.deepStrictEqual(release.copyResources(root, {'bin/tool': './tool'}, resourcesDir), ['bin/tool']);
  assert.ok(fs.existsSync(path.join(resourcesDir, 'bin', 'tool')));
});

test("every basalt-core module a host package's commands load is one basalt-core exports", () => {
  // In this repository `shared()` finds core by path, so a missing export only
  // shows in an installed app -- where every command of that package then fails
  // to load. publish-update shipped that way until a trial in a real app.
  const {exports: exported} = JSON.parse(fs.readFileSync(path.join(REPO, 'packages/basalt-core/package.json'), 'utf8'));
  for (const host of ['basalt-appkit', 'basalt-gtk', 'basalt-win32']) {
    const dir = path.join(REPO, 'packages', host, 'cli');
    for (const file of fs.readdirSync(dir).filter(f => f.endsWith('.js'))) {
      for (const [, subpath] of fs.readFileSync(path.join(dir, file), 'utf8').matchAll(/shared\('([^']+)'\)/g)) {
        assert.ok(`./${subpath}` in exported, `${host}/cli/${file} loads basalt-core/${subpath}, which basalt-core doesn't export`);
      }
    }
  }
});

test('package-macos, sign-macos and the update commands are registered beside run-macos', () => {
  const config = require(path.join(REPO, 'packages/basalt-appkit/react-native.config.js'));
  assert.deepStrictEqual(config.commands.map(c => c.name), [
    'run-macos',
    'package-macos',
    'sign-macos <app>',
    'update-keys',
    'publish-update',
  ]);
});

test("an Expo app's macos.bundleIdentifier is the identifier, ahead of the phone's", () => {
  // Read only ios.bundleIdentifier until 2026-11-01, so an app that declared
  // its Mac identity shipped as com.basalt.<slug>.
  const root = projectWith({
    ...expoConfig({
      name: 'Demo',
      macos: {bundleIdentifier: 'com.example.desktop'},
      ios: {bundleIdentifier: 'com.example.phone'},
    }),
  });
  assert.strictEqual(packageApp.readAppConfig(root).identifier, 'com.example.desktop');
});

test('a release looks for the optimized host before a development one', () => {
  const project = scratch();
  const looked = desktop.candidates(project, {}, target('macos'), {optimized: true});
  assert.equal(looked[0], path.join(project, '.basalt', 'build-release', 'macos', 'basalt_appkit'));
  assert.ok(looked.includes(path.join(project, '.basalt', 'build', 'macos', 'basalt_appkit')));
  // A development run never picks the release build.
  assert.ok(!desktop.candidates(project, {}, target('macos')).some(entry => entry.includes('build-release')));
  fs.rmSync(project, {recursive: true, force: true});
});

test('notarization credentials come from a keychain profile, else a whole API key', () => {
  const {notaryCredentials} = require(path.join(DIST, 'cli/releaseMacos.js'));
  assert.deepStrictEqual(notaryCredentials({BASALT_NOTARY_PROFILE: 'basalt', BASALT_NOTARY_KEY: 'k.p8'}), [
    '--keychain-profile',
    'basalt',
  ]);
  assert.deepStrictEqual(
    notaryCredentials({BASALT_NOTARY_KEY: 'k.p8', BASALT_NOTARY_KEY_ID: 'ABC', BASALT_NOTARY_ISSUER: 'uuid'}),
    ['--key', 'k.p8', '--key-id', 'ABC', '--issuer', 'uuid'],
  );
  assert.strictEqual(notaryCredentials({}), null);
  // Two of the three is a mistake to name, not a reason to say "no credentials".
  assert.throws(() => notaryCredentials({BASALT_NOTARY_KEY: 'k.p8', BASALT_NOTARY_KEY_ID: 'ABC'}), /all three/);
});

test("notarytool's verdict is read from its JSON, and garbage is not mistaken for one", () => {
  const {parseNotaryResult} = require(path.join(DIST, 'cli/releaseMacos.js'));
  assert.deepStrictEqual(
    parseNotaryResult('{"id":"2f6a","status":"Invalid","message":"Processing complete"}'),
    {id: '2f6a', status: 'Invalid'},
  );
  assert.deepStrictEqual(parseNotaryResult('{"id":"9b1c","status":"Accepted"}'), {id: '9b1c', status: 'Accepted'});
  assert.deepStrictEqual(parseNotaryResult('Error: HTTP status code: 401'), {id: null, status: 'unknown'});
});

test('--notarize refuses an ad hoc signature or missing credentials before building anything', async () => {
  const saved = {...process.env};
  for (const name of ['BASALT_SIGN_IDENTITY', 'BASALT_NOTARY_PROFILE', 'BASALT_NOTARY_KEY', 'BASALT_NOTARY_KEY_ID', 'BASALT_NOTARY_ISSUER']) {
    delete process.env[name];
  }
  // A root with nothing in it: reaching the build would fail differently.
  const context = {root: fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-notarize-'))};
  try {
    await assert.rejects(desktop.packageDesktop(context, {notarize: true}, target('macos')), /needs a Developer ID/);
    await assert.rejects(
      desktop.packageDesktop(context, {notarize: true, sign: 'Developer ID Application: X'}, target('macos')),
      /needs credentials/,
    );
  } finally {
    process.env = saved;
    fs.rmSync(context.root, {recursive: true, force: true});
  }
});

test('sign-macos is `sign-macos <app>`, with --sign, --notarize and --entitlements', () => {
  const config = require(CONFIGS.macos);
  const sign = config.commands.find(command => command.name.startsWith('sign-macos'));
  assert.equal(sign.name, 'sign-macos <app>');
  assert.deepEqual(
    sign.options.map(option => option.name),
    ['--sign <identity>', '--notarize', '--entitlements <path>'],
  );
});

test('sign-macos refuses before signing anything: no app, not an app, no identity, notarizing ad hoc or without credentials', () => {
  const root = scratch();
  const context = {root};
  const app = path.join(root, 'Some.app');
  fs.mkdirSync(path.join(app, 'Contents'), {recursive: true});
  fs.writeFileSync(path.join(app, 'Contents', 'Info.plist'), '<plist/>');
  const saved = {...process.env};
  for (const key of ['BASALT_SIGN_IDENTITY', 'BASALT_NOTARY_PROFILE', 'BASALT_NOTARY_KEY', 'BASALT_NOTARY_KEY_ID', 'BASALT_NOTARY_ISSUER']) {
    delete process.env[key];
  }
  try {
    assert.throws(() => desktop.signDesktopApp(context, undefined, {}, target('macos')), /name the app/);
    assert.throws(() => desktop.signDesktopApp(context, root, {}, target('macos')), /not an app bundle/);
    assert.throws(() => desktop.signDesktopApp(context, 'Some.app', {}, target('macos')), /needs an identity/);
    assert.throws(() => desktop.signDesktopApp(context, 'Some.app', {sign: '-', notarize: true}, target('macos')), /needs a Developer ID/);
    assert.throws(
      () => desktop.signDesktopApp(context, 'Some.app', {sign: 'Developer ID Application: X', notarize: true}, target('macos')),
      /needs credentials/,
    );
    assert.throws(() => desktop.signDesktopApp(context, 'Some.app', {sign: '-'}, target('linux')), /only macOS/);
  } finally {
    process.env = saved;
  }
});

test('sign-macos signs an app built elsewhere, inside out, so codesign verifies it', {skip: process.platform !== 'darwin'}, () => {
  const root = scratch();
  const app = path.join(root, 'Built Elsewhere.app');
  const macos = path.join(app, 'Contents', 'MacOS');
  const bin = path.join(app, 'Contents', 'Resources', 'bin');
  fs.mkdirSync(macos, {recursive: true});
  fs.mkdirSync(bin, {recursive: true});
  // Two real Mach-O files: the executable, and a tool bundled as a resource (as an app's CLI is).
  fs.copyFileSync('/usr/bin/true', path.join(macos, 'host'));
  fs.copyFileSync('/usr/bin/true', path.join(bin, 'tool'));
  fs.chmodSync(path.join(macos, 'host'), 0o755);
  fs.chmodSync(path.join(bin, 'tool'), 0o755);
  fs.writeFileSync(
    path.join(app, 'Contents', 'Info.plist'),
    '<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict>' +
      '<key>CFBundleExecutable</key><string>host</string>' +
      '<key>CFBundleIdentifier</key><string>dev.basalt.signtest</string>' +
      '<key>CFBundlePackageType</key><string>APPL</string></dict></plist>',
  );
  const done = desktop.signDesktopApp({root}, app, {sign: '-'}, target('macos'));
  assert.equal(done, app);
  const {spawnSync} = require('node:child_process');
  for (const file of [app, path.join(bin, 'tool')]) {
    const verify = spawnSync('codesign', ['--verify', '--strict', file], {encoding: 'utf8'});
    assert.equal(verify.status, 0, `${file}: ${verify.stderr}`);
  }
});
