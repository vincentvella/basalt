/**
 * `update-keys` and `publish-update`: making an app's update key, and publishing
 * a JavaScript update signed with it.
 *
 * An update is a manifest plus loose files, written to a directory; hosting is
 * left to the app (anything that serves files: a GitHub release's
 * `latest/download/` works, which is why every file name is flat). See
 * openspec/changes/add-js-updates/design.md and native/core/UpdateManifest.h.
 */

import * as crypto from 'node:crypto';
import * as fs from 'node:fs';
import * as os from 'node:os';
import * as path from 'node:path';

import {bundleWithAssets} from './bundleWithAssets';
import {appEntryFile, runtimeFingerprint} from './desktop';
import type {Target} from './desktop';
import {readAppConfig, updatesFor} from './packageApp';
import {generateUpdateKeys, rawPublicKey, sha512Hex, signUpdate} from './updateSignature';
import type {UpdateFile, UpdateManifest} from './updateSignature';

type CliContext = {root: string};

/** Where `update-keys` puts a private key unless told: outside the project, so it never reaches git. */
export function defaultKeyPath(identifier: string): string {
  return path.join(os.homedir(), '.config', 'basalt', 'update-keys', `${identifier}.pem`);
}

/**
 * Writes a new Ed25519 key pair: the private key to `keyPath` (mode 0600, never
 * over an existing file), and returns the public key for app.json.
 */
export function makeUpdateKeys(keyPath: string): {keyPath: string; publicKey: string} {
  if (fs.existsSync(keyPath)) {
    throw new Error(
      `${keyPath} already exists. An app's key is for its lifetime -- a new one needs a native release -- ` +
        'so this never overwrites one; pass --out for a new file if you mean it.',
    );
  }
  const {privateKeyPem, publicKey} = generateUpdateKeys();
  fs.mkdirSync(path.dirname(keyPath), {recursive: true, mode: 0o700});
  fs.writeFileSync(keyPath, privateKeyPem, {mode: 0o600, flag: 'wx'});
  return {keyPath, publicKey};
}

/** The public half of a private key file, as app.json declares it. */
export function publicKeyOf(privateKeyPem: string): string {
  return rawPublicKey(crypto.createPublicKey(crypto.createPrivateKey(privateKeyPem)));
}

/** Every file under `dir`, `/`-separated relative paths, sorted. */
function filesUnder(dir: string): string[] {
  const found: string[] = [];
  const walk = (current: string): void => {
    for (const entry of fs.readdirSync(current, {withFileTypes: true})) {
      const full = path.join(current, entry.name);
      if (entry.isDirectory()) {
        walk(full);
      } else if (entry.isFile()) {
        found.push(path.relative(dir, full).split(path.sep).join('/'));
      }
    }
  };
  walk(dir);
  return found.sort();
}

export type WriteUpdateRequest = {
  /** A directory holding main.jsbundle.js and whatever sits beside it (assets, app.config.json). */
  bundleDir: string;
  outDir: string;
  desktop: string;
  runtime: string;
  privateKeyPem: string;
  /** What app.json declares; a key that doesn't match is refused before anything is written. */
  publicKey: string;
  id?: string;
  published?: number;
};

/**
 * Signs what's in `bundleDir` as an update and writes it to `outDir`: one flat
 * file per bundle file, named `<id>-<digest>-<path>`, and the manifest,
 * `<desktop>-<runtime>.json`, written last. Returns the manifest.
 */
export function writeUpdate(request: WriteUpdateRequest): UpdateManifest {
  const {bundleDir, outDir, desktop, runtime, privateKeyPem, publicKey} = request;
  if (publicKeyOf(privateKeyPem) !== publicKey) {
    throw new Error(
      "that private key doesn't match the publicKey in app.json's basalt.updates, so apps would refuse " +
        'everything it signs. Use the key update-keys wrote for this app.',
    );
  }
  const paths = filesUnder(bundleDir);
  if (!paths.includes('main.jsbundle.js')) {
    throw new Error(`no main.jsbundle.js in ${bundleDir}`);
  }
  const published = request.published ?? Date.now();
  const id = request.id ?? `${published.toString(36)}-${desktop}`;
  const files: UpdateFile[] = paths.map(p => {
    const bytes = fs.readFileSync(path.join(bundleDir, p));
    const sha512 = sha512Hex(bytes);
    return {path: p, url: `${id}-${sha512.slice(0, 12)}-${p.replace(/\//g, '_')}`, size: bytes.length, sha512};
  });
  const manifest = signUpdate({id, runtime, desktop, published, files}, privateKeyPem);
  fs.mkdirSync(outDir, {recursive: true});
  for (const file of files) {
    fs.copyFileSync(path.join(bundleDir, file.path), path.join(outDir, file.url));
  }
  fs.writeFileSync(path.join(outDir, `${desktop}-${runtime}.json`), JSON.stringify(manifest, null, 2));
  return manifest;
}

