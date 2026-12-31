# Compatibility

Part of the [backlog](../BACKLOG.md). Not scheduled.

**Open (7):**

1. React Native 0.82 and older cannot reach a native module
2. React Native 0.83 through 0.86 are refused rather than untested-but-allowed
3. Supporting React Native 0.81, which is what kino pinned (it has since
   moved to 0.86.3, so no app here needs this)
4. CI checks one React Native per run
5. Expo starts but no Expo module works
6. ~~No @shopify/react-native-skia, which stops one real app dead~~, done on
   all three hosts, for the 2.x line
7. The version this host reports cannot express a prerelease tag
8. React Native Skia 3.x is Graphite over Dawn, and this platform is Ganesh

Found by bundling and running a real application.

- **React Native 0.82 and older cannot reach a native module.** The host
  installs `global.nativeModuleProxy` but not `global.__turboModuleProxy`, and
  relies on `TurboModuleRegistry` falling back to `NativeModules`. On `main` and
  on releases from 0.83 that fallback is unconditional; on 0.82 and earlier,
  which includes kino's 0.81.6, it is gated behind
  `RN$Bridgeless !== true || RN$TurboInterop === true ||
  RN$UnifiedNativeModuleProxy === true`, all of which are false here. So every
  `getEnforcing` fails on those versions, starting with `PlatformConstants`.
  Setting
  `globalThis.RN$TurboInterop = true` before the bundle evaluates fixes it and
  is verified; installing `__turboModuleProxy` is the better answer and belongs
  upstream in ReactCxxPlatform.

  0.87.1 works without any of this, so the supported range starts there; see
  `docs/PORTING.md`. Extending it downwards means testing each version, not just
  setting the flag.

  This entry briefly claimed the flag was needed on `main` too, on the strength
  of `getEnforcing('RNSkiaModule')` failing without it and succeeding with it
  while bundling `e2e/skia.tsx`. That was wrong and the reasoning was bad: the two
  runs differed in another way as well: React was not yet pinned, so Skia had
  its own copy, and once it was pinned the bundle works **with or without the
  flag**. `TurboInterop` does not appear anywhere in this React Native, so the
  flag had no referent and could not have been what changed. Two variables, one
  conclusion, and the wrong one.

  Why it works here without any of it: `TurboModuleBinding::install` installs
  `__turboModuleProxy` only when `RN$Bridgeless` is absent, and installs
  `nativeModuleProxy` otherwise. This platform is bridgeless, so it gets the
  second, and `TurboModuleRegistry` reaches it through the ungated
  `NativeModules[name]` fallback. That is upstream's design rather than a gap.
  What 0.82 and earlier gate is that fallback, which is what the paragraph above
  is about and why installing `__turboModuleProxy` ourselves would help *there*;
   path one would succeed and the gate would never be reached.
- React Native 0.83 through 0.86 are refused rather than untested-but-allowed.
  Each would need building against and both suites run; see
  `docs/PORTING.md` and `supported-versions.json`.
