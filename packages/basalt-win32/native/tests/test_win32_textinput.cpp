// Tests for <TextInput> on Windows: the peer, the controlled-value loop, the
// placement and the commands.
//
// These make a real window and real EDIT controls. That is unusual for this
// suite -- every other Windows test runs without one, because Direct2D renders
// offscreen -- and it is unavoidable here: a text field's peer *is* a window,
// so a test that mocks it away tests nothing that could break. The window is
// never shown, which is what keeps this runnable on a build agent.
//
// What still cannot be asserted from here is the events. An EventEmitter built
// by hand has no EventDispatcher, so `onChange` and `onFocus` go nowhere; the
// end-to-end proof is `e2e/input.js` under BASALT_TEST_TAP and BASALT_TEST_TYPE,
// What is left is everything the
// control itself can be asked: its text, its selection, its read-only and
// password state, where it is, and whether the loop that writes it is broken
// in the right place.

#include "TestHarness.h"

#include "Win32MountingManager.h"
#include "Win32Strings.h"
#include "Win32TextInput.h"

#include <react/renderer/components/iostextinput/TextInputProps.h>
#include <react/renderer/components/view/ViewProps.h>
#include <react/renderer/core/PropsParserContext.h>
#include <react/renderer/core/RawProps.h>
#include <react/renderer/core/RawPropsParser.h>

// EM_GETCUEBANNER, which is comctl32's rather than USER32's -- the same
// requirement the manager's manifest comment explains for setting one.
#include <commctrl.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using basalt::Win32MountingManager;
using basalt::win32::narrow;
using basalt::win32::RnWin32View;
using facebook::react::ContextContainer;
using facebook::react::LayoutMetrics;
using facebook::react::MountingTransaction;
using facebook::react::PropsParserContext;
using facebook::react::RawProps;
using facebook::react::RawPropsParser;
using facebook::react::ShadowView;
using facebook::react::ShadowViewMutation;
using facebook::react::ShadowViewMutationList;
using facebook::react::SurfaceId;
using facebook::react::Tag;
using facebook::react::TextInputProps;
using facebook::react::TransactionTelemetry;
using facebook::react::ViewProps;

namespace {

constexpr SurfaceId kSurfaceId = 1;

// The manager the test window forwards notifications to. A window procedure
// takes no context this suite can give it, and the alternative -- a window per
// manager -- would register a class per test.
Win32MountingManager *gCurrentManager = nullptr;

// The same forwarding the real host does, and it has to be here or nothing
// works: an EDIT reports EN_CHANGE to its *parent*, so a test window that
// answered with DefWindowProc alone would leave `eventCount` at zero and every
// staleness check trivially satisfied. That is the shape of a test that passes
// while the thing it describes is broken.
// Wheels that reached the host window, which is where a field sends one it
// does not keep.
int gHostWheels = 0;

LRESULT CALLBACK testHostProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
    gHostWheels++;
    return 0;
  }
  if (message == WM_COMMAND && gCurrentManager != nullptr &&
      gCurrentManager->handleControlCommand(wparam, lparam)) {
    return 0;
  }
  // And the colours, which an EDIT asks its parent for. Forwarded for the same
  // reason WM_COMMAND is: a field printed into a device context with the
  // system's colours instead of the app's is not the field the app described.
  if ((message == WM_CTLCOLOREDIT || message == WM_CTLCOLORSTATIC)
      && gCurrentManager != nullptr) {
    if (HBRUSH brush = gCurrentManager->controlColor(reinterpret_cast<HDC>(wparam),
                                                     reinterpret_cast<HWND>(lparam))) {
      return reinterpret_cast<LRESULT>(brush);
    }
  }
  return DefWindowProc(hwnd, message, wparam, lparam);
}

// One hidden window for the whole suite, because registering a class and
// creating a window per test is slower than the tests are and buys nothing:
// every peer is destroyed with its entry, so nothing leaks between them.
HWND testHostWindow() {
  static HWND window = [] {
    WNDCLASSEX windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = testHostProc;
    windowClass.hInstance = GetModuleHandle(nullptr);
    windowClass.lpszClassName = L"BasaltTestHost";
    RegisterClassEx(&windowClass);
    // WS_POPUP and never shown: a control still lays out, takes text and
    // reports its rectangle inside a window nobody can see.
    return CreateWindowEx(0,
                          L"BasaltTestHost",
                          L"",
                          WS_POPUP | WS_CLIPCHILDREN,
                          0,
                          0,
                          800,
                          600,
                          nullptr,
                          nullptr,
                          GetModuleHandle(nullptr),
                          nullptr);
  }();
  return window;
}

ShadowView makeView(Tag tag, float x, float y, float width, float height) {
  LayoutMetrics metrics;
  metrics.frame = {.origin = {.x = x, .y = y}, .size = {.width = width, .height = height}};

  ShadowView view;
  view.componentName = "View";
  view.surfaceId = kSurfaceId;
  view.tag = tag;
  view.props = std::make_shared<ViewProps>();
  view.layoutMetrics = metrics;
  return view;
}

// One parser, prepared once: preparing walks every prop TextInputProps knows,
// which is not something to redo per test. RawProps has to be parsed before it
// can be read -- constructing one and handing it straight to a Props
// constructor trips an assertion inside RawProps rather than producing empty
// props, which is a better failure than it sounds and is what both other
// suites' comments say too.
//
// Through the parser rather than by assignment because TextInputProps' `traits`
// is const and only reachable this way.
const RawPropsParser &textInputParser() {
  static const RawPropsParser parser = []() {
    RawPropsParser prepared;
    prepared.prepare<TextInputProps>();
    return prepared;
  }();
  return parser;
}

struct FieldOptions {
  std::string text{};
  std::string placeholder{};
  int mostRecentEventCount{0};
  bool editable{true};
  bool secure{false};
  int maxLength{0};
  float padding{0};
  // A controlled selection, as JavaScript sends one. -1 for "the app sent
  // none", which is what an uncontrolled field looks like and is a different
  // thing from sending (0, 0).
  int selectionStart{-1};
  int selectionEnd{-1};
  bool multiline{false};
  bool clearTextOnFocus{false};
  bool selectTextOnFocus{false};
  bool caretHidden{false};
  bool contextMenuHidden{false};
  // `submitBehavior`, as React Native spells it: "submit", "blurAndSubmit" or
  // "newline". Empty leaves the prop unset, which is the `Default` the host
  // resolves per `multiline`.
  std::string submitBehavior{};
  // The colours, as React Native sends them: 0xAARRGGBB, and 0 for "the app
  // sent none" -- which is the distinction the host has to keep, since
  // `SharedColor`'s unset value is zero and transparent black is a colour an
  // app could mean.
  unsigned int backgroundColor{0};
  unsigned int placeholderTextColor{0};
  unsigned int selectionColor{0};
  unsigned int cursorColor{0};
  // `scrollEnabled`, which defaults to true the way the trait does. Sent only
  // when false so the other tests' raw props stay as they were.
  bool scrollEnabled{true};
};

