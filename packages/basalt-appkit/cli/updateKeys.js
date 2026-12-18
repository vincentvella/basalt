/**
 * `react-native update-keys`: an Ed25519 key pair for this app's JavaScript
 * updates. Everything it does is in basalt-core's cli/publishUpdate.js.
 *
 * @format
 */

// @ts-check
'use strict';

const {shared} = require('./shared');

const {makeUpdateKeysCommand} = shared('cli/publishUpdate');

module.exports = makeUpdateKeysCommand();
