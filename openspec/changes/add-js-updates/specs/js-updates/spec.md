# Spec Delta

## Purpose

A packaged app runs a newer JavaScript bundle than the one it shipped with, when
that bundle is signed by the app's own key and built for the same native code,
and falls back to the bundle it shipped with when one fails.

## ADDED Requirements

### Requirement: A packaged app runs a staged update in place of its own bundle

The system SHALL, when a packaged app launches, run a staged update's bundle
instead of the bundle in its resources, provided the update passes every check
below. An app with no update address SHALL run the bundle in its resources and
SHALL NOT look for a staged update.

#### Scenario: A verified update runs

- **WHEN** an app that opted in launches with a staged update that is signed by
  its key and built for its runtime
- **THEN** the update's bundle runs, with the update's assets

#### Scenario: An app that never opted in

- **WHEN** an app packaged without an update address launches
- **THEN** the bundle in its resources runs, whatever is in its data directory

### Requirement: An update runs only if its signature checks out

The system SHALL verify an update's signature against the public key recorded
in the app's own package before running any of it. An update whose signature is
missing, malformed or made by another key SHALL NOT run, and SHALL be deleted.

#### Scenario: An update signed by another key

- **WHEN** a staged update's signature was made with a key other than the app's
- **THEN** the bundle in the app's resources runs
- **AND** the staged update is deleted

#### Scenario: An update altered after signing

- **WHEN** a byte of a staged update's bundle or assets differs from what was
  signed
- **THEN** the update does not run, and is deleted

### Requirement: An update runs only on the native code it was built for

The system SHALL run an update only on an app whose runtime fingerprint equals
the one the update was built for. An update for another runtime SHALL be left
unused and SHALL NOT be offered by the check for updates.

#### Scenario: The app was updated natively since

- **WHEN** a staged update was built for an older runtime than the installed app
- **THEN** the bundle in the app's resources runs
- **AND** the staged update is deleted

### Requirement: An update that fails to start is abandoned

The system SHALL abandon an update whose bundle did not report that it started
on its previous launch, and SHALL run the bundle in the app's resources instead.
A bundle SHALL count as started once its first screen has rendered.

#### Scenario: An update that crashes on launch

- **WHEN** an app's last launch ran a staged update that never rendered, and the
  app launches again
- **THEN** the bundle in its resources runs
- **AND** that update is not tried again

### Requirement: An app can check for, download and stage an update

The system SHALL let JavaScript check the app's update address for an update
built for its runtime and newer than the bundle it is running, download it,
verify it, and stage it to run at the next launch. It SHALL NOT replace the
running bundle.

#### Scenario: A newer update is available

- **WHEN** the app checks and its address offers a newer update for its runtime
- **THEN** the update is downloaded, verified and staged
- **AND** the running app is unchanged until it next launches

#### Scenario: Nothing newer

- **WHEN** the app checks and the newest update offered is the one it is running
- **THEN** nothing is downloaded

#### Scenario: A download that does not verify

- **WHEN** a downloaded update's signature or digest does not check out
- **THEN** it is not staged, and the check reports why

### Requirement: An app can tell which bundle it is running

The system SHALL tell JavaScript whether it is running the bundle it shipped with
or an update, and for an update, its identifier and when it was published.

#### Scenario: Running an update

- **WHEN** the app is running a staged update
- **THEN** JavaScript can read that update's identifier and publication time

### Requirement: A desktop without a packaged release refuses updates plainly

The system SHALL offer JavaScript updates only on a desktop where an app ships
as a packaged release with its bundle inside, which today is macOS. Elsewhere,
checking for or fetching an update SHALL fail with a message saying updates need
a packaged release on that desktop, and nothing SHALL be downloaded or staged.
The rules for choosing, verifying and abandoning an update SHALL be shared by
every desktop, so a desktop that gains a packaged release gets them unchanged.

#### Scenario: Checking for an update on Linux

- **WHEN** an app on Linux checks for an update
- **THEN** the check fails, saying JavaScript updates need a packaged release,
  which Linux doesn't have yet
- **AND** nothing is downloaded

#### Scenario: The same rules wherever they run

- **WHEN** the core tests that stage an update signed by the wrong key run on
  Linux, macOS and Windows
- **THEN** each refuses it, answers the bundle the app shipped with, and deletes
  the update