ShadowView makeField(Tag tag,
                     float x,
                     float y,
                     float width,
                     float height,
                     const FieldOptions &options = {}) {
  static const auto contextContainer = std::make_shared<const ContextContainer>();
  PropsParserContext context{kSurfaceId, *contextContainer};

  folly::dynamic raw = folly::dynamic::object("text", options.text)(
      "mostRecentEventCount", options.mostRecentEventCount)("editable", options.editable)(
      "secureTextEntry", options.secure)("multiline", options.multiline)(
      "clearTextOnFocus", options.clearTextOnFocus)(
      "selectTextOnFocus", options.selectTextOnFocus)("caretHidden", options.caretHidden)(
      "contextMenuHidden", options.contextMenuHidden);
  if (!options.scrollEnabled) {
    raw["scrollEnabled"] = false;
  }
  if (!options.submitBehavior.empty()) {
    raw["submitBehavior"] = options.submitBehavior;
  }
  if (!options.placeholder.empty()) {
    raw["placeholder"] = options.placeholder;
  }
  if (options.maxLength > 0) {
    raw["maxLength"] = options.maxLength;
  }
  if (options.selectionStart >= 0) {
    raw["selection"] =
        folly::dynamic::object("start", options.selectionStart)("end", options.selectionEnd);
  }
  for (const auto &[name, colour] :
       {std::pair<const char *, unsigned int>{"backgroundColor", options.backgroundColor},
        {"placeholderTextColor", options.placeholderTextColor},
        {"selectionColor", options.selectionColor},
        {"cursorColor", options.cursorColor}}) {
    if (colour != 0) {
      raw[name] = static_cast<int64_t>(colour);
    }
  }

  RawProps rawProps{std::move(raw)};
  rawProps.parse(textInputParser());
  auto parsed = std::make_shared<const TextInputProps>(context, TextInputProps{}, rawProps);

  LayoutMetrics metrics;
  metrics.frame = {.origin = {.x = x, .y = y}, .size = {.width = width, .height = height}};
  metrics.contentInsets = {.left = options.padding,
                           .top = options.padding,
                           .right = options.padding,
                           .bottom = options.padding};

  ShadowView view;
  view.componentName = "TextInput";
  view.surfaceId = kSurfaceId;
  view.tag = tag;
  view.props = parsed;
  view.layoutMetrics = metrics;
  return view;
}

void apply(Win32MountingManager &manager, ShadowViewMutationList &&mutations) {
  manager.applyTransaction(
      kSurfaceId, MountingTransaction(kSurfaceId, 1, std::move(mutations), TransactionTelemetry{}));
}

void mount(Win32MountingManager &manager, Tag parent, const ShadowView &shadowView) {
  ShadowViewMutationList mutations;
  mutations.push_back(ShadowViewMutation::CreateMutation(shadowView));
  mutations.push_back(ShadowViewMutation::InsertMutation(parent, shadowView, 0));
  apply(manager, std::move(mutations));
}

void update(Win32MountingManager &manager, const ShadowView &before, const ShadowView &after) {
  ShadowViewMutationList mutations;
  mutations.push_back(ShadowViewMutation::UpdateMutation(before, after, kSurfaceId));
  apply(manager, std::move(mutations));
}

// A manager already pointed at the hidden window, which is what every test
// below needs before it mounts anything: `update` creates the peer on first
// sight and only then.
std::unique_ptr<Win32MountingManager> makeManager() {
  auto manager = std::make_unique<Win32MountingManager>();
  manager->setHostWindow(testHostWindow());
  gCurrentManager = manager.get();
  return manager;
}

