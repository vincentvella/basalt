// BASALT_CONTROL's requests, against a real view in a real window. The socket
// and the activation policy belong to a running host and are not here.

#include "TestHarness.h"

#import "AppKitBackground.h"
#import "AppKitKeyEvents.h"

#include "TestKeys.h"

#include <atomic>
#include <string>
#include <thread>

@interface BackgroundPressRecorder : NSObject <RnAppKitInputHandler>
@property(nonatomic) NSInteger downs;
@property(nonatomic) NSInteger drags;
@property(nonatomic) NSInteger ups;
@property(nonatomic) NSPoint last;
@end

@implementation BackgroundPressRecorder
- (void)rnMouseDownAt:(NSPoint)point button:(int)button {
  self.downs++;
}
- (void)rnMouseDraggedTo:(NSPoint)point {
  self.drags++;
}
- (void)rnMouseUpAt:(NSPoint)point button:(int)button {
  self.ups++;
  self.last = point;
}
- (void)rnMouseMovedTo:(NSPoint)point {
}
- (void)rnMouseExited {
}
@end

namespace {

// Asked from another thread, as the socket's is, with this one delivering
// events the way [NSApp run] does.
std::string ask(const std::string &request, RnAppKitView *root) {
  [NSApplication sharedApplication];
  std::string answer;
  std::atomic<bool> done{false};
  std::thread asking([&] {
    answer = basalt::answerControlRequest(
        request, [root](facebook::react::SurfaceId id) { return id == 1 ? root : nil; });
    done = true;
  });
  while (!done) {
    NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                        untilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]
                                           inMode:NSDefaultRunLoopMode
                                          dequeue:YES];
    if (event != nil) {
      [NSApp sendEvent:event];
    }
  }
  asking.join();
  return answer;
}

bool failsSaying(const std::string &answer, const std::string &why) {
  return answer.find("\"ok\":false") != std::string::npos && answer.find(why) != std::string::npos;
}

} // namespace

TEST(appkit_background_a_key_survives_the_round_trip) {
  @autoreleasepool {
    for (const char *spec : {"ArrowLeft", "Enter", "Tab+shift", "Escape", "Backspace", "Delete",
                             "PageDown", "Home", " ", "z+meta", "A+shift", "7", "é"}) {
      const basalt::KeyCombination asked = basalt::parseKeyPress(spec);
      const auto read = basalt::keyCombinationFrom(basalt::keyEventFor(asked, 0, true));
      EXPECT(read.has_value());
      EXPECT_EQ(read->key, asked.key);
      EXPECT(read->modifiers == asked.modifiers);
    }
  }
}

TEST(appkit_background_a_bad_request_is_answered_rather_than_fatal) {
  @autoreleasepool {
    RnAppKitView *root = [RnAppKitView viewWithTag:1];
    EXPECT(failsSaying(ask("not json", root), ""));
    EXPECT(failsSaying(ask("{}", root), "do"));
    EXPECT(failsSaying(ask(R"({"do":"dance"})", root), "dance"));
    EXPECT(failsSaying(ask(R"({"do":"click","x":1})", root), "y"));
    EXPECT(failsSaying(ask(R"({"do":"tree","window":9})", root), "no window 9"));
    EXPECT(failsSaying(ask(R"({"do":"key","key":""})", root), "no key"));
  }
}

TEST(appkit_background_the_tree_is_the_one_asked_about) {
  @autoreleasepool {
    RnAppKitView *root = [RnAppKitView viewWithTag:41];
    EXPECT(ask(R"({"do":"tree"})", root).find("tag=41") != std::string::npos);
  }
}

// The window by name: backgroundMode() is settled once per process, and the rest
// of this suite wants it off.
TEST(appkit_background_a_window_stays_away_takes_a_click_and_hides_its_sheets) {
  @autoreleasepool {
    [NSApplication sharedApplication];
    NSWindow *window = [[NSClassFromString(@"RnAppKitBackgroundWindow") alloc]
        initWithContentRect:NSMakeRect(0, 0, 200, 100)
                  styleMask:NSWindowStyleMaskTitled
                    backing:NSBackingStoreBuffered
                      defer:NO];
    window.releasedWhenClosed = NO;
    RnAppKitView *root = [RnAppKitView viewWithTag:1];
    [root setRnFrameX:0 y:0 width:200 height:100];
    BackgroundPressRecorder *presses = [[BackgroundPressRecorder alloc] init];
    root.rnInputHandler = presses;
    [window.contentView addSubview:root];
    [window center];
    [window orderBack:nil];
    EXPECT(window.frame.origin.x < -10000);

    ask(R"({"do":"click","x":30,"y":20})", root);
    EXPECT_EQ(presses.downs, 1);
    EXPECT_EQ(presses.ups, 1);
    ask(R"({"do":"drag","x":30,"y":20,"toX":90,"toY":60})", root);
    EXPECT_EQ(presses.downs, 2);
    EXPECT(presses.drags > 0);
    EXPECT_EQ(presses.last.x, 90);
    EXPECT_EQ(presses.last.y, 60);

    NSWindow *sheet = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 80, 40)
                                                  styleMask:NSWindowStyleMaskTitled
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    sheet.releasedWhenClosed = NO;
    [window beginSheet:sheet completionHandler:nil];
    EXPECT_EQ(sheet.alphaValue, 0);
    [window endSheet:sheet];
    [window close];
  }
}
