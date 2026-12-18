/**
 * JavaScript updates for a packaged app.
 *
 * A newer bundle, signed with the app's key and built for its native code, is
 * downloaded and staged now and runs at the next launch. The host checks it
 * again before it runs, every launch, and goes back to the bundle the app
 * shipped with if it doesn't check out or doesn't get as far as rendering.
 *
 *     const check = await checkForUpdate();
 *     if (check.available) {
 *       await fetchUpdate();   // runs at the next launch
 *     }
 *
 * Nothing happens until the app asks. An app opts in with `basalt.updates` in
 * app.json; see the "JavaScript updates" docs. macOS only for now: Linux and
 * Windows have no packaged release yet, so there both calls fail saying so.
 *
 * @format
 */

import {TurboModuleRegistry} from 'react-native';
import type {TurboModule} from 'react-native';

/** An update: what the host calls it, and when it was published (ms since the epoch). */
export interface Update {
  id: string;
  published: number;
}

export type UpdateCheck =
  | {available: true; update: Update}
  | {available: false; reason: string};

interface Info {
  supported: boolean;
  reason?: string;
  desktop: string;
  url: string;
  runtime: string;
  packagedAt: number;
  running: Update | null;
  abandoned: string | null;
}

interface Spec extends TurboModule {
  info(): Info;
  begin(): string | null;
  stage(path: string, base64: string): string | null;
  commit(manifest: string): string | null;
}

interface ManifestFile {
  path: string;
  url: string;
  size: number;
  sha512: string;
}

interface Manifest {
  id: string;
  runtime: string;
  desktop: string;
  published: number;
  files: ManifestFile[];
}

function native(): Spec {
  const module = TurboModuleRegistry.get<Spec>('BasaltUpdates');
  if (module == null) {
    throw new Error("basalt-updates' native module isn't in this host: rebuild the app with basalt-updates installed");
  }
  return module;
}

function supportedInfo(): Info {
  const info = native().info();
  if (!info.supported) {
    throw new Error(info.reason ?? 'JavaScript updates are not available here');
  }
  return info;
}

/** The update this launch is running, or null for the bundle the app shipped with. */
export function currentUpdate(): Update | null {
  const module = TurboModuleRegistry.get<Spec>('BasaltUpdates');
  return module?.info().running ?? null;
}

/** Where this app's manifest is: one per desktop and runtime, so it never sees another's. */
function manifestUrl(info: Info): string {
  return `${info.url.replace(/\/+$/, '')}/${info.desktop}-${info.runtime}.json`;
}

let checked: {url: string; text: string; manifest: Manifest} | null = null;

/**
 * Whether a newer update than the one running (or the app itself) is published
 * for this app's native code. Downloads only the manifest.
 */
export async function checkForUpdate(): Promise<UpdateCheck> {
  const info = supportedInfo();
  const url = manifestUrl(info);
  const response = await fetch(url, {headers: {'Cache-Control': 'no-cache'}});
  if (response.status === 404) {
    checked = null;
    return {available: false, reason: 'no update is published for this version'};
  }
  if (!response.ok) {
    throw new Error(`fetching ${url} answered ${response.status}`);
  }
  const text = await response.text();
  const manifest = JSON.parse(text) as Manifest;
  if (manifest.runtime !== info.runtime) {
    return {available: false, reason: 'the published update is for other native code'};
  }
  if (manifest.id === info.abandoned) {
    return {available: false, reason: `update ${manifest.id} didn't start last time`};
  }
  const since = info.running?.published ?? info.packagedAt;
  if (manifest.published <= since || manifest.id === info.running?.id) {
    checked = null;
    return {available: false, reason: 'up to date'};
  }
  checked = {url, text, manifest};
  return {available: true, update: {id: manifest.id, published: manifest.published}};
}

/**
 * Downloads the update checkForUpdate found (checking first if it hasn't),
 * verifies it, and stages it for the next launch. Throws if there's none, or
 * if any file doesn't arrive whole or doesn't match what was signed -- in which
 * case nothing is staged.
 */
export async function fetchUpdate(): Promise<Update> {
  if (checked == null) {
    const check = await checkForUpdate();
    if (!check.available) {
      throw new Error(`no update to fetch: ${check.reason}`);
    }
  }
  const {url, text, manifest} = checked!;
  const module = native();
  fail(module.begin());
  const base = url.slice(0, url.lastIndexOf('/') + 1);
  for (const file of manifest.files) {
    const fileUrl = /^https?:\/\//.test(file.url) ? file.url : base + file.url;
    const response = await fetch(fileUrl, {headers: {'Cache-Control': 'no-cache'}});
    if (!response.ok) {
      throw new Error(`${file.path}: fetching ${fileUrl} answered ${response.status}`);
    }
    const bytes = new Uint8Array(await response.arrayBuffer());
    if (bytes.length !== file.size) {
      throw new Error(`${file.path}: got ${bytes.length} bytes, the update says ${file.size}`);
    }
    fail(module.stage(file.path, toBase64(bytes)));
  }
  fail(module.commit(text));
  checked = null;
  return {id: manifest.id, published: manifest.published};
}

function fail(error: string | null): void {
  if (error != null) {
    throw new Error(error);
  }
}

const ALPHABET = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

/** Base64 of some bytes, for the native module, which takes strings across the bridge. */
export function toBase64(bytes: Uint8Array): string {
  const out: string[] = [];
  for (let i = 0; i < bytes.length; i += 3) {
    const a = bytes[i];
    const b = i + 1 < bytes.length ? bytes[i + 1] : 0;
    const c = i + 2 < bytes.length ? bytes[i + 2] : 0;
    out.push(
      ALPHABET[a >> 2],
      ALPHABET[((a & 3) << 4) | (b >> 4)],
      i + 1 < bytes.length ? ALPHABET[((b & 15) << 2) | (c >> 6)] : '=',
      i + 2 < bytes.length ? ALPHABET[c & 63] : '=',
    );
  }
  return out.join('');
}