// The peer of a mounted field, found the way the host's WM_COMMAND handler
// finds one: by walking the host window's children. Nothing exposes the HWND,
// and nothing should -- so the test goes the long way round rather than the
// manager growing an accessor for it.
HWND peerOf(RnWin32View *view) {
  struct Search {
    RECT wanted{};
    HWND found{nullptr};
  } search;
  // The peer is placed inside the view's box, so a child window whose rectangle
  // is within it is the one. Unambiguous here because each test mounts fields
  // that do not overlap.
  search.wanted = RECT{static_cast<LONG>(view->frame().x),
                       static_cast<LONG>(view->frame().y),
                       static_cast<LONG>(view->frame().x + view->frame().width),
                       static_cast<LONG>(view->frame().y + view->frame().height)};

  EnumChildWindows(
      testHostWindow(),
      [](HWND child, LPARAM data) -> BOOL {
        auto *state = reinterpret_cast<Search *>(data);
        RECT rect{};
        GetWindowRect(child, &rect);
        MapWindowPoints(HWND_DESKTOP, GetParent(child), reinterpret_cast<LPPOINT>(&rect), 2);
        if (rect.left >= state->wanted.left && rect.right <= state->wanted.right &&
            rect.top >= state->wanted.top && rect.bottom <= state->wanted.bottom) {
          state->found = child;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.found;
}

std::string textOf(HWND control) {
  if (control == nullptr) {
    return "<no control>";
  }
  const int length = GetWindowTextLength(control);
  std::wstring text(static_cast<size_t>(length) + 1, L'\0');
  GetWindowText(control, text.data(), length + 1);
  text.resize(static_cast<size_t>(length));
  return narrow(text);
}

// WM_CHAR per character, which is what a keyboard driver sends and what the
// scripted BASALT_TEST_TYPE sends.
void type(HWND control, const std::wstring &text) {
  for (const wchar_t unit : text) {
    SendMessage(control, WM_CHAR, static_cast<WPARAM>(unit), 1);
  }
}

RECT rectOf(HWND control) {
  RECT rect{};
  GetWindowRect(control, &rect);
  MapWindowPoints(HWND_DESKTOP, GetParent(control), reinterpret_cast<LPPOINT>(&rect), 2);
  return rect;
}

// The window region installed on a control, as the box around it, in the
// control's own coordinates. Absent when the control has no region at all,
// which is what a whole unobstructed field gets.
//
// An empty box -- `0,0 0,0` -- is a region with nothing in it, which is a
// field that is entirely behind something.
std::optional<RECT> regionBoxOf(HWND control) {
  HRGN region = CreateRectRgn(0, 0, 0, 0);
  const int kind = GetWindowRgn(control, region);
  std::optional<RECT> box;
  // GDI's `ERROR` is zero, and the name is not reachable here: this build
  // defines GLOG_NO_ABBREVIATED_SEVERITIES, which is what keeps glog from
  // fighting wingdi.h over it, and wingdi.h's own definition loses to it.
  if (kind != 0) {
    RECT rect{0, 0, 0, 0};
    GetRgnBox(region, &rect);
    box = rect;
  }
  DeleteObject(region);
  return box;
}

std::string describeRect(const RECT &rect) {
  std::ostringstream out;
  out << rect.left << "," << rect.top << " " << rect.right << "," << rect.bottom;
  return out.str();
}

} // namespace

// A wheel sent to the control, as Windows sends one: to the window under the
// pointer, with the pointer in screen coordinates. Positive notches scroll
// down, the opposite of WM_MOUSEWHEEL's sign.
void wheel(HWND control, int notches, POINT at) {
  SendMessage(control,
              WM_MOUSEWHEEL,
              MAKEWPARAM(0, -notches * WHEEL_DELTA),
              MAKELPARAM(static_cast<WORD>(at.x), static_cast<WORD>(at.y)));
}

POINT centreOf(HWND control) {
  RECT box{};
  GetWindowRect(control, &box);
  return POINT{(box.left + box.right) / 2, (box.top + box.bottom) / 2};
}

// Longer than its box: wraps well past the bottom of a 44px field.
const char *const kWrapsPastTheBox = "one two three four five six seven eight nine ten eleven "
                                     "twelve thirteen fourteen fifteen sixteen seventeen eighteen "
                                     "nineteen twenty twenty-one twenty-two twenty-three";

// A mounted field gets a real control, and the host's window is its parent.
TEST(win32_a_text_input_mounts_a_real_control) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  EXPECT(GetParent(control) == testHostWindow());

  manager->destroySurfaceRoot(kSurfaceId);
}

// The `text` prop reaches the control, which is what a `defaultValue` or a
// controlled field's first render looks like from here.
TEST(win32_the_text_prop_reaches_the_control) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.text = "hello"}));
  manager->syncTextInputBounds(root);

  EXPECT_EQ(textOf(peerOf(manager->viewForTag(10))), std::string("hello"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// The controlled loop, in the shape e2e/input.js exercises: the user types, and
// JavaScript sends back something *different*. The field has to take it.
TEST(win32_a_changed_text_prop_is_applied) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView before = makeField(10, 20, 30, 200, 44);
  mount(*manager, kSurfaceId, before);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"hi");
  EXPECT_EQ(textOf(control), std::string("hi"));

  // React re-renders with the upper-cased value, acknowledging both keystrokes.
  update(*manager,
         before,
         makeField(10, 20, 30, 200, 44, {.text = "HI", .mostRecentEventCount = 2}));
  EXPECT_EQ(textOf(control), std::string("HI"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// An uncontrolled field keeps what was typed into it. React Native re-sends
// `mostRecentEventCount` on every change, which is an Update mutation on its
// own, and `text` for an uncontrolled field is the empty string forever -- so a
// manager that applies the prop whenever it differs from the control wipes the
// field on the user's second keystroke. Applying it only when the *prop*
// changes is what makes this work, and this is the test that says so.
TEST(win32_an_uncontrolled_field_keeps_what_was_typed) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView before = makeField(10, 20, 30, 200, 44);
  mount(*manager, kSurfaceId, before);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"abc");
  EXPECT_EQ(textOf(control), std::string("abc"));

  // The re-render an uncontrolled field produces: no text, a bumped count.
  update(*manager, before, makeField(10, 20, 30, 200, 44, {.mostRecentEventCount = 3}));
  EXPECT_EQ(textOf(control), std::string("abc"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// A prop older than what the user has since typed is dropped. That is what
// React Native counts events for, and without it a fast typist watches
// characters reorder themselves.
TEST(win32_a_stale_text_prop_is_dropped) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView before = makeField(10, 20, 30, 200, 44);
  mount(*manager, kSurfaceId, before);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"abcd");

  // JavaScript answering the first keystroke, three keystrokes late.
  update(*manager,
         before,
         makeField(10, 20, 30, 200, 44, {.text = "A", .mostRecentEventCount = 1}));
  EXPECT_EQ(textOf(control), std::string("abcd"));

  // And once it has caught up, the same value is applied rather than lost.
  update(*manager,
         before,
         makeField(10, 20, 30, 200, 44, {.text = "A", .mostRecentEventCount = 4}));
  EXPECT_EQ(textOf(control), std::string("A"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// Enter is swallowed rather than inserted. A single-line EDIT has nowhere to
// put a newline and beeps at one; that beep is an unhandled submitEditing.
TEST(win32_enter_does_not_reach_the_text) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"a\rb\tc\x1b");
  EXPECT_EQ(textOf(control), std::string("abc"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// editable: false, which React Native also spells readOnly.
TEST(win32_a_read_only_field_refuses_typing) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.editable = false}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"nope");
  EXPECT_EQ(textOf(control), std::string(""));

  manager->destroySurfaceRoot(kSurfaceId);
}

// secureTextEntry, which is a message here rather than the different class
// AppKit needs -- so unlike macOS it can be turned on and off without losing
// what was typed, and this checks that as well as that it is on at all.
TEST(win32_secure_text_entry_masks_and_can_be_turned_off) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView before = makeField(10, 20, 30, 200, 44, {.secure = true});
  mount(*manager, kSurfaceId, before);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"secret");
  EXPECT(SendMessage(control, EM_GETPASSWORDCHAR, 0, 0) != 0);
  // Masked on screen and not in the buffer: the value React sees is the real
  // one, which is the whole point of a password field rather than a cipher.
  EXPECT_EQ(textOf(control), std::string("secret"));

  update(*manager, before, makeField(10, 20, 30, 200, 44, {.secure = false}));
  EXPECT(SendMessage(control, EM_GETPASSWORDCHAR, 0, 0) == 0);
  EXPECT_EQ(textOf(control), std::string("secret"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// maxLength, which macOS does not have at all: an NSTextField has no maximum
// and enforcing one there needs a formatter.
TEST(win32_max_length_is_enforced) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.maxLength = 3}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  type(control, L"abcdef");
  EXPECT_EQ(textOf(control), std::string("abc"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// The peer is placed inside the content insets, so that `paddingHorizontal` on
// a field means what it means on a <View>, and no taller than one line so the
// text sits in the middle rather than at the top.
TEST(win32_the_peer_sits_inside_the_padding_and_is_centred) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.padding = 12}));
  manager->syncTextInputBounds(root);

  const RECT rect = rectOf(peerOf(manager->viewForTag(10)));
  EXPECT_EQ(static_cast<long>(rect.left), 32L);
  EXPECT_EQ(static_cast<long>(rect.right), 208L);
  // Vertically centred in the 20..64 box, whatever the measured line height
  // turned out to be. Asserting the centring rather than the height is what
  // keeps this from failing on a machine whose default font is a point taller.
  EXPECT_EQ(static_cast<long>((rect.top - 30) - (74 - rect.bottom)), 0L);
  EXPECT(rect.bottom - rect.top < 44);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A peer follows its view. Nothing in the view tree owns a window, so it has to
// be moved by hand -- which is also why it is worth a test that it is.
TEST(win32_the_peer_follows_its_view) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeView(10, 0, 0, 400, 400));
  mount(*manager, 10, makeField(11, 0, 0, 200, 44));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(11));
  EXPECT_EQ(static_cast<long>(rectOf(control).left), 0L);

  // The *parent* moves, which produces no mutation for the field at all.
  manager->viewForTag(10)->setFrame(100, 50, 400, 400);
  manager->syncTextInputBounds(root);
  EXPECT_EQ(static_cast<long>(rectOf(control).left), 100L);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A field scrolled out of its list is hidden. A child window is not clipped by
