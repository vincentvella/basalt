// Running an app without it ever reaching the person at the machine, and
// driving it while it is there.
//
// `BASALT_BACKGROUND=1` keeps every window off screen and the process out of
// activation altogether: no Dock icon, no focus taken, no pointer moved. Being
// off screen is not enough by itself. A click makes AppKit activate the app it
// lands in, wherever the window is, so what does the work is the activation
// policy; see makeAppWindow and main_appkit.mm.
//
// `BASALT_CONTROL=<path>` listens on a unix socket at that path. One JSON
// object per line in, one per line out, answered in order:
//
//     {"do":"tree"}                              {"ok":true,"tree":"view tag=1 ..."}
//     {"do":"screenshot","path":"/tmp/a.png"}    {"ok":true}
//     {"do":"click","x":10,"y":20}
//     {"do":"drag","x":10,"y":20,"toX":90,"toY":20}
//     {"do":"type","text":"hello"}
//     {"do":"key","key":"z+meta"}                the syntax of core/TestKeys.h
//     {"do":"quit"}
//
// Points are in surface coordinates, as BASALT_TEST_TAP's are, and `"window":3`
// on any of them names another window by its surface id. A failure is
// {"ok":false,"error":"..."}. An answer means the input was delivered, not that
// React has rendered what it caused: that crosses to JavaScript and back, so
// poll for the result.
//
// The input is real NSEvents through the application's own queue, so AppKit's
// hit testing, the responder chain, the menu and the key monitors all run. What
// is skipped is the window server.
//
// Either works without the other. The socket is readable and writable by its
// owner only, and there is none unless the variable is set.

#pragma once

#import <AppKit/AppKit.h>

#import "RnAppKitView.h"

#include "KeyEvents.h"

#include <react/renderer/core/ReactPrimitives.h>

#include <functional>
#include <string>

namespace basalt {

bool backgroundMode();

// NSApp, made before anything else asks for it.
void createApplication();

// An app window, which in background mode is one that stays off screen whatever
// position the app asks for.
NSWindow *makeAppWindow(NSRect contentRect, NSWindowStyleMask style);

// In front and focused, or in background mode neither.
void showAppWindow(NSWindow *window);

// The press or release a keyboard would have made. The inverse of
// keyCombinationFrom, and tested against it.
NSEvent *keyEventFor(const KeyCombination &pressed, NSInteger windowNumber, bool down);

// The surface root of a window, or nil when there is no such window.
using ControlRootLookup = std::function<RnAppKitView *(facebook::react::SurfaceId)>;

// One request and its answer, both JSON. Not on the main thread, which has to
// be free to deliver the input this waits for.
std::string answerControlRequest(const std::string &line, const ControlRootLookup &rootFor);

// Starts listening when BASALT_CONTROL is set. False when it was set and could
// not be honoured, which has been logged.
bool startControlChannelIfRequested(ControlRootLookup rootFor);

} // namespace basalt