type PublishOptions = {key?: string; out?: string; entryFile?: string};

/** Bundles the app as packaging does and writes it as an update for `target`'s desktop. */
export async function publishUpdate(context: CliContext, options: PublishOptions, target: Target): Promise<UpdateManifest> {
  const projectRoot = context.root;
  const config = readAppConfig(projectRoot);
  const updates = updatesFor(config);
  if (updates == null) {
    throw new Error("app.json has no basalt.updates, so its packaged app never looks for updates; see the JavaScript updates docs");
  }
  const keyPath = options.key ?? process.env.BASALT_UPDATE_KEY ?? defaultKeyPath(config.identifier);
  if (!fs.existsSync(keyPath)) {
    throw new Error(`no private key at ${keyPath}: pass --key, set BASALT_UPDATE_KEY, or make one with update-keys`);
  }
  const privateKeyPem = fs.readFileSync(keyPath, 'utf8');
  // Checked before bundling: a wrong key is a minute of Metro for nothing.
  if (publicKeyOf(privateKeyPem) !== updates.publicKey) {
    throw new Error(`the key at ${keyPath} doesn't match app.json's basalt.updates.publicKey`);
  }
  const staging = fs.mkdtempSync(path.join(os.tmpdir(), 'basalt-update-'));
  try {
    const bundleOutput = path.join(staging, 'main.jsbundle.js');
    console.log('==> bundling');
    await bundleWithAssets({
      projectRoot,
      entryFile: options.entryFile ?? appEntryFile(projectRoot),
      bundleOutput,
      platform: target.platform,
      dev: false,
    });
    const outDir = path.resolve(projectRoot, options.out ?? path.join('build', 'updates'));
    const manifest = writeUpdate({
      bundleDir: staging,
      outDir,
      desktop: target.platform,
      runtime: runtimeFingerprint(projectRoot, target.platform),
      privateKeyPem,
      publicKey: updates.publicKey,
    });
    console.log(
      `==> update ${manifest.id}: ${manifest.files.length} file${manifest.files.length === 1 ? '' : 's'} in ` +
        `${path.relative(projectRoot, outDir) || '.'}\n` +
        `    upload them so ${updates.url}/${target.platform}-${manifest.runtime}.json serves the manifest\n` +
        '    (a GitHub release works: every name is flat). Apps on this native code take it at their next check.',
    );
    return manifest;
  } finally {
    fs.rmSync(staging, {recursive: true, force: true});
  }
}

export function makeUpdateKeysCommand() {
  return {
    name: 'update-keys',
    description: "writes an Ed25519 key pair for this app's JavaScript updates, and prints the app.json lines",
    func: async (_argv: string[], context: CliContext, options: {out?: string}): Promise<void> => {
      try {
        const config = readAppConfig(context.root);
        const {keyPath, publicKey} = makeUpdateKeys(options.out ?? defaultKeyPath(config.identifier));
        console.log(
          `==> private key: ${keyPath}\n` +
            '    Keep it out of git and back it up: anyone with it can ship code to every installed copy,\n' +
            '    and losing it means a native release to change the key.\n\n' +
            'Add to app.json, with the address your updates will be served from:\n\n' +
            `  "basalt": {"updates": {"url": "https://example.com/updates", "publicKey": "${publicKey}"}}\n`,
        );
      } catch (error) {
        console.error(`\nerror: ${(error as Error).message}\n`);
        process.exitCode = 1;
      }
    },
    options: [{name: '--out <path>', description: 'where to write the private key; else ~/.config/basalt/update-keys/<identifier>.pem'}],
  };
}

export function makePublishUpdateCommand(target: Target) {
  return {
    name: 'publish-update',
    description: `bundles the app and writes a signed JavaScript update for ${target.label} apps on this native code`,
    func: async (_argv: string[], context: CliContext, options: PublishOptions): Promise<void> => {
      try {
        await publishUpdate(context, options, target);
      } catch (error) {
        console.error(`\nerror: ${(error as Error).message}\n`);
        process.exitCode = 1;
      }
    },
    options: [
      {name: '--key <path>', description: 'the private key; else BASALT_UPDATE_KEY, else where update-keys put it'},
      {name: '--out <path>', description: 'where the update goes', default: path.join('build', 'updates')},
      {name: '--entry-file <path>', description: "the app entry point; else package.json's main"},
    ],
  };
}