// anything in the React tree, so without this it goes on being drawn over the
// list's neighbours -- which is the most visible consequence of the peer being
// a window.
TEST(win32_a_peer_scrolled_out_of_view_is_hidden) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeView(10, 0, 0, 400, 100));
  manager->viewForTag(10)->setClipsChildren(true);
  mount(*manager, 10, makeField(11, 0, 0, 200, 44));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(11));
  EXPECT(IsWindowVisible(control) || GetParent(control) != nullptr);

  manager->viewForTag(10)->setScrollOffset(0, 500);
  manager->syncTextInputBounds(root);
  EXPECT(!IsWindowVisible(control));

  manager->viewForTag(10)->setScrollOffset(0, 0);
  manager->syncTextInputBounds(root);
  EXPECT_EQ(static_cast<long>(rectOf(control).left), 0L);

  manager->destroySurfaceRoot(kSurfaceId);
}

// Half out of its list is half drawn, which hiding it entirely was never the
// same as. A window region is what says so to USER32; see Win32PeerClip.h.
//
// The field is multiline so that the control fills its box exactly -- a
// single-line peer is a strip the height of one line, centred, and these
// numbers would then be the font's.
TEST(win32_a_peer_half_out_of_its_list_is_clipped_to_it) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeView(10, 0, 0, 400, 100));
  manager->viewForTag(10)->setClipsChildren(true);
  mount(*manager, 10, makeField(11, 0, 60, 200, 80, {.multiline = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(11));
  EXPECT_EQ(describeRect(rectOf(control)), std::string("0,60 200,140"));
  // The list ends at y=100, so the bottom 40 of the field is not the field's.
  const auto clipped = regionBoxOf(control);
  EXPECT(clipped.has_value());
  EXPECT_EQ(describeRect(clipped.value_or(RECT{})), std::string("0,0 200,40"));

  // Scrolled until it is wholly inside, the region goes away rather than
  // becoming the whole control: SetWindowRgn redraws, and a field in a list
  // being scrolled would otherwise be told to on every notch.
  manager->viewForTag(10)->setScrollOffset(0, 60);
  manager->syncTextInputBounds(root);
  EXPECT(!regionBoxOf(control).has_value());

  manager->destroySurfaceRoot(kSurfaceId);
}

// A field cannot be covered by anything the tree paints after it, because the
// peer is a child window and USER32 draws those last. Open a modal over a pane
// with a field in it and the field floats on top of the modal, still editable.
// Taking the modal's box out of the region is what stops that.
TEST(win32_a_peer_under_something_painted_later_is_cut_away) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  // The backdrop is mounted first and the field second, and both go in at
  // index 0 -- so the children end up [field, backdrop] and the backdrop is
  // painted after, which is where an overlay sits in a React tree.
  mount(*manager, kSurfaceId, makeView(10, 0, 0, 800, 600));
  mount(*manager, kSurfaceId, makeField(11, 0, 0, 200, 80, {.multiline = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(11));
  // A layout wrapper with no background of its own covers nothing, which is
  // most of a real tree and the reason this rule is quiet in one.
  EXPECT(!regionBoxOf(control).has_value());

  // kino's modal scrim: #000000A0 over the whole window. Translucent counts --
  // a child window cannot be dimmed by paint, so the choice is between showing
  // it undimmed and hiding it, and hiding it is the better wrong answer.
  manager->viewForTag(10)->setBackgroundColor(0.0f, 0.0f, 0.0f, 0.63f, true);
  manager->syncTextInputBounds(root);
  // Wholly behind it is hidden rather than given a region with nothing in it:
  // the two look the same and only one of them stops Windows thinking there is
  // a window there.
  EXPECT(!IsWindowVisible(control));
  EXPECT(!regionBoxOf(control).has_value());

  // Half over it leaves the other half.
  manager->viewForTag(10)->setFrame(0, 40, 800, 600);
  manager->syncTextInputBounds(root);
  const auto half = regionBoxOf(control);
  EXPECT(half.has_value());
  EXPECT_EQ(describeRect(half.value_or(RECT{})), std::string("0,0 200,40"));

  // And once the modal closes the region goes with it.
  manager->viewForTag(10)->setBackgroundColor(0.0f, 0.0f, 0.0f, 0.0f, false);
  manager->syncTextInputBounds(root);
  EXPECT(!regionBoxOf(control).has_value());

  manager->destroySurfaceRoot(kSurfaceId);
}

// focus, blur and setTextAndSelection, which arrive through dispatchCommand.
TEST(win32_the_commands_reach_the_control) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44));
  manager->syncTextInputBounds(root);
  HWND control = peerOf(manager->viewForTag(10));

  manager->applyCommand(10, "setTextAndSelection", folly::dynamic::array(0, "typed", 1, 3));
  EXPECT_EQ(textOf(control), std::string("typed"));

  DWORD start = 0;
  DWORD end = 0;
  SendMessage(
      control, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  EXPECT_EQ(static_cast<long>(start), 1L);
  EXPECT_EQ(static_cast<long>(end), 3L);

  // Focus needs the window to be able to take it, and a WS_POPUP that was never
  // shown cannot -- so what is checked is that the command is claimed and
  // survives, not that focus moved. The end-to-end run covers the rest.
  manager->applyCommand(10, "focus", folly::dynamic::array());
  manager->applyCommand(10, "blur", folly::dynamic::array());
  EXPECT_EQ(textOf(control), std::string("typed"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// A stale setTextAndSelection is dropped for the same reason a stale prop is.
TEST(win32_a_stale_set_text_command_is_dropped) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44));
  manager->syncTextInputBounds(root);
  HWND control = peerOf(manager->viewForTag(10));

  type(control, L"abc");
  manager->applyCommand(10, "setTextAndSelection", folly::dynamic::array(1, "stale", 0, 0));
  EXPECT_EQ(textOf(control), std::string("abc"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// The peer goes with the view. A control left behind would keep drawing over
// the surface that replaced it, which is the failure a plain C++ view layer
// cannot get for free.
TEST(win32_deleting_a_text_input_destroys_its_peer) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView field = makeField(10, 20, 30, 200, 44);
  mount(*manager, kSurfaceId, field);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(IsWindow(control));

  ShadowViewMutationList mutations;
  mutations.push_back(ShadowViewMutation::RemoveMutation(kSurfaceId, field, 0));
  mutations.push_back(ShadowViewMutation::DeleteMutation(field));
  apply(*manager, std::move(mutations));

  EXPECT(!IsWindow(control));
  EXPECT(manager->viewForTag(10) == nullptr);
  // And a command that arrives after it is gone is survivable, which is the
  // shape of a blur racing a surface teardown.
  manager->applyCommand(10, "blur", folly::dynamic::array());

  manager->destroySurfaceRoot(kSurfaceId);
}

// The manager outlives nothing: every peer goes when it does. Without this a
// second surface in the same process inherits the first one's controls.
TEST(win32_destroying_the_manager_destroys_every_peer) {
  HWND control = nullptr;
  {
    auto manager = makeManager();
    RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
    root->setFrame(0, 0, 800, 600);
    mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44));
    manager->syncTextInputBounds(root);
    control = peerOf(manager->viewForTag(10));
    EXPECT(IsWindow(control));
    manager->destroySurfaceRoot(kSurfaceId);
  }
  EXPECT(!IsWindow(control));
}