- Supporting React Native 0.81, which is what kino pins, needed three separate
  things. **The first is done.** `core/TurboModuleProxy.h` installs
  `globalThis.__turboModuleProxy` as an alias for `nativeModuleProxy[name]`, so
  `TurboModuleRegistry`'s first question is answerable and the gated fallback is
  never reached. Verified against 0.81's own JavaScript rather than by reading
  it: kino's unmodified bundle, with no flag prepended, no longer fails at
  `getEnforcing('Networking')` and reaches `Running "main"`. The gate is in the
  JavaScript, so a bundle built from 0.81 tests 0.81 whatever the host was built
  against.

  **"three separate things" was wrong, and so was the list.** The authoritative
  account is `supported-versions.json`, under `known-unsupported`, and it counts
  six differences rather than three. The Hermes naming is not one of the
  remaining ones: `ThirdParty.cmake` already takes either library name and
  defines both `hermes-engine::hermesvm` and `hermes-engine::libhermes`, with a
  comment saying it is for 0.81. Checked rather than assumed, after this entry
  named it as outstanding twice.

  Three of the six are handled: the module proxy above, the Hermes naming, and
  0.81's codegen. The three that remain are the structural ones, and they are
  why that file's verdict is what it is:

  - **`ReactHost`'s constructor differs**: eleven parameters rather than twelve,
    `TurboModuleManagerDelegates` rather than `TurboModuleProviders`, and no
    choreographer. A second host construction path, permanently.
  - **There is no websocket client.** 0.81 ships `IWebSocketClient` with nothing
    behind it, so no packager connection, no Fast Refresh, and no websockets for
    the app. The largest piece.
  - `GtkAnimationChoreographer` has to be compiled out: 0.81 has
    `react/renderer/animations` and not `react/renderer/animationbackend`.

  So the 0.81-versus-upgrade decision leans harder towards upgrading than this
  entry has been implying, and `supported-versions.json` already said as much:
  *"worth doing only for a specific app that needs it, and kino would still stop
  at Expo afterwards."*
- **CI checks one React Native per run.** It pins 0.87.1, and `main` moved to
  the weekly drift job, which does not block. So a regression that only affects
  `main` can wait up to a week. Building both on every run would be the fix and
  would double CI cost on a private repo.

  The reverse also happens, and it is less obvious: a check can pass against
  `main` and fail against the pin. The e2e type check did, on all nine shards,
  the first time it ran.

  The cause is not the version as such, it is which of the three files in
  build_ts.sh's list gets picked. A developer's checkout has usually generated
  `types_generated/`, whose tree pulls in `src/types/globals.d.ts` -- and that
  file hand-declares `Blob`, `File`, `FileReader`, `requestAnimationFrame` and
  `requestIdleCallback`. A release checkout has no `types_generated/`, so the
  fallback is `ReactNativeApi.d.ts`, a flat API snapshot that declares no
  globals and references nothing. `src/types/globals.d.ts` is still sitting in
  that checkout, 0.87.1 included; nothing reaches it. So `@types/node`'s
  `buffer` Blob wins and the other four are undeclared.

  Anything that merges into one of those ambient names is therefore dependent on
  how the checkout was prepared, not just on its version. e2e/runtime.ts is the
  answer for the demo apps: it names the surface the *runtime* installs and
  reaches it through one cast of `globalThis`, so no ambient declaration has to
  win.

  The `typecheck` job in ci.yml is the other half, and the reason it is a job
  rather than a line in the build ones: it runs against a release checkout, so
  it exercises the `ReactNativeApi.d.ts` path that nobody's own machine does.
- **Expo starts but no Expo module works.** `globalThis.expo` is installed now, from the
  app's own expo-modules-core, so an Expo app starts and renders. What does not
  exist is any Expo *module*: `ExpoAsset` and `ExponentConstants` are stubs that
  exist only so Expo's start-up survives, and `expo-font`, `expo-image` and
  every config plugin's native half are each their own port.
