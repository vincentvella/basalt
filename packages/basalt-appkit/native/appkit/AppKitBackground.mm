#import "AppKitBackground.h"

#import "AppKitSnapshot.h"

#include "TestKeys.h"

#include <folly/dynamic.h>
#include <folly/json.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace {

// Further left than any arrangement of displays reaches.
constexpr CGFloat kOffScreen = -20000;

} // namespace

@interface RnAppKitBackgroundWindow : NSWindow
@end

@implementation RnAppKitBackgroundWindow

// AppKit moves a titled window back on screen, and an app may place its own.
// Every route to a new position comes through one of these three.
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen *)screen {
  return frame;
}

- (void)setFrameOrigin:(NSPoint)origin {
  [super setFrameOrigin:NSMakePoint(kOffScreen, kOffScreen)];
}

- (void)setFrame:(NSRect)frame display:(BOOL)display {
  frame.origin = NSMakePoint(kOffScreen, kOffScreen);
  [super setFrame:frame display:display];
}

// An alert or a file panel. AppKit places a sheet on screen even when its window
// is not, and does so again as it animates, so it is made invisible instead.
- (void)beginSheet:(NSWindow *)sheet completionHandler:(void (^)(NSModalResponse))handler {
  sheet.alphaValue = 0;
  sheet.ignoresMouseEvents = YES;
  [super beginSheet:sheet completionHandler:handler];
}

// Would move it to a space of its own, on screen.
- (void)toggleFullScreen:(id)sender {
}

// It never becomes one, and clicks depend on it: RnAppKitView's
// acceptsFirstMouse: asks.
- (BOOL)isKeyWindow {
  return YES;
}

@end

@interface RnAppKitBackgroundApplication : NSApplication
@end

@implementation RnAppKitBackgroundApplication

// A menu item with no target, such as Edit > Paste, goes to the key window's
// first responder, and here there is no key window. So to the window whose key
// press chose it.
- (BOOL)sendAction:(SEL)action to:(id)target from:(id)sender {
  if ([super sendAction:action to:target from:sender]) {
    return YES;
  }
  return target == nil && [self.currentEvent.window.firstResponder tryToPerform:action with:sender];
}

// AppKit will not quit under a sheet, and here nobody can see there is one: the
// app would outlive its `kill` unnoticed.
- (void)terminate:(id)sender {
  for (NSWindow *window in self.windows) {
    // A copy, because endSheet: changes the array.
    for (NSWindow *sheet in [window.sheets copy]) {
      [window endSheet:sheet returnCode:NSModalResponseCancel];
    }
  }
  [super terminate:sender];
}

@end