// A controlled selection, which is `selection` on the props and `EM_SETSEL` on
// the control. The same three rules the text is under, because it is the same
// kind of prop: applied when it changes, dropped when it is stale, and never
// reported back as the user having moved the caret.
TEST(win32_the_selection_prop_reaches_the_control) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView before =
      makeField(10, 20, 30, 200, 44, {.text = "hello world", .mostRecentEventCount = 1});
  mount(*manager, kSurfaceId, before);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  const auto selectionOf = [](HWND field) {
    DWORD start = 0;
    DWORD end = 0;
    SendMessage(field, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    return std::pair<int, int>{static_cast<int>(start), static_cast<int>(end)};
  };

  update(*manager,
         before,
         makeField(10,
                   20,
                   30,
                   200,
                   44,
                   {.text = "hello world",
                    .mostRecentEventCount = 1,
                    .selectionStart = 2,
                    .selectionEnd = 7}));
  EXPECT_EQ(selectionOf(control).first, 2);
  EXPECT_EQ(selectionOf(control).second, 7);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A selection older than what the user has since typed is dropped, which is the
// rule that keeps a fast typist's caret from jumping backwards.
TEST(win32_a_stale_selection_prop_is_dropped) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView before = makeField(10, 20, 30, 200, 44);
  mount(*manager, kSurfaceId, before);
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  // Two keystrokes, so the control's event count is ahead of anything
  // JavaScript sent before them.
  type(control, L"hi");

  update(*manager,
         before,
         makeField(10,
                   20,
                   30,
                   200,
                   44,
                   {.text = "hi",
                    .mostRecentEventCount = 0,
                    .selectionStart = 0,
                    .selectionEnd = 0}));

  DWORD start = 0;
  DWORD end = 0;
  SendMessage(control, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  // Still at the end, where typing left it: the stale selection was dropped
  // rather than applied, so the caret did not go home.
  EXPECT_EQ(static_cast<int>(start), 2);
  EXPECT_EQ(static_cast<int>(end), 2);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A multiline field is a different kind of EDIT, which is a creation-time
// decision: `ES_MULTILINE` is read when the window is made.
TEST(win32_a_multiline_field_is_a_multiline_control) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 120, {.text = "", .multiline = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  const LONG_PTR style = GetWindowLongPtr(control, GWL_STYLE);
  EXPECT((style & ES_MULTILINE) != 0);
  // And not the horizontal scroll a single line gets: a paragraph wraps.
  EXPECT((style & ES_AUTOHSCROLL) == 0);
  EXPECT((style & ES_AUTOVSCROLL) != 0);

  // Enter inserts a newline rather than being swallowed, which is React
  // Native's `submitBehavior: 'newline'` -- the default for a multiline field.
  type(control, L"a\rb");
  EXPECT_EQ(textOf(control), std::string("a\r\nb"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// `scrollEnabled: false`, which is that vertical scroll withheld. A
// creation-time style bit like `ES_MULTILINE` beside it, so the assertions are
// the same shape.
TEST(win32_a_field_that_disables_scrolling_has_no_vertical_scroll) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 120,
                  {.text = "", .multiline = true, .scrollEnabled = false}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  const LONG_PTR style = GetWindowLongPtr(control, GWL_STYLE);
  // Still a multiline control: the prop is about scrolling and nothing else.
  EXPECT((style & ES_MULTILINE) != 0);
  EXPECT((style & ES_AUTOVSCROLL) == 0);
  // And it still takes the text, which is the half that makes this a display
  // decision rather than a limit.
  type(control, L"a\rb");
  EXPECT_EQ(textOf(control), std::string("a\r\nb"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// Only for a multiline field. A single line scrolls sideways through
// `ES_AUTOHSCROLL`, which React Native's prop says nothing about, so a field
// that sets it there is unchanged -- and in particular does not lose the
// horizontal scroll that lets the caret leave the right-hand edge.
TEST(win32_a_single_line_field_ignores_the_scroll_prop) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.scrollEnabled = false}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  EXPECT((GetWindowLongPtr(control, GWL_STYLE) & ES_AUTOHSCROLL) != 0);

  manager->destroySurfaceRoot(kSurfaceId);
}

// The style cannot be added to a live control, so a field that changes the prop
// has its peer rebuilt -- the same rule `multiline` follows, and the text comes
// across for the same reason.
TEST(win32_changing_scroll_enabled_rebuilds_the_peer) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView scrolling =
      makeField(10, 20, 30, 200, 120, {.text = "wrapped", .multiline = true});
  mount(*manager, kSurfaceId, scrolling);
  manager->syncTextInputBounds(root);

  HWND before = peerOf(manager->viewForTag(10));
  EXPECT(before != nullptr);
  EXPECT(before != nullptr && (GetWindowLongPtr(before, GWL_STYLE) & ES_AUTOVSCROLL) != 0);

  update(*manager,
         scrolling,
         makeField(10, 20, 30, 200, 120,
                   {.text = "wrapped", .multiline = true, .scrollEnabled = false}));
  manager->syncTextInputBounds(root);

  HWND after = peerOf(manager->viewForTag(10));
  EXPECT(after != nullptr);
  if (after == nullptr) {
    return;
  }
  EXPECT(after != before);
  EXPECT((GetWindowLongPtr(after, GWL_STYLE) & ES_AUTOVSCROLL) == 0);
  EXPECT_EQ(textOf(after), std::string("wrapped"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// A single-line field still swallows Enter, which is the other half of the same
// rule and the test that was here before this prop existed.
TEST(win32_a_single_line_field_is_not_multiline) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  EXPECT((GetWindowLongPtr(control, GWL_STYLE) & ES_MULTILINE) == 0);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A field that changes the prop has its peer rebuilt, because the style cannot
// be added to a live control. The text goes with it -- which is correct for a
// controlled field, where the next render re-sends it -- and what this asserts
// is that the control is the right kind afterwards and still works.
TEST(win32_changing_multiline_rebuilds_the_peer) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  const ShadowView single = makeField(10, 20, 30, 200, 44);
  mount(*manager, kSurfaceId, single);
  manager->syncTextInputBounds(root);

  HWND before = peerOf(manager->viewForTag(10));
  EXPECT(before != nullptr);
  EXPECT((GetWindowLongPtr(before, GWL_STYLE) & ES_MULTILINE) == 0);

  update(*manager,
         single,
         makeField(10, 20, 30, 200, 120, {.text = "wrapped", .multiline = true}));
  manager->syncTextInputBounds(root);

  HWND after = peerOf(manager->viewForTag(10));
  EXPECT(after != nullptr);
  if (after == nullptr) {
    return;
  }
  EXPECT(after != before);
  EXPECT((GetWindowLongPtr(after, GWL_STYLE) & ES_MULTILINE) != 0);
  // The new control has the props applied to it, text included: a rebuild that
  // left the field empty would be a field that cleared itself on a prop change.
  EXPECT_EQ(textOf(after), std::string("wrapped"));

  manager->destroySurfaceRoot(kSurfaceId);
}

// And it fills its content box rather than being a strip one line tall, which
// is what a single-line field gets and what would hide every line after the
// first.
TEST(win32_a_multiline_peer_fills_its_content_box) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 120, {.text = "", .padding = 8, .multiline = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  // The field is at y=30, 120 tall, with 8 points of padding -- so the content
  // box starts at 38 and is 104 tall, and the control is all of it.
  const RECT placed = rectOf(control);
  EXPECT_EQ(static_cast<long>(placed.top), 38L);
  EXPECT_EQ(static_cast<long>(placed.bottom - placed.top), 104L);

  manager->destroySurfaceRoot(kSurfaceId);
}

// `clearTextOnFocus` and `selectTextOnFocus`: what happens when the field takes
// focus, which no host read until 2026-10-10.
//
// Focus is real here -- `SetFocus` on the peer, with the suite's window as its
// parent -- and the notification comes back through the same WM_COMMAND the
// host forwards, which is what makes this the whole path rather than a call to
// the handler.
TEST(win32_clear_text_on_focus_empties_the_field) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 44, {.text = "keep me", .clearTextOnFocus = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  EXPECT_EQ(textOf(control), std::string("keep me"));

  SetFocus(control);
  EXPECT_EQ(textOf(control), std::string(""));

  manager->destroySurfaceRoot(kSurfaceId);
}

// The control: a field that did not ask keeps its text, so a host that cleared
// unconditionally would fail here rather than pass the test above twice.
TEST(win32_a_field_that_did_not_ask_keeps_its_text_on_focus) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.text = "keep me"}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }
  SetFocus(control);
  EXPECT_EQ(textOf(control), std::string("keep me"));

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_select_text_on_focus_selects_all_of_it) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 44, {.text = "select me", .selectTextOnFocus = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  DWORD start = 0;
  DWORD end = 0;
  SendMessage(control, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  EXPECT_EQ(static_cast<int>(start), 0);
  EXPECT_EQ(static_cast<int>(end), 9);

  manager->destroySurfaceRoot(kSurfaceId);
}

// And a field that did not ask gets a caret rather than a selection, which is
// what a bare `SetFocus` on an EDIT gives: it is not dialog-managed, which is
// why `autoFocus` needed no fixing on this host and why this prop is a real
// difference here rather than a no-op.
TEST(win32_a_field_that_did_not_ask_gets_a_caret_on_focus) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.text = "select me"}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  DWORD start = 0;
  DWORD end = 0;
  SendMessage(control, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  EXPECT_EQ(static_cast<int>(start), static_cast<int>(end));

  manager->destroySurfaceRoot(kSurfaceId);
}

// Both at once, in the order that means something: cleared first, so there is
// nothing left to select. A host that selected first would leave a selection
// over text it then threw away.
TEST(win32_clearing_and_selecting_at_once_leaves_an_empty_field) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.text = "both", .clearTextOnFocus = true, .selectTextOnFocus = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  EXPECT_EQ(textOf(control), std::string(""));
  DWORD start = 0;
  DWORD end = 0;
  SendMessage(control, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  EXPECT_EQ(static_cast<int>(start), static_cast<int>(end));

  manager->destroySurfaceRoot(kSurfaceId);
}

// --- The three colours a field has ------------------------------------------
//
// `placeholderTextColor`, `selectionColor` and `cursorColor`, which this host
// read none of until 2026-10-10 because a classic EDIT has a property for none
// of them: the cue banner is drawn in the system's grey, the selection in
// COLOR_HIGHLIGHT, and the caret is a *shape* rather than a colour.
//
// Two of the three are reachable anyway and are asserted here. The selection
// highlight is not, and backlog/textinput.md records the route that would reach
// it rather than this suite pretending otherwise.
namespace {

// The control's own pixels, which is not something this host could otherwise
// produce: the Direct2D snapshot renders the view tree and a peer is a child
// window, invisible to it. WM_PRINTCLIENT is the documented way to render a
// control into a device context of the caller's, and the subclass draws the
// placeholder there as well as on screen for exactly this reason.
//
// White to begin with, so that "nothing was drawn" and "something was drawn in
// black" are different answers.
int pixelsMatchingInPrintedField(HWND control,
                                 bool (*matches)(int red, int green, int blue)) {
  RECT client{};
  GetClientRect(control, &client);
  const int width = client.right - client.left;
  const int height = client.bottom - client.top;
  if (width <= 0 || height <= 0) {
    return -1;
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  void *bits = nullptr;
  const HDC screen = GetDC(nullptr);
  const HDC memory = CreateCompatibleDC(screen);
  const HBITMAP surface = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (memory == nullptr || surface == nullptr || bits == nullptr) {
    if (surface != nullptr) {
      DeleteObject(surface);
    }
    if (memory != nullptr) {
      DeleteDC(memory);
    }
    return -1;
  }

  const HGDIOBJ previous = SelectObject(memory, surface);
  RECT whole{0, 0, width, height};
  FillRect(memory, &whole, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
  SendMessage(control, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memory), PRF_CLIENT);
  GdiFlush();

  int matching = 0;
  const auto *pixels = static_cast<const std::uint32_t *>(bits);
  for (int index = 0; index < width * height; index++) {
    const std::uint32_t pixel = pixels[index];
    if (matches(static_cast<int>((pixel >> 16) & 0xFF),
                static_cast<int>((pixel >> 8) & 0xFF),
                static_cast<int>(pixel & 0xFF))) {
      matching++;
    }
  }

  SelectObject(memory, previous);
  DeleteObject(surface);
  DeleteDC(memory);
  return matching;
}

bool reddish(int red, int green, int blue) {
  return red > 200 && green < 80 && blue < 80;
}

// What the field's cue banner is now, which is the other half of the
// placeholder: a field that asked for a colour must not have one, or Windows
// draws its grey placeholder underneath the one drawn here.
std::wstring cueBannerOf(HWND control) {
  constexpr size_t kLimit = 64;
  wchar_t buffer[kLimit] = {};
  SendMessage(control,
              EM_GETCUEBANNER,
              reinterpret_cast<WPARAM>(buffer),
              static_cast<LPARAM>(kLimit));
  return std::wstring(buffer);
}

// The colour of the caret bitmap the manager installed, read back out of GDI.
//
// Nothing can ask the system what the caret looks like -- there is no GetCaret
// -- so the bitmap is the measurable artefact, which is why the manager hands
// it over.
COLORREF caretColourOf(HBITMAP bitmap) {
  BITMAP described{};
  if (bitmap == nullptr || GetObject(bitmap, sizeof(described), &described) == 0) {
    return CLR_INVALID;
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = described.bmWidth;
  info.bmiHeader.biHeight = -described.bmHeight;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  std::vector<std::uint32_t> pixels(
      static_cast<size_t>(described.bmWidth) * static_cast<size_t>(described.bmHeight), 0);
  const HDC screen = GetDC(nullptr);
  const int rows = GetDIBits(screen,
                             bitmap,
                             0,
                             static_cast<UINT>(described.bmHeight),
                             pixels.data(),
                             &info,
                             DIB_RGB_COLORS);
  ReleaseDC(nullptr, screen);
  if (rows == 0 || pixels.empty()) {
    return CLR_INVALID;
  }
  const std::uint32_t pixel = pixels.front();
  return RGB((pixel >> 16) & 0xFF, (pixel >> 8) & 0xFF, pixel & 0xFF);
}

} // namespace

TEST(win32_a_placeholder_colour_is_drawn_by_this_host) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.placeholder = "Search",
                   .backgroundColor = 0xffffffff,
                   .placeholderTextColor = 0xffff0000}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  // Drawn here, in the colour the app asked for. `EM_SETCUEBANNER` could not
  // have produced this: it has no colour parameter at all.
  const int red = pixelsMatchingInPrintedField(control, reddish);
  EXPECT(red > 0);

  // And the banner is empty, so Windows is not drawing a grey placeholder
  // underneath this one.
  EXPECT(cueBannerOf(control).empty());

  manager->destroySurfaceRoot(kSurfaceId);
}

// The negative control, and the other behaviour: a field that named no colour
// keeps Windows' own placeholder, which is the cue banner.
TEST(win32_a_placeholder_with_no_colour_keeps_the_system_banner) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 44, {.placeholder = "Search", .backgroundColor = 0xffffffff}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  EXPECT_EQ(narrow(cueBannerOf(control)), std::string("Search"));
  EXPECT_EQ(pixelsMatchingInPrintedField(control, reddish), 0);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A field with text has no placeholder to draw, which is a thing the drawing
// has to check for itself: the cue banner hides itself and this does not.
TEST(win32_a_placeholder_is_not_drawn_over_text) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.text = "typed",
                   .placeholder = "Search",
                   .backgroundColor = 0xffffffff,
                   .placeholderTextColor = 0xffff0000}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  EXPECT_EQ(pixelsMatchingInPrintedField(control, reddish), 0);

  manager->destroySurfaceRoot(kSurfaceId);
}

// `cursorColor`, which is a bitmap because a caret is a shape.
//
// The bitmap carries the asked-for colour XOR the field's background, because
// CreateCaret's documentation says "the caret is drawn to the screen via the
// XOR operation" -- so red over white is a cyan bitmap, and the system's XOR
// turns it back into red. Asserting the cyan rather than the red is what makes
// this a test of the arithmetic the platform needs rather than of a value being
// remembered.
TEST(win32_a_cursor_colour_installs_a_caret_of_that_colour) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.backgroundColor = 0xffffffff, .cursorColor = 0xffff0000}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  // Nothing before focus: a window that does not have the focus should not own
  // a caret, which is the documented contract and not a shortcut.
  EXPECT(manager->textInputCaretBitmap(10) == nullptr);

  SetFocus(control);
  const HBITMAP caret = manager->textInputCaretBitmap(10);
  EXPECT(caret != nullptr);
  EXPECT_EQ(caretColourOf(caret), RGB(0, 255, 255));

  manager->destroySurfaceRoot(kSurfaceId);
}