- ~~**No `@shopify/react-native-skia`**~~, which was the thing that stopped kino dead,
  and it is closer than "not this platform's to fix" suggested. Established by
  bundling kino's `apps/desktop` against basalt and running it, 2026-09-26:

  The bundle builds with no errors at all: Metro resolves kino's whole tree,
  Expo included, through `withDesktopPlatforms`. The app then fails at
  `TurboModuleRegistry.getEnforcing('Networking')`, which is the 0.81 gate above
  and nothing to do with Skia. With `globalThis.RN$TurboInterop = true`
  prepended, Networking resolves, `FormData` stops being missing, the app reaches
  `Running "main"`, and the next and only blocker is
  `getEnforcing('RNSkiaModule')`. So the version gate is one line and Skia is the
  whole remaining distance.

  What Skia actually needs here, from reading what it ships:

  - **Skia itself is not the problem.** `libs/macos` holds prebuilt binaries and
    `cpp/{api,jsi,rnskia}` is host-agnostic C++ over JSI.
  - **`RNSkiaModule` is 61 lines.** One `RCT_EXPORT_BLOCKING_SYNCHRONOUS_METHOD(install)`
    that builds a `SkiaManager` from an `RCTBridge` and a `CallInvoker`, and
    `SkiaManager` wraps `RNSkia::RNSkManager`. basalt has a runtime and a call
    invoker; what it lacks is an `RNSkPlatformContext`, and
    `RNSkApplePlatformContext` exists and is Metal and CoreGraphics -- so this is
    adapting the places it reaches for `RCTBridge`, not writing it.
  - **`<Canvas>` is the real work**, and it is separable. `SkiaPictureView` and
    `SkiaUIView` are written against `RCTViewComponentView`, so an AppKit host
    needs its own view hosting a `CAMetalLayer` plus the component registered in
    `AppKitMountingManager`.

  Which stages: the module alone unblocks Skia's imperative API: `Skia.Path`,
  image decoding, typefaces, which is what kino's `runtime/images.ts`,
  `runtime/media.ts` and `store.ts` use. `<Canvas>` is only needed for
  `ui/Preview.tsx` and `ui/AnchorsPane.tsx`.

  GTK and Win32 were a different proposition: no prebuilt Skia, and a GL, Vulkan
  or D3D window context rather than Metal. Both are done -- Skia built from
  source by `scripts/build_skia_linux.sh` and its Windows counterpart, and a
  raster canvas on each, which is a CPU surface handed over as a `GdkTexture` or
  blitted -- so what staged above as "`<Canvas>` is the real work" is finished on
  all three. The next entry is what replaces this one.
