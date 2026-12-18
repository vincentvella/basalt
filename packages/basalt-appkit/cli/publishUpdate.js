/**
 * `react-native publish-update`: bundles the app and writes a signed JavaScript
 * update for macOS apps on this native code. macOS only, because it is the one
 * desktop with a packaged release for an update to replace. Everything it does
 * is in basalt-core's cli/publishUpdate.js.
 *
 * @format
 */

// @ts-check
'use strict';

const path = require('path');

const {shared, sharedPackageDir} = require('./shared');

const {makePublishUpdateCommand} = shared('cli/publishUpdate');

module.exports = makePublishUpdateCommand({
  platform: 'macos',
  label: 'macOS',
  command: 'run-macos',
  binary: 'basalt_appkit',
  nativeDir: path.resolve(__dirname, '..', 'native'),
  coreDir: path.join(sharedPackageDir(), 'native'),
  toolchain: 'the Xcode command line tools',
});
