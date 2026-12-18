/**
 * Signing a JavaScript update, and the exact bytes that are signed.
 *
 * The signature covers a message built from the manifest's fields rather than
 * its JSON, because Node and the host's JSON parser would not spell the same
 * JSON the same way. native/core/UpdateManifest.cpp builds the identical
 * message to check it; the fixtures in native/tests/fixtures/updates/ are made
 * here and checked there, so the two cannot drift apart unnoticed.
 */

import crypto from 'node:crypto';

export type UpdateFile = {
  /** Where it goes in the update's directory: `main.jsbundle.js`, `assets/a.png`. */
  path: string;
  /** Where to fetch it, relative to the manifest. Not signed: its digest is. */
  url: string;
  size: number;
  /** SHA-512, lowercase hex. */
  sha512: string;
};

export type UpdateManifest = {
  id: string;
  /** The runtime fingerprint of the native code the update was built for. */
  runtime: string;
  desktop: string;
  /** Milliseconds since the epoch. */
  published: number;
  files: UpdateFile[];
  /** Ed25519 over updateMessage(), base64. */
  signature: string;
};

function line(value: string, what: string): string {
  if (!value || /[\u0000-\u001f\u007f]/.test(value)) {
    throw new Error(`an update's ${what} must be non-empty and free of control characters: ${JSON.stringify(value)}`);
  }
  return value;
}

/**
 * The bytes the signature covers: one line per field, then one per file sorted
 * by path as UTF-8 bytes (which is how the host's std::string sorts them).
 */
export function updateMessage(manifest: Omit<UpdateManifest, 'signature'>): Buffer {
  const files = [...manifest.files].sort((a, b) => Buffer.compare(Buffer.from(a.path), Buffer.from(b.path)));
  let message = 'basalt-update 1\n';
  message += `id\t${line(manifest.id, 'id')}\n`;
  message += `runtime\t${line(manifest.runtime, 'runtime')}\n`;
  message += `desktop\t${line(manifest.desktop, 'desktop')}\n`;
  message += `published\t${manifest.published}\n`;
  for (const f of files) {
    message += `file\t${line(f.path, 'file path')}\t${f.size}\t${line(f.sha512, 'digest')}\n`;
  }
  return Buffer.from(message, 'utf8');
}

/** A new Ed25519 key pair: the private key as PEM, the public key as the base64 of its 32 raw bytes. */
export function generateUpdateKeys(): {privateKeyPem: string; publicKey: string} {
  const {privateKey, publicKey} = crypto.generateKeyPairSync('ed25519');
  return {
    privateKeyPem: privateKey.export({format: 'pem', type: 'pkcs8'}).toString(),
    publicKey: rawPublicKey(publicKey),
  };
}

/** The base64 of an Ed25519 public key's 32 raw bytes, as `app.json` and the host take it. */
export function rawPublicKey(key: crypto.KeyObject): string {
  const jwk = key.export({format: 'jwk'});
  if (jwk.crv !== 'Ed25519' || !jwk.x) {
    throw new Error('not an Ed25519 key');
  }
  return Buffer.from(jwk.x, 'base64url').toString('base64');
}

/** Signs a manifest with an Ed25519 private key (PEM); returns it with its signature. */
export function signUpdate(manifest: Omit<UpdateManifest, 'signature'>, privateKeyPem: string): UpdateManifest {
  const key = crypto.createPrivateKey(privateKeyPem);
  const signature = crypto.sign(null, updateMessage(manifest), key).toString('base64');
  return {...manifest, signature};
}

/** SHA-512 of some bytes, lowercase hex: a file's digest in a manifest. */
export function sha512Hex(bytes: Buffer | string): string {
  return crypto.createHash('sha512').update(bytes).digest('hex');
}