- **React Native Skia 3.x is Graphite over Dawn, and this platform is Ganesh.**
  Measured against `react-native-skia@3.4.0`, published 2026-10-11, on
  2026-10-11. This is not a version to catch up to; it is a second renderer, and
  the host half above does not survive it:

  - **Six of the seven Apple sources `cmake/Skia.cmake` borrows are deleted.**
    `MetalContext`, `MetalWindowContext`, `SkiaCVPixelBufferUtils`,
    `RNSkAppleVideo`, `RNSkAppleView` and `RNSkMetalCanvasProvider` are all
    gone; only `MetalLayerColorSpace.mm` is left. `apple/` is eleven files where
    it was fourteen, and the Ganesh ones are not among them.
  - **What replaces them is portable C++, which is better for us.** The whole
    swapchain is `cpp/rnskia/RNSkWindowSurface.{h,cpp}` over `wgpu::Surface`, and
    its own comment says the platform view "only acquires the native handle and
    forwards its lifecycle (attach, resize, detach)". `RNSkSurface` is a
    five-method abstract interface, so a host can present its own way.
  - **But `MakeWGPUSurface` is a two-branch `#ifdef`.** `__APPLE__` gives it a
    `wgpu::SurfaceSourceMetalLayer` over a `CAMetalLayer`, and the `#else` is
    `wgpu::SurfaceSourceAndroidNativeWindow`. On GTK or Win32 that compiles and
    produces a surface over a handle Dawn cannot use. Dawn has the right
    source for each -- `SurfaceSourceWindowsHWND`, `SurfaceSourceXlibWindow`,
    `SurfaceSourceWaylandSurface` -- so the fix itself is five lines.

    **"Each needs its own `RNSkSurface`" was this entry's first answer, and it
    does not work.** `RNSkSurface` is an abstract interface and reads like the
    seam, but nothing holds a view's surface through it: `RNSkView::_surface`
    and `RNSkGraphiteTarget::_surface` are both `shared_ptr<RNSkWindowSurface>`
    by concrete type, and `attach`/`detach` take that type too. `RNSkSurface&`
    appears only as a *parameter* of `renderFrame` and `present`. So a host
    cannot present its own way after all -- a second implementation can be
    written but never attached to a view, and the only thing that can be a
    window surface is `RNSkWindowSurface` itself.

    Which is less work than it sounds, because that file is already portable:
    every Apple-specific line in `RNSkWindowSurface.cpp` is behind `#ifdef
    __APPLE__` and simply does not fire elsewhere. One function in one header
    is the entire Windows delta.

    **And on Win32 even that is the wrong question, because the swapchain is.**
    `SurfaceSourceWindowsHWND` wants an HWND, and `RNSkWindowSurface` presents
    to the window it is given. This host has one HWND for the whole surface and
    paints every view into it with Direct2D -- `RnWin32View.h` opens by
    rejecting a child HWND per view and gives the reasons (USER32 caps a
    process near ten thousand handles, and an HWND clips rectangularly and
    cannot be rotated, so `transform` and rounded `overflow: hidden` would need
    reimplementing anyway). The one documented exception is `<TextInput>`,
    where a real EDIT peer brings input methods and every Windows key binding
    with it. A `<Canvas>` brings nothing of the sort, so it does not get to
    spend that exception; a canvas on a child HWND would also sit on top of the
    Direct2D content rather than inside it, which is visible the first time one
    is scrolled or overlapped.

    So Win32 presents a texture into the Direct2D walk, which is what the 2.x
    peer already does with a CPU bitmap and an `ID2D1Bitmap`. That means
    basalt's own `RNSkWindowSurface.cpp` here rather than upstream's: the
    class and its header stay theirs, so `RNSkView` and `RNSkGraphiteTarget`
    are satisfied, and the five method bodies present to a texture instead of a
    swapchain. `MakeWGPUSurface` is then never called and needs no patch.

    The header fixes what that implementation may hold: a `.cpp` cannot add a
    member. It does not need to -- `attach` takes a `void *nativeHandle` and
    this host decides what it points at, so the texture, the D3D interop and
    the D2D bitmap live in basalt's canvas object and `_nativeHandle` is the
    way back to it. Apple passes a `CAMetalLayer` through that same parameter.
  - **The Win32 canvas stops at 3.4.2.** By 3.15 `RNSkWindowSurface` had
    gained deferred presents, a present thread and more, and
    `win32/RNSkWindowSurface.cpp` stands in for the older class. The configure
    refuses a newer one by name.
  - **And Dawn is prebuilt for Apple and Android only.** The
    `react-native-webgpu-dawn` package carries
    `libs/apple/libwebgpu_dawn.xcframework` and `libs/android/<abi>`, nothing
    else, and `RNDawnContext.h` is a hard `pod install` error without it. So GTK
    and Win32 need Dawn from source beside a Graphite-enabled Skia from source,
    which is a second `build_skia_*.sh`-shaped project each.
  - **The platform context is six virtuals rather than fifteen**, and
    `packages/basalt-skia` answers all six. Done, and on 3.x
    `makeOffscreenSurface` is Graphite's own rather than raster: a recording is
    replayed into a Graphite target, so a raster surface there is the wrong
    kind of surface rather than a slower one, and `drawAsImage` is the path
    that reaches it.
  - **`RNSkiaModule` is done**, and portable: `BasaltSkiaModule` is plain C++
    in basalt-skia rather than Objective-C++ in the AppKit package, because
    with Dawn's Metal behind `wgpu::Surface` there is nothing platform-specific
    left in either the module or the context. It and the 2.x
    `AppKitSkiaModule` answer to the same name and never exist together: the
    one is compiled only where `BASALT_SKIA` built the Ganesh half, which is
    exactly where the version guard refused 3.x.
  - **Eleven sources are the whole portable half**, plus
    `apple/MetalLayerColorSpace.mm`, which is the one Apple source 3.x still
    has that this platform needs and is React-free. `cpp/skia/modules/jsonreader/SkJSONReader.cpp`
    is compiled too, for the reason core's Skia.cmake gives: Android links a
    `libjsonreader.a` and Apple has no such archive, so leaving it out is
    `skjson::Value::toString` undefined from libskottie.
  - **`<Canvas>` is built on macOS**, and it is a smaller thing than 2.x's: an
    `NSView` owning a `CAMetalLayer` and forwarding its lifecycle, because
    `RNSkWindowSurface` owns the swapchain. `"SkiaView"` is the component --
    3.x renamed it from `SkiaPictureView` -- and both descriptors are
    registered on all three hosts. On 3.4 there is no frame scheduler, which was
    upstream's own macOS answer. By 3.15 upstream paces macOS too, so the
    canvas drives `RNSkView` from a `CADisplayLink` there, on the main thread.
    Upstream presents on a thread of its own, so that compiling a pipeline
    cannot hold the main thread; this does not yet.

    It is also testable here, which the 2.x canvas never was. A `CAMetalLayer`
    off the view hierarchy, with no window and no screen, does become a Dawn
    surface, so the peer is driven in the AppKit suite with a real view, a real
    layer and a real swapchain: the layer goes in at the pixel size, a resize
    reconfigures rather than reattaches, a zero-sized layout attaches nothing,
    an id that moved re-registers, and the teardown detaches before the layer
    leaves the tree.

    **And it draws.** `SkiaApi` builds a picture in JavaScript,
    `SkiaViewApi.setJsiProperty` pushes it to the view by id, and
    `SkiaViewApi.makeImageSnapshot` reads back what the view rendered -- the
    same three calls `e2e/skia.tsx` makes, with no app and no window. Green
    over the left half and red over the right, sampled either side of the
    boundary, so that "drew something" and "drew it where it was asked to" are
    separate claims.

    What is still unproven is the *window* half: `makeImageSnapshot` renders
    through an offscreen surface, so what these tests have never watched is a
    frame reaching the CAMetalLayer and the compositor. There is nothing to
    read back off a swapchain texture that has been presented, so that one is
    `e2e/skia.tsx` against a real app.

    Windows got there first, so for a while the two had swapped places: kino
    ran on Win32 and painted its composition (below) before it ran here.

    **kino now runs here too**, measured 2026-10-28 against basalt 0.2.2 and
    react-native-skia 3.4.0. The host prints `RNSkiaModule: Skia installed,
    over Graphite`, registers its canvas (`SkiaView tag 206 registered as
    Skia view 1000`), plays at about 34 fps with no slow or skipped frames,
    and idles at 0.0% CPU. kino's editor e2e suite passes in full, 25 of 25,
    which covers offscreen captures, canvas hit testing and drags, source
    writes, undo, video frames and project switches.

    The remaining question is still this platform's alone, and it has not
    moved: nobody has watched a presented CAMetalLayer frame reach the
    compositor, because every one of those checks reads from JavaScript or
    from an offscreen capture. platform-macos.md entry 10 has the detail.

    **That run also found a crash, and it is upstream's.**
    `JsiSkDataFactory::fromURI` passes its completion a stream and calls
    `stream->getLength()` without checking it. Every platform context
    completes with a null stream when a fetch fails, so any image or font URI
    that 404s takes the process down with a SIGSEGV on a background thread.
    kino hits it every time it switches projects, because every load still in
    flight for the old project 404s against the new one. That is the first
    thing its e2e suite does, so the suite killed the host before a single
    test could pass.

    The crash is upstream's, but this repository makes it harder to find.
    `BasaltSkPlatformContext::performStreamOperation` calls the completion
    with nothing on failure and says why: "Skia's callers check for a null
    stream." `fromURI` does not, and that comment sends the reader looking
    everywhere except there. kino carries the guard in its own
    react-native-skia patch, which rejects the promise instead. The fix
    belongs upstream, and the comment here should name the gap rather than
    the check that does not exist.

    **basalt-skia ships.** It is no longer `private: true`, so an app can
    install it. `0.2.1` was older than the canvas, so kino's `skia-v3` branch
    pinned it and was then linked at the checkout by hand -- six NTFS
    junctions -- to run on Windows at all. `0.2.2` is the release that
    carries the canvas, the frame scheduler, the Windows timers and event
    beat, and the text field's clipping, which is what makes that pin a plain
    `bun install` again.

  Which stages, and the order is forced rather than chosen: macOS first, because
  it is the one host whose binaries anyone publishes --
  `react-native-skia-graphite-apple-macos` and Dawn's xcframework are both up
  there. Windows second, because the binaries nobody publishes turned out to be
  buildable: `scripts/build_skia_windows.sh` produces a Graphite `skia.lib` and
  a monolithic `webgpu_dawn.lib`, and against them the module, the platform
  context, the whole portable layer and now a `<Canvas>` compile, link, draw
  and pass.

    Win32 could not borrow macOS's canvas: this host owns one HWND and paints
    every view into it with Direct2D, so there is no child surface to hand
    Dawn and no swapchain to present. Nor could it present through an
    `RNSkSurface` of its own -- `RNSkView::_surface` and
    `RNSkGraphiteTarget::_surface` are `shared_ptr<RNSkWindowSurface>` by
    concrete type, and `RNSkSurface&` appears only as a parameter. So basalt
    supplies the *bodies* of that class on this host
    (`basalt-skia/native/win32/RNSkWindowSurface.cpp`): upstream's header,
    unpatched, over an offscreen Graphite target that the Direct2D walk draws.

    Which also means the canvas is clipped by `overflow: hidden`, moved by a
    ScrollView, faded by `opacity` and turned by `transform` for free, because
    the view above it did those before calling down -- none of which a sibling
    layer gets. And **it draws, all the way to the pixels**, which is the one
    claim macOS still cannot make: `win32_skia_canvas_draws_a_picture_into_the`
    `_paint_walk` pushes a picture from JavaScript the way `e2e/skia.tsx` does
    and samples the result out of the paint walk against a WIC target, green
    over the left half and red over the right. There is nothing to read back
    off a presented swapchain texture, so the AppKit suite stops at
    `makeImageSnapshot`; this host presents into a bitmap, so there is.

    And an application runs on it. kino -- a video editor, two `<Canvas>`
    call sites, Skia 3.x -- builds and runs on Windows against this, prints
    `RNSkiaModule: Skia installed, over Graphite`, registers its canvas
    (`SkiaView tag 198 registered as Skia view 1000`) and paints its
    composition: the pixel at the middle of the preview pane is `11,11,15`,
    which is the `<Fill color="#0B0B0F">` that composition draws at frame 0
    and nothing else in this host's palette. Three things stood between the
    canvas passing its own test and that, and none of them was the canvas:

    - **The host never offered the module.** `main_win32.cpp` had the 2.x
      `Win32SkiaModule` and no `BASALT_HAS_SKIA_GRAPHITE` branch, so
      basalt-skia compiled, linked, and was unreachable -- the app ended at
      `getEnforcing('RNSkiaModule')` on its first Skia import. main_appkit.mm
      had had the branch since the module landed; this was the half nobody
      wrote.
    - **Package discovery preferred what the app had left behind.** An app
      that migrated from `@shopify/react-native-skia` to `react-native-skia`
      still has the old directory, because a package manager removes only what
      it put there; basalt-skia's scan took the *last* match rather than the
      first and compiled 3.x's C++ against 2.x. Worse on this platform: the
      same loop took `react-native-skia-apple-macos`'s xcframework on a
      Windows build and, because the `%USERPROFILE%/skia-windows-graphite`
      fallback is gated on finding nothing, sent the configure looking for
      `skottie.lib` inside a macOS package.
    - **The CLI's note said the opposite of the truth.** Declining to build
      core's Ganesh half against a 3.x install is correct, and the note still
      told the reader to downgrade Skia and warned that the host would have no
      RNSkiaModule -- with basalt-skia installed and about to provide one.

    Rendering was not the end of it. kino's editor was the first app on this
    host to keep its message queue full, and two things in basalt-win32 were
    quietly written for a queue that empties: every timer, and the event beat.
    The editor drew correctly and could not be *used* -- clicking a button
    worked perhaps once in three -- until both were fixed.
    `docs/backlog/platform-windows.md` entries 23 and 24 have the
    measurements. They are the right fixes whatever fills the queue, and an
    editor playing its composition fills it.

    **And it should not have been full while nothing was happening.** It was,
    and the cause was one line not written here: no frame scheduler on the
    `RNSkView`. `RNSkView::scheduleFrame` is called when a recording is
    queued, and with no scheduler it falls through to `redraw()` -- which
    calls `_producer->requestFrame()`, marks the content dirty and records
    the scene again. That recording queues, which schedules a frame, which
    redraws. A `<Canvas>` with nothing happening in it therefore re-recorded
    and re-rendered as fast as the readback allowed, for as long as it was
    mounted.

    Measured on kino's editor, untouched, with React committing nothing and
    the JavaScript thread at 0.3%: 128 canvas frames a second, 120 window
    repaints a second, and 35% of a core. With `presentFrame` installed as
    the scheduler -- which presents the queue and asks for nothing, and is
    what upstream's own SkiaView.mm does under `#else` -- the same editor
    sits at 0.5% and delivers no frames at all, and playing the composition
    delivers about 120 a second. Nothing about how a frame reaches the screen
    changed; what changed is that the canvas stops when the picture does.

    The comment that stood in place of the scheduler claimed falling through
    to `redraw()` *was* upstream's macOS answer. It is not, and the same
    wrong line was in the AppKit host, where it was written first and copied
    from. Both are fixed. The AppKit half was reasoned from upstream's code
    and the Windows measurements at first, and has since been measured on a
    Mac: kino's editor, paused and untouched, at 0.0% CPU over ten seconds.
    See the macOS paragraph below and platform-macos.md entry 10.

    One thing a canvas on this host still does not answer is
    `RNSkPlatformContext::takeScreenshotFromViewTag`. It takes a React tag and
    the tag-to-view map lives in each host's canvas, while the platform
    context is the half they share, so filling it means a seam both hosts
    implement -- and `SkiaViewApi.makeImageSnapshot`, which is what a
    `<Canvas>` is snapshotted through, goes by nativeId and does not come past
    there. So it is a gap in Skia's screenshot API and not in the canvas.

    What it costs is a readback per frame. Asynchronous -- DawnContext polls
    for completions on a thread of its own, so the main thread submits and
    returns, and frames carry a sequence number because they can then land out
    of order. It is still a copy over PCIe, and it replaces 2.x's CPU
    rasteriser rather than 2.x's GPU path, so the frame is cheaper than it
    was. The way out, when a preview pane wants it, is a shared DXGI handle
    from the Graphite texture into an `ID2D1Bitmap` -- which needs this host to
    own its D3D11 device, and `CreateHwndRenderTarget` does not expose one.
    That is a change to how basalt-win32 makes its render target, behind the
    same `RnWin32Painter` seam.

  GTK is the one still waiting on a build. `scripts/build_skia_linux.sh` is the
  2.x one -- `skia_enable_graphite=false`, `skia_use_dawn=false`,
  `skia_use_gl=true` -- so Linux needs a Graphite and Dawn build of its own
  before any of the rest is worth writing. Until then an app that wants Skia
  there installs the 2.x line, which is still published under both names
  (`react-native-skia@release-2.x` is 2.15.1). `cmake/Skia.cmake` and the CLI
  both refuse a 3.x install by version and say that, rather than failing on a
  `MetalContext.mm` nobody deleted.
- **The version this host reports cannot express a prerelease tag.** The Android
  spec it answers types `prerelease` as an optional int, so there is nowhere to
  put `-rc.1`. Stable releases have none, so this only matters for somebody
  testing against a release candidate.