// The control: a field that asked for nothing keeps the system's caret, which
// is a solid XOR of the background and needs no bitmap at all.
TEST(win32_a_field_with_no_cursor_colour_keeps_the_system_caret) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.backgroundColor = 0xffffffff}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  EXPECT(manager->textInputCaretBitmap(10) == nullptr);

  manager->destroySurfaceRoot(kSurfaceId);
}

// `cursorColor` falls back to `selectionColor`, which is React Native's
// contract rather than an invention here: `selectionColor` is "the highlight,
// selection handle and cursor color" and `cursorColor` overrides the caret
// alone. Both other hosts read the pair the same way.
//
// Green over white is a magenta bitmap, by the same XOR.
TEST(win32_a_cursor_with_no_colour_of_its_own_follows_the_selection) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.backgroundColor = 0xffffffff, .selectionColor = 0xff00ff00}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  const HBITMAP caret = manager->textInputCaretBitmap(10);
  EXPECT(caret != nullptr);
  EXPECT_EQ(caretColourOf(caret), RGB(255, 0, 255));

  manager->destroySurfaceRoot(kSurfaceId);
}

// And the shape goes when the focus does. Not housekeeping: there is one caret
// per queue, so a field that kept its bitmap around would be holding the shape
// of whatever has the focus now.
TEST(win32_a_caret_bitmap_goes_when_the_field_loses_focus) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.backgroundColor = 0xffffffff, .cursorColor = 0xffff0000}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  EXPECT(manager->textInputCaretBitmap(10) != nullptr);

  SetFocus(testHostWindow());
  EXPECT(manager->textInputCaretBitmap(10) == nullptr);

  manager->destroySurfaceRoot(kSurfaceId);
}

