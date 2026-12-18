# Trial: Launchbay Runner (task 6.1), 2026-12-17

A scratch copy of Launchbay Runner (Launchbay 0.3.5, React Native 0.88.1) with
this branch's basalt-core, basalt-appkit and basalt-updates in its
node_modules. It used a trial identifier
(`com.vincentvella.launchbay.runner.trial`) and a scratch `HOME`, so no real
Runner's data was touched. Updates were served from `http://127.0.0.1:29977`.
Everything was done through the real commands, as an app would.

## Opting in

- `react-native update-keys --out <key>` wrote the private key (0600) and
  printed the `app.json` lines.
- `basalt.updates` was added to app.json, and `basalt-updates` to the
  dependencies.
- App.tsx calls `checkForUpdate()`, then `fetchUpdate()` when one is
  available, once at launch.
- `package-macos --build` compiled a host with basalt-updates in it. Its
  `app.identity.json` carried runtime `1273c85b…`, `packagedAt`, and the
  update settings.

## The JavaScript-only change

The setup screen's heading gained ", updated over the air".
`publish-update --key <key> --out served/` wrote
`macos-1273c85b….json` (the packaged app's own runtime) and two flat files
(`main.jsbundle.js` and `app.config.json`).

## Launches

Each launch ran the packaged app with no arguments, as Finder does.

| Launch | What ran | What happened |
| --- | --- | --- |
| 1 | the shipped bundle | Its check found the update: `updates: staged mxs8locl-macos`, `next/` staged. |
| 2 | the update | "Set up this Mac to take builds, updated over the air". |
| 3 | the update | Its check fetched a newer, deliberately broken update (throws before rendering) into `next/`. |
| 4 | the broken update | "Error: a deliberately broken update". Nothing rendered, so `pending` stayed. |
| 5 | the shipped bundle | Rolled back: "update mxs8mjon-macos didn't start last time, so it was abandoned". `abandoned` = mxs8mjon-macos. |
| 6 | the shipped bundle | The abandoned update wasn't fetched again. |

## Found by the trial

`basalt-core` didn't export `cli/publishUpdate`, so in an installed app every
command basalt-appkit registers failed to load. React Native's CLI reported this
misleadingly, as a missing `@react-native-community/cli`. The repository's tests
load core by path, so none saw it. Fixed, with a test that every module a host
package's commands load is one core exports.

## Not covered

- The trial didn't host updates on a GitHub release. Core's HTTP client follows
  redirects (`CURLOPT_FOLLOWLOCATION`), which `latest/download/` needs, but no
  release was published.
- Rollback goes to the shipped bundle, not to the previous good update: the
  broken update replaced it in `current/`. That's as designed; the developer
  publishes a fixed bundle as a newer update.
