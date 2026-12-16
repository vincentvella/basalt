/**
 * `react-native sign-macos <app>`: signs, and with `--notarize` notarizes and
 * staples, an `.app` built elsewhere -- a CI machine without the signing
 * identity, or an Intel runner building the Intel copy -- the way
 * `package-macos --sign --notarize` does its own.
 *
 * Everything it does is in basalt-core's cli/desktop.js and cli/releaseMacos.js.
 *
 * @format
 */

// @ts-check
'use strict';

const path = require('path');

const {shared, sharedPackageDir} = require('./shared');

const {makeSignCommand} = shared('cli/desktop');

module.exports = makeSignCommand({
  platform: 'macos',
  label: 'macOS',
  command: 'run-macos',
  binary: 'basalt_appkit',
  nativeDir: path.resolve(__dirname, '..', 'native'),
  coreDir: path.join(sharedPackageDir(), 'native'),
  toolchain: 'the Xcode command line tools',
});
