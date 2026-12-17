# basalt-updates

JavaScript updates for a packaged [Basalt](https://basaltjs.dev) app. A newer
bundle, signed with the app's key and built for its native code, is downloaded
and staged now, and runs at the next launch. The host checks it again before
running it, on every launch, and goes back to the bundle the app shipped with if
it doesn't check out or never gets as far as rendering.

macOS only for now. Linux and Windows have no packaged release yet (the host runs
the bundle from the project's `build/`), so there both calls fail and say so.

## Opting in

1. `react-native update-keys` writes a key pair and prints the public key.
2. In `app.json`: `"basalt": {"updates": {"url": "https://…", "publicKey": "…"}}`.
3. Make one native release with them (`package-macos`).
4. From then on, `react-native publish-update` publishes JavaScript-only changes.

## Checking, once at launch

```ts
import {checkForUpdate, fetchUpdate} from 'basalt-updates';

checkForUpdate()
  .then(check => (check.available ? fetchUpdate() : null))
  .catch(error => console.warn('updates:', error.message));
```

Nothing happens until the app calls `checkForUpdate()`: it decides when to
spend the request. `currentUpdate()` says which update is running, or `null` for
the bundle the app shipped with.
