# Spec Delta

## ADDED Requirements

### Requirement: A packaged app records the native code it runs on

The system SHALL record in every packaged app a runtime fingerprint of its native
code: what would require a new package to change. Two packages of the same
native code for the same desktop SHALL have the same fingerprint, whatever the
CPU architecture and whatever their JavaScript.

#### Scenario: Only JavaScript changed

- **WHEN** an app is packaged, its JavaScript is edited, and it is packaged again
- **THEN** both packages record the same runtime fingerprint

#### Scenario: A native module was added

- **WHEN** an app gains a capability package or a local native module and is
  packaged again
- **THEN** the new package records a different runtime fingerprint

### Requirement: An app opts in to updates when it is packaged

The system SHALL record an update address and a public key in a packaged app
only when the app declares both under `basalt.updates` in `app.json`. They SHALL
be stored inside the packaged app, where its code signature covers them.

#### Scenario: An app that declares updates

- **WHEN** an app with `basalt.updates.url` and `basalt.updates.publicKey` is
  packaged
- **THEN** the package carries that address and key beside its bundle

#### Scenario: An app that declares half

- **WHEN** an app declares an update address without a public key, or the
  reverse
- **THEN** packaging stops and says which one is missing

### Requirement: One command publishes an update

The system SHALL provide a command that builds an app's bundle and assets for a
desktop as packaging would, signs them with the developer's private key, and
writes an update the app can fetch: an archive and a manifest naming its
runtime fingerprint, identifier, publication time, digest and signature. It
SHALL NOT upload anything.

#### Scenario: Publishing writes an update to a directory

- **WHEN** a developer publishes an update for macOS with their private key
- **THEN** a manifest and an archive are written to the output directory
- **AND** the manifest names the same runtime fingerprint the packaged app
  records

#### Scenario: Publishing refuses a key that does not match

- **WHEN** the private key given does not match the public key the app declares
- **THEN** nothing is written, and the command says the keys differ