namespace basalt {

void createApplication() {
  if (backgroundMode()) {
    [RnAppKitBackgroundApplication sharedApplication];
  } else {
    [NSApplication sharedApplication];
  }
}

bool backgroundMode() {
  static const bool on = [] {
    const char *value = getenv("BASALT_BACKGROUND");
    return value != nullptr && *value != '\0' && strcmp(value, "0") != 0;
  }();
  return on;
}

NSWindow *makeAppWindow(NSRect contentRect, NSWindowStyleMask style) {
  Class type = backgroundMode() ? RnAppKitBackgroundWindow.class : NSWindow.class;
  return [[type alloc] initWithContentRect:contentRect
                                 styleMask:style
                                   backing:NSBackingStoreBuffered
                                     defer:NO];
}

void showAppWindow(NSWindow *window) {
  if (backgroundMode()) {
    [window orderBack:nil];
  } else {
    [window makeKeyAndOrderFront:nil];
  }
}

NSEvent *keyEventFor(const KeyCombination &pressed, NSInteger windowNumber, bool down) {
  struct Named {
    unichar character;
    unsigned short code;
  };
  // Virtual key codes, which are positions and the same on every layout for
  // these keys.
  static const std::unordered_map<std::string, Named> named = {
      {kKeyArrowUp, {NSUpArrowFunctionKey, 126}},
      {kKeyArrowDown, {NSDownArrowFunctionKey, 125}},
      {kKeyArrowLeft, {NSLeftArrowFunctionKey, 123}},
      {kKeyArrowRight, {NSRightArrowFunctionKey, 124}},
      {kKeyPageUp, {NSPageUpFunctionKey, 116}},
      {kKeyPageDown, {NSPageDownFunctionKey, 121}},
      {kKeyHome, {NSHomeFunctionKey, 115}},
      {kKeyEnd, {NSEndFunctionKey, 119}},
      {kKeyDelete, {NSDeleteFunctionKey, 117}},
      {kKeyEnter, {NSCarriageReturnCharacter, 36}},
      {kKeyTab, {NSTabCharacter, 48}},
      {kKeyEscape, {0x1B, 53}},
      {kKeyBackspace, {NSDeleteCharacter, 51}},
      {" ", {' ', 49}},
  };

  NSEventModifierFlags flags = 0;
  flags |= pressed.modifiers.alt ? NSEventModifierFlagOption : 0;
  flags |= pressed.modifiers.ctrl ? NSEventModifierFlagControl : 0;
  flags |= pressed.modifiers.meta ? NSEventModifierFlagCommand : 0;
  flags |= pressed.modifiers.shift ? NSEventModifierFlagShift : 0;

  NSString *characters = [NSString stringWithUTF8String:pressed.key.c_str()];
  // A character's own code depends on the layout, and nothing in this host
  // reads one.
  unsigned short code = 0;
  if (const auto found = named.find(pressed.key); found != named.end()) {
    characters = [NSString stringWithCharacters:&found->second.character length:1];
    code = found->second.code;
  }
  return [NSEvent keyEventWithType:down ? NSEventTypeKeyDown : NSEventTypeKeyUp
                          location:NSZeroPoint
                     modifierFlags:flags
                         timestamp:NSProcessInfo.processInfo.systemUptime
                      windowNumber:windowNumber
                           context:nil
                        characters:characters
       charactersIgnoringModifiers:characters
                         isARepeat:NO
                           keyCode:code];
}

namespace {

constexpr useconds_t kFrameUs = 16'000;
constexpr int kDragSteps = 24;

void onMain(void (^work)()) {
  dispatch_sync(dispatch_get_main_queue(), work);
}

// Each on the main thread by itself, with a frame between, so that the app runs
// in the gaps as it does under a hand.
void postMouse(RnAppKitView *root, NSEventType type, double x, double y) {
  onMain(^{
    const NSPoint inWindow = [root convertPoint:NSMakePoint(x, y) toView:nil];
    [NSApp postEvent:[NSEvent mouseEventWithType:type
                                        location:inWindow
                                   modifierFlags:0
                                       timestamp:NSProcessInfo.processInfo.systemUptime
                                    windowNumber:root.window.windowNumber
                                         context:nil
                                     eventNumber:0
                                      clickCount:1
                                        pressure:type == NSEventTypeLeftMouseUp ? 0 : 1]
             atStart:NO];
  });
  usleep(kFrameUs);
}

void pressKey(RnAppKitView *root, const KeyCombination &pressed) {
  for (const bool down : {true, false}) {
    onMain(^{
      [NSApp postEvent:keyEventFor(pressed, root.window.windowNumber, down) atStart:NO];
    });
    usleep(kFrameUs);
  }
}

folly::dynamic perform(const folly::dynamic &request, const ControlRootLookup &rootFor) {
  const std::string what = request.at("do").asString();
  if (what == "quit") {
    dispatch_async(dispatch_get_main_queue(), ^{
      [NSApp terminate:nil];
    });
    return folly::dynamic::object("ok", true);
  }

  const auto surface =
      static_cast<facebook::react::SurfaceId>(request.getDefault("window", 1).asInt());
  __block RnAppKitView *root = nil;
  onMain(^{
    root = rootFor(surface);
  });
  if (root == nil) {
    throw std::runtime_error("no window " + std::to_string(surface));
  }
  const auto number = [&request](const char *name) { return request.at(name).asDouble(); };

  if (what == "tree") {
    __block std::string tree;
    onMain(^{
      tree = [root describeTree].UTF8String;
    });
    return folly::dynamic::object("ok", true)("tree", tree);
  }
  if (what == "screenshot") {
    NSString *path = [NSString stringWithUTF8String:request.at("path").asString().c_str()];
    __block bool written = false;
    onMain(^{
      written = RnAppKitWriteSnapshot(root, path);
    });
    if (!written) {
      throw std::runtime_error("could not write the screenshot");
    }
  } else if (what == "click") {
    const double x = number("x");
    const double y = number("y");
    postMouse(root, NSEventTypeLeftMouseDown, x, y);
    postMouse(root, NSEventTypeLeftMouseUp, x, y);
  } else if (what == "drag") {
    const double x = number("x");
    const double y = number("y");
    const double toX = number("toX");
    const double toY = number("toY");
    postMouse(root, NSEventTypeLeftMouseDown, x, y);
    for (int step = 1; step <= kDragSteps; step++) {
      const double along = static_cast<double>(step) / kDragSteps;
      postMouse(root, NSEventTypeLeftMouseDragged, x + (toX - x) * along, y + (toY - y) * along);
    }
    postMouse(root, NSEventTypeLeftMouseUp, toX, toY);
  } else if (what == "type") {
    NSString *text = [NSString stringWithUTF8String:request.at("text").asString().c_str()];
    // By what a person would call a character, so an accent or an emoji is one
    // press rather than several broken ones.
    [text enumerateSubstringsInRange:NSMakeRange(0, text.length)
                             options:NSStringEnumerationByComposedCharacterSequences
                          usingBlock:^(NSString *character, NSRange, NSRange, BOOL *) {
                            KeyCombination pressed;
                            pressed.key = [character isEqualToString:@"\n"]
                                ? std::string(kKeyEnter)
                                : std::string(character.UTF8String);
                            pressKey(root, pressed);
                          }];
  } else if (what == "key") {
    const KeyCombination pressed = parseKeyPress(request.at("key").asString());
    if (pressed.key.empty()) {
      throw std::runtime_error("no key named");
    }
    pressKey(root, pressed);
  } else {
    throw std::runtime_error("unknown request \"" + what + "\"");
  }
  return folly::dynamic::object("ok", true);
}

void serve(int client, const ControlRootLookup &rootFor) {
  // A client that hangs up before its answer is an error from write(), not a
  // signal that ends the app.
  const int on = 1;
  setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
  std::string pending;
  char chunk[4096];
  ssize_t count = 0;
  while ((count = read(client, chunk, sizeof(chunk))) > 0) {
    pending.append(chunk, static_cast<size_t>(count));
    size_t end = 0;
    while ((end = pending.find('\n')) != std::string::npos) {
      const std::string answer = answerControlRequest(pending.substr(0, end), rootFor) + "\n";
      pending.erase(0, end + 1);
      for (size_t sent = 0; sent < answer.size();) {
        const ssize_t wrote = write(client, answer.data() + sent, answer.size() - sent);
        if (wrote <= 0) {
          close(client);
          return;
        }
        sent += static_cast<size_t>(wrote);
      }
    }
  }
  close(client);
}

} // namespace

std::string answerControlRequest(const std::string &line, const ControlRootLookup &rootFor) {
  @autoreleasepool {
    try {
      return folly::toJson(perform(folly::parseJson(line), rootFor));
    } catch (const std::exception &error) {
      return folly::toJson(folly::dynamic::object("ok", false)("error", error.what()));
    }
  }
}

bool startControlChannelIfRequested(ControlRootLookup rootFor) {
  const char *path = getenv("BASALT_CONTROL");
  if (path == nullptr || *path == '\0') {
    return true;
  }
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (strlen(path) >= sizeof(address.sun_path)) {
    NSLog(@"BASALT_CONTROL: the path is longer than a socket's may be (%zu bytes)",
          sizeof(address.sun_path) - 1);
    return false;
  }
  strlcpy(address.sun_path, path, sizeof(address.sun_path));

  // One left by a run that was killed. Only ever a socket: anything else at the
  // path is somebody's file, and bind() fails on it.
  struct stat existing {};
  if (lstat(path, &existing) == 0 && S_ISSOCK(existing.st_mode)) {
    unlink(path);
  }

  const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  // Restricted before listen(), so there is no moment another user could connect.
  if (listener < 0 || bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 ||
      chmod(path, S_IRUSR | S_IWUSR) != 0 || listen(listener, 4) != 0) {
    NSLog(@"BASALT_CONTROL: could not listen at %s: %s", path, strerror(errno));
    if (listener >= 0) {
      close(listener);
    }
    return false;
  }
  std::thread([listener, rootFor = std::move(rootFor)] {
    for (;;) {
      const int client = accept(listener, nullptr, nullptr);
      if (client >= 0) {
        std::thread(serve, client, rootFor).detach();
      } else if (errno != EINTR && errno != ECONNABORTED) {
        NSLog(@"BASALT_CONTROL: stopped listening: %s", strerror(errno));
        return;
      }
    }
  }).detach();
  NSLog(@"BASALT_CONTROL: listening at %s", path);
  return true;
}

} // namespace basalt