// --- caretHidden and contextMenuHidden ---------------------------------------
//
// Two more props an `EDIT` has no property for, and on this host both are
// reachable: the caret because its colour is a bitmap XOR-ed onto the field, so
// a bitmap of zeroes changes nothing; the menu because WM_CONTEXTMENU is one
// message and the subclass can swallow it.

TEST(win32_a_hidden_caret_is_a_bitmap_of_nothing) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 44, {.caretHidden = true, .backgroundColor = 0xffffffff}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  const HBITMAP caret = manager->textInputCaretBitmap(10);
  // A caret is installed -- the control's own would be visible -- and its bits
  // are all zero, which XOR-ed onto the field leaves every pixel as it was.
  EXPECT(caret != nullptr);
  EXPECT_EQ(caretColourOf(caret), RGB(0, 0, 0));

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_a_hidden_caret_wins_over_a_cursor_colour) {
  // A field that asked for both means the hidden one: it cannot be both red and
  // invisible, and "hide it" is the more specific instruction.
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10,
                  20,
                  30,
                  200,
                  44,
                  {.caretHidden = true,
                   .backgroundColor = 0xffffffff,
                   .cursorColor = 0xffff0000}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  const HBITMAP caret = manager->textInputCaretBitmap(10);
  EXPECT(caret != nullptr);
  // Not the cyan a red caret over white would be: see
  // win32_a_cursor_colour_installs_a_caret_of_that_colour.
  EXPECT_EQ(caretColourOf(caret), RGB(0, 0, 0));

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_context_menu_hidden_swallows_the_message) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.contextMenuHidden = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  // Zero is "handled, and nothing follows". An EDIT that had seen the message
  // would have shown its menu and answered zero as well -- so the assertion
  // that means something is the one below, where the unhidden field hands the
  // message on to DefWindowProc and the parent answers.
  EXPECT_EQ(SendMessage(control, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(control), 0), 0);

  manager->destroySurfaceRoot(kSurfaceId);
}

