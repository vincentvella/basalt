// What a release would upload, and the two lists that have to agree.
//
// The check these exercise is cheap and the thing it prevents is not: a
// package that reaches the registry before anybody meant it to cannot be
// taken back -- npm holds the name and the version for good -- and one
// without a trusted publisher fails its credential exchange half way through
// a release, after the packages before it have gone out.

'use strict';

const assert = require('node:assert');
const {test} = require('node:test');

const {check, probedPackages} = require('./check_packages.js');
const trust = require('./trust_packages.js');

test('the repository as it stands is ready to publish', () => {
  // Not a tautology: this is the check running against the real packages and
  // the real workflow, which is the thing every other assertion here is
  // about. It failed when it was written, naming basalt-navigation.
  assert.deepEqual(check(), []);
});

test('the probed names are read out of the workflow rather than copied', () => {
  const names = probedPackages(`
        run: |
          for p in basalt-core basalt-appkit \\
                   basalt-gtk basalt-notifications \\
                   basalt-subprocess basalt-win32; do
            echo "$p"
          done
  `);
  assert.deepEqual(names, [
    'basalt-core',
    'basalt-appkit',
    'basalt-gtk',
    'basalt-notifications',
    'basalt-subprocess',
    'basalt-win32',
  ]);
});

test('a loop the check cannot find is a problem rather than an empty list', () => {
  // The failure that would otherwise be silent: a workflow rewritten into a
  // shape this cannot read would report every package as unprobed, or none,
  // depending on which way the mistake fell.
  assert.equal(probedPackages('run: npm publish everything'), null);
});

// The trusted-publisher script walks the same packages the probe list is held
// against, so the two cannot disagree about which packages exist. What it must
// not do is offer npm a package that is not meant to go out: npm has nothing
// to trust until there is something to publish, and a private package is how
// this repository says "not yet".
test('the trust script offers npm exactly the publishable packages', () => {
  const offered = trust.publishablePackages();
  assert.ok(offered.includes('basalt-core'), 'the published ones are offered');
  // Nothing private, and nothing that does not exist: the desktop half of a
  // third-party module lives in core now, so there is no package to offer npm
  // for async-storage at all. See DECISIONS.md.
  assert.ok(!offered.includes('basalt-async-storage'));
  assert.ok(offered.includes('basalt-updates'), 'basalt-updates is published now');
  assert.equal(offered.length, 9, 'the nine published packages, and no more');
  // The workflow npm matches is publish.yml rather than release.yml, because
  // release.yml hands off with `gh workflow run publish.yml`. Getting this
  // wrong is a 404 at the credential exchange, half way through a release.
  assert.equal(trust.WORKFLOW, 'publish.yml');
  assert.equal(trust.REPOSITORY, 'vincentvella/basalt');
});