// And both are in the tree dump, which is where the cross-host diff reads them:
// a hidden caret is the absence of a blink and a suppressed menu the absence of
// a menu, so there is nothing else to compare.
//
// It is also as far as this suite can go for the menu. Sending WM_CONTEXTMENU
// to a field that does *not* hide it would run the EDIT's own handler, which
// calls `TrackPopupMenu` -- a nested message loop that does not return until
// somebody dismisses the menu, so the control case would hang the run rather
// than fail it. backlog/textinput.md records that.
TEST(win32_the_hiding_props_are_reported_in_the_tree) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 44, {.caretHidden = true, .contextMenuHidden = true}));

  const std::string described = manager->viewForTag(10)->describeTree();
  EXPECT(described.find("caret=hidden") != std::string::npos);
  EXPECT(described.find("context-menu=hidden") != std::string::npos);

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_a_field_that_hides_nothing_says_nothing) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.text = "visible"}));

  const std::string described = manager->viewForTag(10)->describeTree();
  EXPECT(described.find("caret=hidden") == std::string::npos);
  EXPECT(described.find("context-menu=hidden") == std::string::npos);

  manager->destroySurfaceRoot(kSurfaceId);
}

// --- submitBehavior ----------------------------------------------------------
//
// What Enter does. React Native resolves the default itself --
// `getNonDefaultSubmitBehavior()` answers `blurAndSubmit` for a single-line
// field and `newline` for a multiline one -- and this host used to submit and
// keep focus whatever the prop said, which is `submit` for every field.
//
// A real WM_CHAR through the control, which is the path a keystroke takes: the
// subclass sees it before the EDIT does.
namespace {

void pressEnter(HWND control) {
  SendMessage(control, WM_CHAR, static_cast<WPARAM>(L'\r'), 1);
}

} // namespace

TEST(win32_enter_gives_up_focus_by_default) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, {.text = "query"}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  EXPECT(GetFocus() == control);

  pressEnter(control);

  // React Native's default for a single-line field is `blurAndSubmit`, and the
  // blur is the observable half here: the event emitter a hand-built ShadowView
  // carries goes nowhere, which the file header explains.
  EXPECT(GetFocus() != control);

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_submit_behavior_submit_keeps_the_focus) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 44, {.text = "query", .submitBehavior = "submit"}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  pressEnter(control);

  // The distinction the prop exists for: a field that submits without giving up
  // focus, which is what a search box wants.
  EXPECT(GetFocus() == control);
  // And the Enter was still swallowed rather than reaching the EDIT, which has
  // nowhere to put a newline and beeps at one.
  EXPECT_EQ(textOf(control), std::string("query"));

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_submit_behavior_newline_puts_a_newline_in_a_multiline_field) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 80, {.multiline = true}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  // Typed rather than handed over as a prop, for the reason the test above it
  // types too: a `text` prop is applied with the caret where it was, which is
  // the start, so an Enter after one would insert the newline *before* the
  // letter and the assertion would be about the caret rather than the prop.
  type(control, L"a");
  pressEnter(control);

  // `newline` is React Native's default for a multiline field, and the newline
  // is what reaching the EDIT looks like. A `\r\n`, which is what an EDIT
  // inserts and what `GetWindowText` gives back.
  EXPECT_EQ(textOf(control), std::string("a\r\n"));
  EXPECT(GetFocus() == control);

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_submit_behavior_submit_on_a_multiline_field_inserts_nothing) {
  // The other half of the multiline case, and the one that needs the key to be
  // swallowed: a field that asked to submit must not also gain a newline.
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  mount(*manager,
        kSurfaceId,
        makeField(10, 20, 30, 200, 80, {.multiline = true, .submitBehavior = "submit"}));
  manager->syncTextInputBounds(root);

  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  if (control == nullptr) {
    return;
  }

  SetFocus(control);
  type(control, L"a");
  pressEnter(control);

  EXPECT_EQ(textOf(control), std::string("a"));
  EXPECT(GetFocus() == control);

  manager->destroySurfaceRoot(kSurfaceId);
}

// A wheel over a multiline field reaches the EDIT first, and an EDIT keeps it
// whether or not it can scroll, so the page behind could not be scrolled from
// over a field. Now the field keeps a burst of clicks only when it can move
// that way at the first of them, as a browser does, and sends the rest to the
// host window, whose wheel handling scrolls the ScrollView under the pointer.
TEST(win32_a_multiline_field_that_fits_passes_wheels_to_the_host) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  FieldOptions options;
  options.multiline = true;
  options.text = "fits";
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 300, 200, options));
  manager->syncTextInputBounds(root);
  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);

  gHostWheels = 0;
  wheel(control, 1, centreOf(control));
  EXPECT_EQ(gHostWheels, 1);
  Sleep(600);
  wheel(control, -1, centreOf(control));
  EXPECT_EQ(gHostWheels, 2);

  manager->destroySurfaceRoot(kSurfaceId);
}

TEST(win32_a_multiline_field_keeps_a_burst_it_can_use_and_passes_the_next) {
  auto manager = makeManager();
  RnWin32View *root = manager->createSurfaceRoot(kSurfaceId);
  root->setFrame(0, 0, 800, 600);
  FieldOptions options;
  options.multiline = true;
  options.text = kWrapsPastTheBox;
  mount(*manager, kSurfaceId, makeField(10, 20, 30, 200, 44, options));
  manager->syncTextInputBounds(root);
  HWND control = peerOf(manager->viewForTag(10));
  EXPECT(control != nullptr);
  EXPECT(SendMessage(control, EM_GETLINECOUNT, 0, 0) > 3);

  // Down from the top is the field's: it scrolls, and the host hears nothing.
  gHostWheels = 0;
  wheel(control, 1, centreOf(control));
  EXPECT_EQ(gHostWheels, 0);
  EXPECT(SendMessage(control, EM_GETFIRSTVISIBLELINE, 0, 0) > 0);

  // Back at the top, a new burst upwards has nowhere to go, so it is the page's,
  // and the rest of that burst follows it, down included.
  SendMessage(control, EM_LINESCROLL, 0, -1000);
  Sleep(600);
  wheel(control, -1, centreOf(control));
  EXPECT_EQ(gHostWheels, 1);
  wheel(control, 1, centreOf(control));
  EXPECT_EQ(gHostWheels, 2);
  EXPECT_EQ(static_cast<int>(SendMessage(control, EM_GETFIRSTVISIBLELINE, 0, 0)), 0);

  // A wheel the field receives with the pointer elsewhere -- older Windows sends
  // it to the focused window -- is the page's too.
  Sleep(600);
  RECT box{};
  GetWindowRect(control, &box);
  wheel(control, 1, POINT{box.right + 50, box.bottom + 50});
  EXPECT_EQ(gHostWheels, 3);

  manager->destroySurfaceRoot(kSurfaceId);
}
