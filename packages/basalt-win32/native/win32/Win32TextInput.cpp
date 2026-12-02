#include "Win32TextInput.h"

#include "DirectWriteLayout.h"
#include "DragAndDrop.h"
#include "TextChecking.h"
#include "Win32PeerClip.h"
#include "Win32InputScopes.h"
#include "Win32Strings.h"

#include <react/renderer/components/iostextinput/TextInputProps.h>

#include <commctrl.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <cmath>
#include <vector>

// Visual styles, which an EDIT needs for two things: the cue banner that backs
// `placeholder` is a comctl32 v6 message and silently does nothing without it,
// and a v5 EDIT looks like Windows 95 next to everything else on the screen.
// Declared here rather than in a .manifest file so that running the binary
// straight out of the build directory behaves the same as running an installed
// one -- the same argument SetProcessDpiAwarenessContext makes in main.
#pragma comment(linker,                                    \
                "\"/manifestdependency:type='win32' "      \
                "name='Microsoft.Windows.Common-Controls' " \
                "version='6.0.0.0' "                       \
                "processorArchitecture='*' "               \
                "publicKeyToken='6595b64144ccf1df' "       \
                "language='*'\"")

namespace basalt {

using facebook::react::AttributedString;
using facebook::react::ShadowView;
using facebook::react::Tag;
using facebook::react::TextInputEventEmitter;
using facebook::react::TextInputProps;
using win32::narrow;
using win32::RnTextAlign;
using win32::RnTextStyle;
using win32::RnWin32View;
using win32::widen;

namespace {

// One id for every peer. An EDIT's notifications arrive as WM_COMMAND with a
// control id, and the id is only used to tell "this is one of ours" from "this
// is a menu item"; which control it was comes from the HWND in lparam.
constexpr WORD kControlId = 0x4200;

// SetWindowSubclass takes an id of its own, distinct from the control id.
constexpr UINT_PTR kSubclassId = 1;

// What a password field shows instead of the character. Windows' own default is
// a bullet under visual styles; naming it means the two other desktops and this
// one agree about what secureTextEntry looks like.
constexpr wchar_t kPasswordCharacter = L'\x25CF';

COLORREF toColorRef(const float components[4]) {
  const auto channel = [](float value) {
    return static_cast<int>(std::clamp(value, 0.0F, 1.0F) * 255.0F + 0.5F);
  };
  return RGB(channel(components[0]), channel(components[1]), channel(components[2]));
}

// Where a peer is placed and what of it is still the peer's: see
// win32/Win32PeerClip.h, which is the whole of the geometry. It lives there
// rather than here so that it can be tested against a view tree with no window
// and no React Native, the same split Win32TitleBarLayout made.
//
// Translation only: an EDIT is a window and a window cannot be rotated, so a
// transformed field's peer sits where the untransformed one would. That is a
// real difference from the painted view behind it, and there is no cheap fix --
// see the header.

RECT intersectRects(const RECT &a, const RECT &b) {
  return RECT{std::max(a.left, b.left),
              std::max(a.top, b.top),
              std::min(a.right, b.right),
              std::min(a.bottom, b.bottom)};
}

RECT offsetBy(const RECT &rect, LONG dx, LONG dy) {
  return RECT{rect.left + dx, rect.top + dy, rect.right + dx, rect.bottom + dy};
}

bool sameShape(const std::vector<RECT> &a, const std::vector<RECT> &b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i].left != b[i].left || a[i].top != b[i].top || a[i].right != b[i].right ||
        a[i].bottom != b[i].bottom) {
      return false;
    }
  }
  return true;
}

} // namespace

Win32TextInputManager::Win32TextInputManager(EmitterLookup lookup) : lookup_(std::move(lookup)) {}

Win32TextInputManager::~Win32TextInputManager() {
  for (auto &[tag, entry] : entries_) {
    destroyPeer(entry);
  }
}

void Win32TextInputManager::setHostWindow(HWND window) {
  host_ = window;
}

// ---------------------------------------------------------------------------
// Mutations
// ---------------------------------------------------------------------------

void Win32TextInputManager::update(RnWin32View *view, const ShadowView &shadowView) {
  const Tag tag = shadowView.tag;
  auto [it, inserted] = entries_.try_emplace(tag);
  Entry &entry = it->second;

  entry.view = view;
  entry.tag = tag;
  entry.owner = this;

  const auto props = std::dynamic_pointer_cast<const TextInputProps>(shadowView.props);

  // `multiline` decides which kind of EDIT this is, and that is a creation-time
  // decision: `ES_MULTILINE` cannot be added to a live control -- the style bit
  // is read when the window is made, and setting it afterwards leaves a control
  // that still behaves as one line. So a field that changes the prop has its
  // peer rebuilt, which is rare enough to be worth the simplicity: React Native
  // apps choose multiline per field rather than toggling it.
  // `acceptDragAndDropTypes`: the kinds this field will take on a drop, which
  // makes it a drop target in the sense core/DragAndDrop.h means. Android
  // implements the prop as a filter over the platform's own drop handling and
  // this is that filter: a list naming only text refuses a dragged file, so
  // the cursor says no before the drop rather than the app rejecting it after.
  //
  // Cleared when the prop goes away, which is the case a field that stops
  // accepting must not keep accepting.
  if (view != nullptr) {
    view->setDropAccepts(props != nullptr && props->acceptDragAndDropTypes.has_value()
                             ? dropAcceptsFromTypes(*props->acceptDragAndDropTypes)
                             : DropAcceptsNone);
  }

  const bool multiline = props != nullptr && props->multiline;
  // `scrollEnabled`, the other creation-time style bit. React Native documents
  // it as multiline-only -- a single line scrolls sideways through
  // `ES_AUTOHSCROLL` and the prop says nothing about that -- so it is only
  // compared for a multiline field, and a single-line one that sets it does
  // not get its peer rebuilt for nothing.
  const bool scrollEnabled = props == nullptr || props->traits.scrollEnabled;
  const bool scrollChanged = multiline && scrollEnabled != entry.scrollEnabled;
  if (entry.control != nullptr && (multiline != entry.multiline || scrollChanged)) {
    const bool hadFocus = GetFocus() == entry.control;
    destroyPeer(entry);
    entry.view = view;
    entry.sawProps = false;
    entry.sawInputScope = false;
    if (hadFocus) {
      // Rebuilt under the user's hands, so the keyboard goes back where it was.
      pendingAutoFocus_.push_back(tag);
    }
  }

  if (entry.control == nullptr && host_ != nullptr) {
    // ES_AUTOHSCROLL so the caret can leave the visible box rather than the
    // control refusing further input; WS_CLIPSIBLINGS so two adjacent fields do
    // not paint into each other. No border and no ES_ styles for one: the
    // RnWin32View behind it draws the background, the border and the corner
    // radius, because those are React Native style props and the control knows
    // nothing about them.
    //
    // A multiline field takes `ES_MULTILINE` and `ES_AUTOVSCROLL` instead of
    // the horizontal one: text wraps rather than scrolling sideways, which is
    // what a multiline <TextInput> does on every platform, and the vertical
    // scroll is what lets the caret leave the bottom of the box. No `WS_VSCROLL`
    // on purpose -- a scrollbar inside a styled field is a Win32 scrollbar
    // drawn over a React Native background, and neither other host shows one.
    //
    // `scrollEnabled: false` is that vertical scroll withheld, which is what
    // the prop asks for: the field stops following the caret past the bottom
    // of the box and the text below is simply not shown. An EDIT without
    // `ES_AUTOVSCROLL` still accepts the text -- it is a display decision and
    // not a limit, which is the same distinction `maxLength` is on the other
    // side of.
    entry.multiline = multiline;
    entry.scrollEnabled = scrollEnabled;
    const DWORD style = WS_CHILD | WS_CLIPSIBLINGS | ES_LEFT
        | (multiline ? (ES_MULTILINE | (scrollEnabled ? ES_AUTOVSCROLL : 0u))
                     : ES_AUTOHSCROLL);
    entry.control = CreateWindowEx(0,
                                   L"EDIT",
                                   L"",
                                   style,
                                   0,
                                   0,
                                   0,
                                   0,
                                   host_,
                                   reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kControlId)),
                                   GetModuleHandle(nullptr),
                                   nullptr);
    if (entry.control != nullptr) {
      SetWindowSubclass(entry.control, editProc, kSubclassId, reinterpret_cast<DWORD_PTR>(&entry));
    }
    // So describeTree can report the field content. The view neither owns the
    // control nor draws it; see RnWin32View::setEditablePeer.
    if (view != nullptr) {
      view->setEditablePeer(entry.control);
    }
  }

  if (props == nullptr) {
    return;
  }
  applyProps(entry, *props);
  // After the font: the line height is measured against it.
  measureShape(entry, shadowView.layoutMetrics);

  if (inserted && props->autoFocus) {
    // Recorded, not performed: see flushAutoFocus in the header. Unlike the other
    // two hosts the control may already be focusable here, but it is not yet
    // visible, and having the three hosts agree is worth more than the one call
    // saved.
    pendingAutoFocus_.push_back(tag);
  }
}

void Win32TextInputManager::flushAutoFocus() {
  if (pendingAutoFocus_.empty()) {
    return;
  }
  const std::vector<facebook::react::Tag> pending = std::move(pendingAutoFocus_);
  pendingAutoFocus_.clear();

  for (const facebook::react::Tag tag : pending) {
    const auto it = entries_.find(tag);
    if (it == entries_.end() || it->second.control == nullptr) {
      continue;
    }
    // The same call the `focus` command makes.
    SetFocus(it->second.control);
  }
}

void Win32TextInputManager::measureShape(Entry &entry,
                                         const facebook::react::LayoutMetrics &metrics) {
  const auto &insets = metrics.contentInsets;
  entry.insets = RECT{static_cast<LONG>(std::lround(insets.left)),
                      static_cast<LONG>(std::lround(insets.top)),
                      static_cast<LONG>(std::lround(insets.right)),
                      static_cast<LONG>(std::lround(insets.bottom))};

  if (entry.control == nullptr) {
    return;
  }
  // From the font the control is actually using rather than from the size that
  // was asked for, because a family substitution changes it.
  if (HDC deviceContext = GetDC(entry.control)) {
    HGDIOBJ previous = SelectObject(deviceContext, entry.font);
    TEXTMETRIC textMetrics{};
    if (GetTextMetrics(deviceContext, &textMetrics) != 0) {
      // Two points of slack, which is where the caret's overhang goes.
      entry.lineHeight = textMetrics.tmHeight + 2;
    }
    SelectObject(deviceContext, previous);
    ReleaseDC(entry.control, deviceContext);
  }
}

void Win32TextInputManager::applyProps(Entry &entry, const TextInputProps &props) {
  // The style, through the same translation a <Text> goes through, so a font
  // family or size means the same thing in a field as it does in a label.
  // 1 for fontSizeMultiplier: buildTextStyle applies the text scale itself,
  // through core/FontScaling.h, so passing one here would square it. On this
  // host that scale is 1 anyway; DirectWriteLayout.cpp says why.
  const RnTextStyle style = win32::buildTextStyle(props.getEffectiveTextAttributes(1.0F));

  entry.textColor = toColorRef(style.color);

  if (props.backgroundColor) {
    const auto components = facebook::react::colorComponentsFromColor(props.backgroundColor);
    const float rgba[4] = {components.red, components.green, components.blue, components.alpha};
    const COLORREF wanted = toColorRef(rgba);
    if (!entry.hasBackground || wanted != entry.backgroundColor ||
        entry.backgroundBrush == nullptr) {
      if (entry.backgroundBrush != nullptr) {
        DeleteObject(entry.backgroundBrush);
      }
      entry.backgroundColor = wanted;
      entry.backgroundBrush = CreateSolidBrush(wanted);
    }
    entry.hasBackground = true;
  } else {
    entry.hasBackground = false;
  }

  if (entry.control == nullptr) {
    return;
  }

  // A negative height is character height rather than cell height, which is
  // what a CSS font-size means and what DirectWrite was given for the same
  // number in a <Text>.
  const int height = -static_cast<int>(std::lround(style.fontSize));
  const std::wstring family = widen(style.fontFamily);
  HFONT font = CreateFont(height,
                          0,
                          0,
                          0,
                          style.bold ? FW_BOLD : FW_NORMAL,
                          style.italic ? TRUE : FALSE,
                          FALSE,
                          FALSE,
                          DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS,
                          CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE,
                          family.c_str());
  if (font != nullptr) {
    SendMessage(entry.control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    // After the control has taken the new one: an HFONT in use must not be
    // deleted, and WM_SETFONT does not copy it.
    if (entry.font != nullptr) {
      DeleteObject(entry.font);
    }
    entry.font = font;
  }

  // textAlign, which on an EDIT is a style bit rather than a message.
  LONG_PTR windowStyle = GetWindowLongPtr(entry.control, GWL_STYLE);
  const LONG_PTR alignmentBits = static_cast<LONG_PTR>(ES_LEFT | ES_CENTER | ES_RIGHT);
  LONG_PTR alignment = ES_LEFT;
  if (style.align == RnTextAlign::Center) {
    alignment = ES_CENTER;
  } else if (style.align == RnTextAlign::Right) {
    alignment = ES_RIGHT;
  }
  const LONG_PTR wanted = (windowStyle & ~alignmentBits) | alignment;
  if (wanted != windowStyle) {
    SetWindowLongPtr(entry.control, GWL_STYLE, wanted);
    InvalidateRect(entry.control, nullptr, TRUE);
  }

  // Controlled component: JavaScript owns the value. Two things have to be
  // true at once, and each fails differently.
  //
  // Setting it must not look like typing, or the change reported provokes a
  // re-render that sets it again and the two chase each other -- `applying`.
  //
  // And a prop older than what the user has since typed must not be applied at
  // all, or a fast typist watches characters reorder themselves. That is what
  // `mostRecentEventCount` is for, and dropping the value without recording it
  // is deliberate: the next render, once JavaScript has caught up, applies it.
  const bool stale = props.mostRecentEventCount < entry.eventCount;
  const bool changed = !entry.sawProps || props.text != entry.lastPropText;
  if (changed && !stale) {
    entry.lastPropText = props.text;
    entry.sawProps = true;

    const int length = GetWindowTextLength(entry.control);
    std::wstring current(static_cast<size_t>(length) + 1, L'\0');
    GetWindowText(entry.control, current.data(), length + 1);
    current.resize(static_cast<size_t>(length));

    if (props.text != narrow(current)) {
      entry.applying = true;
      // Preserve the caret: setting the text sends it to the start, which would
      // send it home on every keystroke of a controlled field.
      DWORD selectionStart = 0;
      DWORD selectionEnd = 0;
      SendMessage(entry.control,
                  EM_GETSEL,
                  reinterpret_cast<WPARAM>(&selectionStart),
                  reinterpret_cast<LPARAM>(&selectionEnd));
      const std::wstring wide = widen(props.text);
      SetWindowText(entry.control, wide.c_str());
      const auto caret = static_cast<DWORD>(std::min<size_t>(selectionStart, wide.size()));
      SendMessage(entry.control, EM_SETSEL, caret, caret);
      entry.applying = false;
      entry.lastReportedText = props.text;
    }
  }

  // A controlled *selection*, under the same staleness rule the text is under:
  // JavaScript that has not yet seen the last keystroke must not be allowed to
  // drag the caret back to where it thought it was.
  //
  // Applied when it changes rather than whenever it differs, for the reason the
  // text is: a merely uncontrolled field sends no selection at all, and
  // re-asserting one every render would fight the user's own arrow keys.
  //
  // `EM_SETSEL` is the whole of it here, where GTK has `select_region` and
  // AppKit has to reach the field editor the field borrows. Between
  // `entry.applying` so the selection this installs is not reported back as the
  // user having moved the caret, which is the same guard the text uses and the
  // same loop it would otherwise start.
  if (props.selection.has_value() && !stale) {
    const auto &selection = *props.selection;
    if (!entry.lastPropSelection.has_value()
        || entry.lastPropSelection->start != selection.start
        || entry.lastPropSelection->end != selection.end) {
      entry.lastPropSelection = selection;
      entry.applying = true;
      SendMessage(entry.control,
                  EM_SETSEL,
                  static_cast<WPARAM>(selection.start),
                  static_cast<LPARAM>(selection.end));
      // And scroll it into view, which `EM_SETSEL` does not do on its own: a
      // selection set past the visible end of a long single-line field would
      // otherwise be somewhere the user cannot see.
      SendMessage(entry.control, EM_SCROLLCARET, 0, 0);
      entry.applying = false;
      entry.lastReportedSelection = facebook::react::AttributedString::Range{
          selection.start, selection.end - selection.start};
    }
  }

  // The three colours React Native has for a field: the placeholder's, the
  // selection's and the caret's. None of them is a property of an EDIT.
  //
  // `cursorColor` falls back to `selectionColor`, which is React Native's
  // documented contract rather than an invention here -- `selectionColor` is
  // "the highlight, selection handle and cursor color of the text input" and
  // `cursorColor` overrides the caret alone -- and is how both other hosts read
  // the pair.
  //
  // **`selectionColor` colours the caret and nothing else on this host.** The
  // selection highlight of a classic EDIT is `COLOR_HIGHLIGHT` and there is no
  // message that changes it; backlog/textinput.md records what would, which is
  // hosting a windowless RichEdit and answering `ITextHost::TxGetSysColor`.
  const facebook::react::SharedColor caret =
      props.cursorColor ? props.cursorColor : props.selectionColor;
  entry.hasCaretColour = static_cast<bool>(caret);
  if (entry.hasCaretColour) {
    const auto components = facebook::react::colorComponentsFromColor(caret);
    const float rgba[4] = {components.red, components.green, components.blue, components.alpha};
    entry.caretColour = toColorRef(rgba);
  }

  // `caretHidden`, which this platform gets from the same XOR the colour uses:
  // a caret whose bitmap is all zeroes leaves every pixel it is drawn over
  // exactly as it was, because anything XOR zero is itself. So "hidden" is a
  // caret of black bits, and `installCaret` has the one branch for it.
  entry.caretHidden = props.traits.caretHidden;

  // `submitBehavior`, resolved by React Native rather than here: `Default` is
  // `newline` for a multiline field and `blurAndSubmit` for a single-line one.
  entry.submitBehavior = props.getNonDefaultSubmitBehavior();

  // `contextMenuHidden`, acted on in the subclass: see the WM_CONTEXTMENU case.
  entry.contextMenuHidden = props.traits.contextMenuHidden;

  entry.hasPlaceholderColour = static_cast<bool>(props.placeholderTextColor);
  if (entry.hasPlaceholderColour) {
    const auto components =
        facebook::react::colorComponentsFromColor(props.placeholderTextColor);
    const float rgba[4] = {components.red, components.green, components.blue, components.alpha};
    entry.placeholderColour = toColorRef(rgba);
  }

  // The cue banner, which is Windows' placeholder and needs visual styles --
  // see the manifest at the top of this file. TRUE keeps it visible while the
  // field has focus and no text, which is what both other desktops do.
  //
  // Asked for only when the app named no colour. `EM_SETCUEBANNER` has none --
  // it is drawn in the system's grey, with no message to change it -- so a
  // field that asked for a red placeholder is drawn by `drawPlaceholder`
  // instead, and the banner is cleared so the two do not overlap.
  entry.placeholder = widen(props.placeholder);
  SendMessage(entry.control,
              EM_SETCUEBANNER,
              TRUE,
              reinterpret_cast<LPARAM>(entry.hasPlaceholderColour ? L"" : entry.placeholder.c_str()));
  if (entry.hasPlaceholderColour) {
    // The control does not know its own appearance changed, and an empty field
    // showing a stale banner is what a missing invalidation looks like.
    InvalidateRect(entry.control, nullptr, TRUE);
  }

  // `editable` is the prop; `readOnly` is the newer spelling of its inverse,
  // and React Native honours both.
  const bool writable = props.traits.editable && !props.readOnly;
  SendMessage(entry.control, EM_SETREADONLY, writable ? FALSE : TRUE, 0);

  // secureTextEntry is a message here rather than the different *class* AppKit
  // needs, so it can be turned on and off without rebuilding the control and
  // without losing focus -- the one place this platform has the easier job.
  if (props.traits.secureTextEntry != entry.secure) {
    entry.secure = props.traits.secureTextEntry;
    SendMessage(entry.control, EM_SETPASSWORDCHAR, entry.secure ? kPasswordCharacter : 0, 0);
    InvalidateRect(entry.control, nullptr, TRUE);
  }

  // 0 means no limit, and React Native spells "no limit" as an absent prop --
  // which arrives here as 0 too, so the two agree without a special case.
  SendMessage(entry.control, EM_SETLIMITTEXT, static_cast<WPARAM>(std::max(0, props.maxLength)), 0);

  // `clearTextOnFocus` and `selectTextOnFocus`, remembered for the moment focus
  // arrives. See the EN_SETFOCUS case.
  entry.clearTextOnFocus = props.traits.clearTextOnFocus;
  entry.selectTextOnFocus = props.traits.selectTextOnFocus;

  // A caret colour that arrives while the field already has focus has missed
  // the WM_SETFOCUS it would have been installed from, and a controlled field
  // is re-rendered constantly -- so the shape is replaced now. Nothing happens
  // for a field that is not focused: it has no caret to replace.
  if ((entry.hasCaretColour || entry.caretHidden) && GetFocus() == entry.control) {
    installCaret(entry);
  }

  applyTextChecking(entry, props);
}

// `spellCheck`, `autoCorrect`, `autoCapitalize` and `keyboardType`: what a
// field asked for about its text, of which this platform can honour one and a
// half.
//
// **`keyboardType` becomes an input scope**, which is the Windows equivalent of
// GTK's input purpose: `SetInputScope` tells the touch keyboard and any
// text-services IME what kind of text is expected, so a Surface typing into an
// `email-address` field gets the keyboard with the @ on it. AppKit has nothing
// of the kind and reports the prop instead. The table is `Win32InputScopes.h`,
// keyed on the name core prints so that it carries no React Native.
//
// **`autoCapitalize` becomes `ES_UPPERCASE`, and only for `characters`.** That
// style forces every character typed or pasted into upper case, which is
// exactly what iOS's `characters` does; `words` and `sentences` need to know
// where a word or a sentence begins, which an `EDIT` does not and no style bit
// offers. Those two are reported and not approximated: upper-casing everything
// for `sentences` would be worse than leaving the text alone.
//
// **`spellCheck` and `autoCorrect` have nothing here at all.** A classic `EDIT`
// has no spell checker and no autocorrection; the Windows spell-checking API is
// `ISpellChecker`, which checks strings and draws nothing, so honouring either
// prop would mean drawing the squiggles and offering the menu -- a text editor
// rather than a prop. backlog/platform-windows.md records that, and both props
// reach the tree dump so an app can see they arrived.
void Win32TextInputManager::applyTextChecking(Entry &entry, const TextInputProps &props) {
  // The dump first, because it happens whether or not there is a control: the
  // four words are what the three hosts compare, and `core/TextChecking.h`
  // decides that an unset spelling prop is a third state rather than off.
  const auto spellCheck = basalt::textCheckingFlag(props.traits.spellCheck);
  const auto autoCorrect = basalt::textCheckingFlag(props.traits.autoCorrect);
  if (entry.view != nullptr) {
    entry.view->setTextChecking(basalt::textCheckingName(spellCheck),
                                basalt::textCheckingName(autoCorrect));
    entry.view->setInputHiding(props.traits.caretHidden, props.traits.contextMenuHidden);
    entry.view->setInputKinds(basalt::autoCapitalizeName(props.traits.autocapitalizationType),
                              basalt::keyboardTypeName(props.traits.keyboardType));
  }

  if (entry.control == nullptr) {
    return;
  }

  // The input scope, set only when it changes: `SetInputScope` replaces the
  // window's whole scope list, and a controlled field re-sending identical
  // props would otherwise reinstall it on every keystroke.
  const InputScope scope =
      win32::inputScopeForKeyboardType(basalt::keyboardTypeName(props.traits.keyboardType));
  if (!entry.sawInputScope || scope != entry.inputScope) {
    entry.sawInputScope = true;
    entry.inputScope = scope;
    win32::applyInputScope(entry.control, scope);
  }

  // And the one style bit, applied the way the alignment above is.
  const bool upperCase =
      props.traits.autocapitalizationType == facebook::react::AutocapitalizationType::Characters;
  const LONG_PTR style = GetWindowLongPtr(entry.control, GWL_STYLE);
  const LONG_PTR wantedStyle =
      upperCase ? (style | ES_UPPERCASE) : (style & ~static_cast<LONG_PTR>(ES_UPPERCASE));
  if (wantedStyle != style) {
    SetWindowLongPtr(entry.control, GWL_STYLE, wantedStyle);
    InvalidateRect(entry.control, nullptr, TRUE);
  }
}

void Win32TextInputManager::destroyPeer(Entry &entry) {
  // Deliberately does not clear the view's back pointer, and must not: by the
  // time this runs the view is already gone. MountingWalk's Delete calls
  // `destroyView` *before* `forgetTag`, and `releaseAllViews` runs before this
  // object's own destructor -- so both paths free the view first and touching
  // it here is a use-after-free. It was one, until the end-to-end suite caught
  // the process exiting 0xC0000005.
  //
  // Nothing needs clearing anyway: the view never outlives its peer. The only
  // moment a live view holds a dead HWND is between the host window being
  // destroyed and the views being freed, and reading a dead HWND's text
  // reports nothing rather than crashing -- which is why `captureBeforeTeardown`
  // takes the dump before the window goes.
  entry.view = nullptr;
  if (entry.control != nullptr) {
    RemoveWindowSubclass(entry.control, editProc, kSubclassId);
    DestroyWindow(entry.control);
    entry.control = nullptr;
  }
  // The window took the region with it, and a rebuilt peer -- which is what a
  // field switching to multiline gets -- starts without one.
  entry.regionShape.clear();
  if (entry.font != nullptr) {
    DeleteObject(entry.font);
    entry.font = nullptr;
  }
  if (entry.backgroundBrush != nullptr) {
    DeleteObject(entry.backgroundBrush);
    entry.backgroundBrush = nullptr;
  }
  // After the window, so the caret it may have owned is gone: the control
  // destroys its caret while handling WM_KILLFOCUS, which DestroyWindow
  // provokes, and a bitmap must outlive the caret it is the shape of.
  releaseCaret(entry);
}

void Win32TextInputManager::remove(Tag tag) {
  const auto it = entries_.find(tag);
  if (it == entries_.end()) {
    return;
  }
  // The subclass procedure holds a pointer to the Entry, so the window has to
  // go before the map entry does.
  destroyPeer(it->second);
  entries_.erase(it);
}

// ---------------------------------------------------------------------------
// Placement
// ---------------------------------------------------------------------------

void Win32TextInputManager::syncBounds(RnWin32View *root) {
  for (auto &[tag, entry] : entries_) {
    if (entry.control == nullptr) {
      continue;
    }
    const win32::PeerClip placement = win32::peerClip(entry.view, root);
    if (!placement.visible) {
      ShowWindow(entry.control, SW_HIDE);
      continue;
    }
    RECT rect = placement.bounds;

    // Inside the content insets, so that `paddingHorizontal` on a field means
    // what it means on a <View>. GTK allocates its GtkText inside the same
    // numbers; here there is no allocation, so the window is placed there.
    rect.left += entry.insets.left;
    rect.top += entry.insets.top;
    rect.right -= entry.insets.right;
    rect.bottom -= entry.insets.bottom;

    // And no taller than one line, centred in what is left. A single-line EDIT
    // draws its text at the top of its client area -- Windows' own fields are
    // sized to their font, so it never shows -- and in a 44-point field with
    // 16-point text that puts the caret near the top and looks broken. Making
    // the control a strip the height of one line and centring it is what every
    // Win32 application does about this.
    //
    // It also keeps the control away from the corners. The RnWin32View behind
    // it paints the rounded background; a full-height rectangular child window
    // would paint square corners straight over them, and a strip at the middle
    // never reaches the part a radius cuts away.
    //
    // A multiline field is the exception and fills the box: its text starts at
    // the top, which is where a paragraph belongs, and a strip one line tall
    // would hide every line after the first. The corners are the cost -- a
    // full-height child window paints square over a rounded background -- and
    // that is recorded rather than worked around, because the alternative is
    // drawing the field ourselves.
    const LONG available = rect.bottom - rect.top;
    if (!entry.multiline && entry.lineHeight > 0 && entry.lineHeight < available) {
      rect.top += (available - entry.lineHeight) / 2;
      rect.bottom = rect.top + entry.lineHeight;
    }

    if (rect.right <= rect.left || rect.bottom <= rect.top) {
      ShowWindow(entry.control, SW_HIDE);
      continue;
    }

    // What of the control is still the control's, in its own coordinates: the
    // part of it inside every clipping ancestor, less everything painted over
    // it. See Win32PeerClip.h -- this is the half that turns those rectangles
    // into the one thing USER32 understands, which is a window region.
    //
    // The first piece is what is left of the control, and each one after it is
    // taken out.
    std::vector<RECT> shape;
    const RECT visible = offsetBy(intersectRects(placement.clip, rect), -rect.left, -rect.top);
    if (visible.right > visible.left && visible.bottom > visible.top) {
      shape.push_back(visible);
      for (const RECT &occluder : placement.occluders) {
        const RECT over = offsetBy(intersectRects(occluder, rect), -rect.left, -rect.top);
        if (over.right > over.left && over.bottom > over.top) {
          shape.push_back(over);
        }
      }
    }

    // Whole and unobstructed is the common case and gets no region at all:
    // `SetWindowRgn` redraws the control, and this runs after every wheel
    // notch, so a field in a list being scrolled would otherwise be told to
    // redraw sixty times a second for a shape that has not changed.
    HRGN region = nullptr;
    const bool whole = shape.size() == 1 && shape[0].left == 0 && shape[0].top == 0 &&
        shape[0].right == rect.right - rect.left && shape[0].bottom == rect.bottom - rect.top;
    if (whole) {
      shape.clear();
    } else if (!shape.empty()) {
      // The system owns the region once it is handed over, so the pieces taken
      // out of it are deleted here and the result is not.
      region = CreateRectRgn(shape[0].left, shape[0].top, shape[0].right, shape[0].bottom);
      for (size_t i = 1; i < shape.size(); i++) {
        HRGN piece = CreateRectRgn(shape[i].left, shape[i].top, shape[i].right, shape[i].bottom);
        CombineRgn(region, region, piece, RGN_DIFF);
        DeleteObject(piece);
      }
      RECT box{};
      if (GetRgnBox(region, &box) == NULLREGION) {
        // The pieces swallowed it: the field is wholly behind something rather
        // than partly, which is what a modal over a pane looks like.
        DeleteObject(region);
        region = nullptr;
        shape.clear();
        ShowWindow(entry.control, SW_HIDE);
        entry.regionShape.clear();
        SetWindowRgn(entry.control, nullptr, FALSE);
        // And it does not keep the keyboard. A field left focused behind a
        // modal swallows every key the modal wanted, Escape included, so the
        // sheet that covered it cannot be closed -- the same bug as the field
        // being visible over the modal, one layer further in. The question does
        // not arise on the other two desktops: a field there is a widget, and a
        // widget that is not drawn is not in the focus chain.
        if (GetFocus() == entry.control) {
          moveFocusToHost();
        }
        continue;
      }
    } else {
      // Out of sight behind a clipping ancestor, which `placement.visible`
      // catches when it is complete and this catches when the control's own
      // strip is what fell outside.
      ShowWindow(entry.control, SW_HIDE);
      entry.regionShape.clear();
      SetWindowRgn(entry.control, nullptr, FALSE);
      continue;
    }

    SetWindowPos(entry.control,
                 nullptr,
                 rect.left,
                 rect.top,
                 rect.right - rect.left,
                 rect.bottom - rect.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);

    if (sameShape(shape, entry.regionShape)) {
      if (region != nullptr) {
        DeleteObject(region);
      }
      continue;
    }
    entry.regionShape = shape;
    // A null region removes the one the control had, which is what a field
    // that has come back into the clear needs.
    SetWindowRgn(entry.control, region, TRUE);
  }
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

Win32TextInputManager::Entry *Win32TextInputManager::entryForControl(HWND control) {
  if (control == nullptr) {
    return nullptr;
  }
  for (auto &[tag, entry] : entries_) {
    if (entry.control == control) {
      return &entry;
    }
  }
  return nullptr;
}

bool Win32TextInputManager::ownsControl(HWND control) const {
  for (const auto &[tag, entry] : entries_) {
    if (entry.control == control) {
      return true;
    }
  }
  return false;
}

bool Win32TextInputManager::focusAt(RnWin32View *root, double x, double y) {
  if (root == nullptr || entries_.empty()) {
    return false;
  }
  RnWin32View *hit = win32::hitTest(root, static_cast<float>(x), static_cast<float>(y));
  for (RnWin32View *view = hit; view != nullptr; view = view->parent()) {
    const auto it = entries_.find(static_cast<Tag>(view->tag()));
    if (it != entries_.end() && it->second.control != nullptr) {
      SetFocus(it->second.control);
      return true;
    }
  }
  return false;
}

bool Win32TextInputManager::handleControlCommand(WPARAM wparam, LPARAM lparam) {
  Entry *entry = entryForControl(reinterpret_cast<HWND>(lparam));
  if (entry == nullptr) {
    return false;
  }

  switch (HIWORD(wparam)) {
    case EN_CHANGE:
      reportChange(*entry);
      return true;

    case EN_SETFOCUS:
      if (const auto emitter = emitterFor(entry->tag)) {
        emitter->onFocus(metricsFor(*entry));
      }
      // `clearTextOnFocus` before `selectTextOnFocus`, which is the only order
      // that means anything: selecting what has just been cleared selects
      // nothing, and clearing what has just been selected throws the selection
      // away. All three hosts do them in this order.
      if (entry->clearTextOnFocus && GetWindowTextLength(entry->control) > 0) {
        // Reported rather than applied silently, through the same path a
        // keystroke takes: a controlled field cleared behind JavaScript's back
        // is a field that puts the old value back on the next unrelated render
        // with the user having done nothing.
        //
        // `SetWindowText` sends its own EN_CHANGE, which arrives here and
        // reports it; the call after is belt to that brace and costs nothing,
        // `reportChange` comparing against what was last reported.
        SetWindowText(entry->control, L"");
        reportChange(*entry);
      }
      if (entry->selectTextOnFocus) {
        // Everything, which is what `EM_SETSEL` with -1 as its end means. A
        // bare `SetFocus` on an EDIT selects nothing -- it is not
        // dialog-managed, which is what made `autoFocus` need no fixing here --
        // so this is the whole of the prop on this host.
        SendMessage(entry->control, EM_SETSEL, 0, -1);
      }
      return true;

    case EN_KILLFOCUS:
      if (const auto emitter = emitterFor(entry->tag)) {
        emitter->onBlur(metricsFor(*entry));
        emitter->onEndEditing(metricsFor(*entry));
      }
      return true;

    default:
      break;
  }
  // A notification from one of this manager's controls that it does not act on
  // -- EN_UPDATE, EN_MAXTEXT. Still handled, in the sense that the host must
  // not treat it as a menu command.
  return true;
}

HBRUSH Win32TextInputManager::controlColor(HDC deviceContext, HWND control) {
  Entry *entry = entryForControl(control);
  if (entry == nullptr) {
    return nullptr;
  }
  SetTextColor(deviceContext, entry->textColor);
  if (entry->hasBackground && entry->backgroundBrush != nullptr) {
    SetBkColor(deviceContext, entry->backgroundColor);
    return entry->backgroundBrush;
  }
  // No background prop. The control cannot see through itself to what Direct2D
  // painted behind it, so the window's own ground is the closest honest answer;
  // a field with no backgroundColor over a coloured parent is the case this
  // gets visibly wrong, and the fix is a background prop.
  SetBkColor(deviceContext, GetSysColor(COLOR_WINDOW));
  return GetSysColorBrush(COLOR_WINDOW);
}

// ---------------------------------------------------------------------------
// The three colours
//
// React Native gives a field a `placeholderTextColor`, a `selectionColor` and a
// `cursorColor`. A classic EDIT has a property for none of them: the cue banner
// is drawn in the system's grey, the selection in `COLOR_HIGHLIGHT`, and the
// caret is a shape rather than a colour. Two of the three are reachable anyway,
// and the third is written down in backlog/textinput.md with the route that
// would reach it.
// ---------------------------------------------------------------------------

void Win32TextInputManager::drawPlaceholder(const Entry &entry, HDC deviceContext) const {
  if (entry.control == nullptr || deviceContext == nullptr || entry.placeholder.empty()) {
    return;
  }
  // Only while the field is empty, which is the whole of what a placeholder is.
  if (GetWindowTextLength(entry.control) > 0) {
    return;
  }

  // The formatting rectangle rather than the client area: an EDIT insets its
  // text by a margin of its own, and a placeholder that ignored it would not
  // start where the text it stands in for starts. `EM_GETRECT` answers for a
  // single-line control too -- it is `EM_SETRECT` that is documented
  // multiline-only and silently does nothing here, which `insets` exists
  // because of.
  RECT box{};
  SendMessage(entry.control, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&box));
  if (IsRectEmpty(&box)) {
    GetClientRect(entry.control, &box);
  }

  const int saved = SaveDC(deviceContext);
  if (entry.font != nullptr) {
    // The control's own font, so a placeholder in a 20pt field is not 13pt --
    // the same rule the AppKit host spells by styling its placeholder like its
    // text.
    SelectObject(deviceContext, entry.font);
  }
  SetTextColor(deviceContext, entry.placeholderColour);
  // Transparent, so what the control painted stays: the background is the app's
  // own `backgroundColor`, answered from WM_CTLCOLOREDIT, and an opaque text
  // background here would paint a box of the system's colour over it.
  SetBkMode(deviceContext, TRANSPARENT);
  const UINT format = entry.multiline
      ? static_cast<UINT>(DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX)
      : static_cast<UINT>(DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  DrawTextW(deviceContext,
            entry.placeholder.c_str(),
            static_cast<int>(entry.placeholder.size()),
            &box,
            format);
  if (saved != 0) {
    RestoreDC(deviceContext, saved);
  }
}

void Win32TextInputManager::installCaret(Entry &entry) {
  if (entry.control == nullptr || (!entry.hasCaretColour && !entry.caretHidden)) {
    return;
  }
  releaseCaret(entry);

  // **The caret is XOR-ed onto the field.** `CreateCaret` says so -- "the caret
  // is drawn to the screen via the XOR operation" -- which is how a caret with
  // no colour at all is visible against any background, and why one with a
  // colour cannot simply be asked for.
  //
  // So the bitmap carries the asked-for colour XOR the ground it will be drawn
  // against, and the system's XOR cancels the ground back out. The ground is
  // known: it is the `backgroundColor` the control is painted with, or the
  // window's own when the field asked for none, which is the same pair
  // `controlColor` answers WM_CTLCOLOREDIT with.
  //
  // Where the caret crosses a glyph the XOR gives something else, exactly as
  // the system's own caret does over text. That is the shape of this platform's
  // caret rather than a shortcut taken here.
  const COLORREF ground =
      entry.hasBackground ? entry.backgroundColor : GetSysColor(COLOR_WINDOW);
  //
  // Zero for `caretHidden`, which is less a special case than the arithmetic's
  // own answer: a bitmap of zeroes XOR-ed onto the field changes nothing, so
  // the caret is installed and invisible. Which is also why hiding one by
  // giving it the background's colour would not work over the text it crosses
  // -- the XOR is per pixel, not per field.
  const COLORREF bits = entry.caretHidden ? 0 : (entry.caretColour ^ ground);

  DWORD width = 0;
  if (SystemParametersInfo(SPI_GETCARETWIDTH, 0, &width, 0) == FALSE || width == 0) {
    width = 1;
  }
  const LONG height = entry.lineHeight > 0 ? entry.lineHeight : 16;

  // 32 bits per pixel through an explicit DIB header rather than `CreateBitmap`
  // with a device-dependent buffer: the whole point is a known colour, and
  // "device-dependent format" is not one. `CreateCaret` accepts a
  // `CreateDIBitmap` bitmap by name.
  const std::uint32_t pixel = static_cast<std::uint32_t>(GetBValue(bits))
      | (static_cast<std::uint32_t>(GetGValue(bits)) << 8)
      | (static_cast<std::uint32_t>(GetRValue(bits)) << 16);
  std::vector<std::uint32_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height),
                                    pixel);

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = static_cast<LONG>(width);
  // Negative for top-down, which costs nothing to be explicit about even though
  // every row of this bitmap is the same.
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  const HDC screen = GetDC(nullptr);
  if (screen == nullptr) {
    return;
  }
  entry.caret = CreateDIBitmap(
      screen, &info.bmiHeader, CBM_INIT, pixels.data(), &info, DIB_RGB_COLORS);
  ReleaseDC(nullptr, screen);
  if (entry.caret == nullptr) {
    return;
  }

  // `CreateCaret` destroys whatever shape came before, which is the EDIT's own:
  // it creates a solid caret while handling WM_SETFOCUS, so this has to run
  // after that and does. The width and height are ignored for a bitmap, which
  // defines its own.
  if (CreateCaret(entry.control, entry.caret, 0, 0) != FALSE) {
    ShowCaret(entry.control);
  }
}

void Win32TextInputManager::releaseCaret(Entry &entry) {
  if (entry.caret == nullptr) {
    return;
  }
  // No `DestroyCaret` here, deliberately. There is one caret per queue, so
  // destroying it from a field that has just lost focus would destroy the one
  // whatever took the focus has already created. The EDIT destroys its own
  // caret while handling WM_KILLFOCUS, and this runs after that; the only other
  // caller is `installCaret`, where `CreateCaret` replaces the shape itself.
  DeleteObject(entry.caret);
  entry.caret = nullptr;
}

HBITMAP Win32TextInputManager::caretBitmapFor(Tag tag) const {
  const auto it = entries_.find(tag);
  return it == entries_.end() ? nullptr : it->second.caret;
}

void Win32TextInputManager::moveFocusToHost() {
  if (host_ != nullptr) {
    SetFocus(host_);
  }
}

void Win32TextInputManager::reportChange(Entry &entry) {
  if (entry.applying) {
    // A prop being applied, not the user typing.
    return;
  }
  const auto metrics = metricsFor(entry);
  if (metrics.text == entry.lastReportedText) {
    return;
  }
  entry.lastReportedText = metrics.text;
  entry.eventCount++;

  if (const auto emitter = emitterFor(entry.tag)) {
    // Rebuilt so it carries the incremented count: React Native drops a prop
    // update whose eventCount is older than the last one it was told about, so
    // an event that under-reports its own count makes the field ignore the
    // value coming back down.
    emitter->onChange(metricsFor(entry));
  }
}

std::shared_ptr<const TextInputEventEmitter> Win32TextInputManager::emitterFor(Tag tag) const {
  return std::dynamic_pointer_cast<const TextInputEventEmitter>(lookup_(tag));
}

TextInputEventEmitter::Metrics Win32TextInputManager::metricsFor(const Entry &entry) const {
  TextInputEventEmitter::Metrics metrics{};
  metrics.eventCount = entry.eventCount;
  metrics.target = entry.tag;
  metrics.zoomScale = 1.0F;

  if (entry.control != nullptr) {
    const int length = GetWindowTextLength(entry.control);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    GetWindowText(entry.control, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    metrics.text = narrow(text);

    DWORD start = 0;
    DWORD end = 0;
    SendMessage(entry.control,
                EM_GETSEL,
                reinterpret_cast<WPARAM>(&start),
                reinterpret_cast<LPARAM>(&end));
    metrics.selectionRange =
        AttributedString::Range{static_cast<int>(start), static_cast<int>(end - start)};
  }

  // The scroll-shaped fields exist because iOS's text view is a scroll view.
  // Nothing here scrolls yet, so they describe a viewport the size of the
  // field, which is true and keeps JavaScript's arithmetic sane.
  const auto width = static_cast<facebook::react::Float>(
      entry.view != nullptr ? entry.view->frame().width : 0.0F);
  const auto height = static_cast<facebook::react::Float>(
      entry.view != nullptr ? entry.view->frame().height : 0.0F);
  metrics.containerSize = {.width = width, .height = height};
  metrics.contentSize = metrics.containerSize;
  metrics.layoutMeasurement = metrics.containerSize;

  return metrics;
}

// ---------------------------------------------------------------------------
// The subclass
// ---------------------------------------------------------------------------

void Win32TextInputManager::reportSelectionIfChanged(Entry &entry) {
  if (entry.control == nullptr) {
    return;
  }
  // Not while a prop is being pushed in. Applying `text` moves the caret, and
  // reporting that as the person selecting something would make a controlled
  // field fight its own render -- the same guard both other hosts have.
  if (entry.applying) {
    return;
  }

  // The caret first, on its own. `metricsFor` copies the field's whole text,
  // and this runs after every mouse move -- so the cheap question is asked
  // first and the expensive one only when the answer has changed.
  DWORD start = 0;
  DWORD end = 0;
  SendMessage(entry.control,
              EM_GETSEL,
              reinterpret_cast<WPARAM>(&start),
              reinterpret_cast<LPARAM>(&end));
  const auto location = static_cast<int>(start);
  const auto length = static_cast<int>(end - start);
  if (location == entry.lastReportedSelection.location &&
      length == entry.lastReportedSelection.length) {
    return;
  }
  entry.lastReportedSelection = AttributedString::Range{location, length};

  if (const auto emitter = emitterFor(entry.tag)) {
    emitter->onSelectionChange(metricsFor(entry));
  }
}

// Wheel clicks closer together than this are one burst, and follow the first.
constexpr ULONGLONG kWheelBurstMs = 500;

bool Win32TextInputManager::keepsWheel(Entry &entry, HWND hwnd, WPARAM wparam, LPARAM lparam) {
  // A wheel goes to the focused window on older Windows, and to the one under
  // the pointer on 10 and 11. A field that has focus while the pointer is over
  // the page is the first kind, and that wheel is the page's.
  // Screen coordinates, signed: a second monitor left of the first is negative.
  const POINT pointer{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
  RECT box{};
  GetWindowRect(hwnd, &box);
  if (!PtInRect(&box, pointer)) {
    return false;
  }
  const ULONGLONG now = GetTickCount64();
  if (!entry.wheeled || now - entry.lastWheel > kWheelBurstMs) {
    // The EDIT scrolls by whole lines and stops with its last line at the
    // bottom, so it can move down while fewer lines are above the top than
    // there are lines out of sight, and up while any are above it.
    bool can = false;
    if (entry.multiline && entry.scrollEnabled) {
      const auto first = static_cast<int>(SendMessage(hwnd, EM_GETFIRSTVISIBLELINE, 0, 0));
      const auto count = static_cast<int>(SendMessage(hwnd, EM_GETLINECOUNT, 0, 0));
      RECT text{};
      SendMessage(hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
      int lineHeight = 0;
      if (HDC dc = GetDC(hwnd)) {
        const HGDIOBJ old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessage(hwnd, WM_GETFONT, 0, 0)));
        TEXTMETRIC metrics{};
        if (GetTextMetrics(dc, &metrics)) {
          lineHeight = metrics.tmHeight;
        }
        SelectObject(dc, old);
        ReleaseDC(hwnd, dc);
      }
      const int perPage = lineHeight > 0 ? std::max(1, static_cast<int>(text.bottom - text.top) / lineHeight) : count;
      // A positive delta is a turn away from the user, which scrolls up.
      can = GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? first > 0 : first < count - perPage;
    }
    entry.wheelKept = can;
  }
  entry.wheeled = true;
  entry.lastWheel = now;
  return entry.wheelKept;
}

LRESULT CALLBACK Win32TextInputManager::editProc(
    HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
  auto *entry = reinterpret_cast<Entry *>(data);

  // A wheel over a field reaches the EDIT before the host, and an EDIT keeps it
  // whether or not it has anywhere to scroll, so the page behind a multiline
  // field could not be scrolled from over it. The field keeps a burst only when
  // it can move that way at the burst's first click, the way a browser latches;
  // anything else goes to the host window, whose WM_MOUSEWHEEL scrolls the
  // ScrollView under the pointer. Sideways is never the field's: a multiline
  // field wraps, and a single-line one follows its caret.
  if ((message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) && entry != nullptr) {
    if (message == WM_MOUSEHWHEEL || !keepsWheel(*entry, hwnd, wparam, lparam)) {
      entry->wheelRemainder = 0;
      return SendMessage(GetParent(hwnd), message, wparam, lparam);
    }
    // Scrolled here rather than left to the EDIT, which did not scroll on a wheel
    // in CI's test window: this field has no WS_VSCROLL, and nothing documents
    // what an EDIT without one does with the wheel.
    UINT perNotch = 3;
    SystemParametersInfo(SPI_GETWHEELSCROLLLINES, 0, &perNotch, 0);
    if (perNotch == WHEEL_PAGESCROLL) {
      RECT text{};
      SendMessage(hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
      perNotch = static_cast<UINT>(std::max<LONG>(1, (text.bottom - text.top) / std::max<LONG>(1, entry->lineHeight)));
    }
    entry->wheelRemainder += GET_WHEEL_DELTA_WPARAM(wparam);
    const int lines = entry->wheelRemainder * static_cast<int>(perNotch) / WHEEL_DELTA;
    if (lines != 0) {
      entry->wheelRemainder -= lines * WHEEL_DELTA / static_cast<int>(perNotch);
      // A positive delta scrolls up, which is a negative line count.
      SendMessage(hwnd, EM_LINESCROLL, 0, -lines);
    }
    return 0;
  }

  if (message == WM_CHAR && entry != nullptr && entry->owner != nullptr) {
    // React Native's contract, the same one both other hosts follow: 'Enter'
    // and 'Backspace' by name, the typed character otherwise -- including ' '
    // for space -- and nothing at all for a key that produces no character.
    // WM_CHAR is already the character, so Escape and Tab fall out as
    // unprintable rather than needing to be named.
    const auto typed = static_cast<wchar_t>(wparam);
    std::string key;
    if (typed == L'\r' || typed == L'\n') {
      key = "Enter";
    } else if (typed == L'\b') {
      key = "Backspace";
    } else if (std::iswprint(static_cast<wint_t>(typed))) {
      key = narrow(std::wstring(1, typed));
    }
    if (!key.empty()) {
      if (const auto emitter = entry->owner->emitterFor(entry->tag)) {
        TextInputEventEmitter::KeyPressMetrics metrics{};
        metrics.text = key;
        metrics.eventCount = entry->eventCount;
        emitter->onKeyPress(metrics);
      }
    }

    // A single-line EDIT has nowhere to put a newline, so it beeps at one. That
    // beep is the sound of an unhandled Enter, and Enter is what React Native
    // calls submitEditing -- so it is caught here and swallowed. Escape and Tab
    // beep for the same reason: neither has a meaning inside a field, and
    // nothing on this platform implements a tab order for the second to reach.
    const auto character = typed;
    if (character == L'\r' || character == L'\n') {
      // **`submitBehavior` decides what Enter does**, already resolved to one of
      // the three: `newline` inserts one, `submit` reports a submit, and
      // `blurAndSubmit` reports one and gives up focus. React Native's default
      // is the last for a single-line field and the first for a multiline one,
      // so a field that never set the prop behaves as it does on iOS.
      //
      // The key press was already reported above, so an app watching
      // `onKeyPress` sees the Enter whichever of the three it is.
      const bool newline =
          entry->submitBehavior == facebook::react::SubmitBehavior::Newline;
      if (!newline) {
        if (const auto emitter = entry->owner->emitterFor(entry->tag)) {
          emitter->onSubmitEditing(entry->owner->metricsFor(*entry));
        }
        if (entry->submitBehavior == facebook::react::SubmitBehavior::BlurAndSubmit) {
          // The same move the `blur` command makes, and for the same reason it
          // gives: Win32 has no "nothing is focused" inside an active window,
          // and taking focus away from the process is not what blur means. The
          // control still sees EN_KILLFOCUS, so JavaScript sees onBlur.
          entry->owner->moveFocusToHost();
        }
        return 0;
      }
      // `newline` in a single-line field is a newline there is nowhere to put.
      // Swallowed rather than passed on, which is the difference between doing
      // nothing and beeping.
      if (!entry->multiline) {
        return 0;
      }
    }
    if (character == L'\x1b' || character == L'\t') {
      return 0;
    }
  }

  // `contextMenuHidden`: swallowed rather than emptied, and before the control
  // sees it. WM_CONTEXTMENU is the one message to catch -- a right-click, the
  // Menu key and Shift+F10 all arrive as it -- so unlike the other two hosts
  // this covers the keyboard route as well as the pointer.
  if (message == WM_CONTEXTMENU && entry != nullptr && entry->contextMenuHidden) {
    return 0;
  }

  if (message == WM_NCDESTROY) {
    RemoveWindowSubclass(hwnd, editProc, id);
  }

  const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);

  // Windows does not report the caret moving: EN_SELCHANGE is RichEdit's, and a
  // plain EDIT says nothing. So the selection is read after anything that could
  // have moved it -- which is why this runs *after* DefSubclassProc, once the
  // control has done the moving.
  if (entry != nullptr && entry->owner != nullptr) {
    switch (message) {
      // Its own case rather than part of the list below: `wparam` here is a
      // button mask, and everywhere else in this switch it is something else
      // entirely -- a character for WM_CHAR, a virtual key for WM_KEYDOWN. A
      // fallthrough would test a character against MK_LBUTTON, which passes for
      // odd code points and fails for even ones.
      case WM_MOUSEMOVE:
        // A hover cannot move the caret, and this runs on every mouse move over
        // the field.
        if ((wparam & MK_LBUTTON) != 0) {
          entry->owner->reportSelectionIfChanged(*entry);
        }
        break;
      case WM_CHAR:
      case WM_KEYDOWN:
      case WM_KEYUP:
      case WM_LBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_SETFOCUS:
      case WM_CUT:
      case WM_PASTE:
      case WM_CLEAR:
      case WM_UNDO:
      case EM_SETSEL:
        entry->owner->reportSelectionIfChanged(*entry);
        break;
      default:
        break;
    }

    // The placeholder and the caret, both after the control has had the
    // message: the placeholder goes on top of what the EDIT painted, and the
    // caret replaces the one the EDIT creates for itself on focus.
    switch (message) {
      case WM_PAINT:
        if (entry->hasPlaceholderColour) {
          // Its own DC rather than BeginPaint: the control's WM_PAINT has
          // finished and validated the update region, so there is nothing left
          // to begin.
          if (const HDC painted = GetDC(hwnd)) {
            entry->owner->drawPlaceholder(*entry, painted);
            ReleaseDC(hwnd, painted);
          }
        }
        break;

      // The same drawing into a device context somebody else owns, which is
      // how a control is rendered anywhere but the screen. It is also the only
      // way anything can read the pixels of a field on this host: the Direct2D
      // snapshot cannot see a child window at all, which is its own backlog
      // entry.
      case WM_PRINTCLIENT:
        if (entry->hasPlaceholderColour) {
          entry->owner->drawPlaceholder(*entry, reinterpret_cast<HDC>(wparam));
        }
        break;

      case WM_SETFOCUS:
        entry->owner->installCaret(*entry);
        break;

      case WM_KILLFOCUS:
        entry->owner->releaseCaret(*entry);
        break;

      default:
        break;
    }
  }

  return result;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

bool Win32TextInputManager::dispatchCommand(Tag tag,
                                            const std::string &name,
                                            const folly::dynamic &args) {
  const auto it = entries_.find(tag);
  if (it == entries_.end()) {
    return false;
  }
  Entry &entry = it->second;

  if (name == "focus") {
    if (entry.control != nullptr) {
      SetFocus(entry.control);
    }
    return true;
  }

  if (name == "blur") {
    // Focus moves to the host window rather than being dropped: Win32 has no
    // "nothing has focus" within an active window, and SetFocus(nullptr) takes
    // keyboard input away from the process entirely, which is not what blur
    // means. The control still sees EN_KILLFOCUS, so JavaScript sees onBlur.
    if (entry.control != nullptr && GetFocus() == entry.control) {
      moveFocusToHost();
    }
    return true;
  }

  if (name == "setTextAndSelection") {
    // [eventCount, text, start, end]. An eventCount older than what the user
    // has since typed means this command is stale and must be dropped, which is
    // the whole reason React Native counts them.
    if (args.isArray() && args.size() >= 2 && entry.control != nullptr) {
      const int eventCount = static_cast<int>(args[0].asInt());
      if (eventCount < entry.eventCount) {
        return true;
      }
      entry.applying = true;
      const auto text = args[1].isString() ? args[1].asString() : std::string{};
      const std::wstring wide = widen(text);
      SetWindowText(entry.control, wide.c_str());
      if (args.size() >= 4 && args[2].isInt() && args[3].isInt()) {
        SendMessage(entry.control,
                    EM_SETSEL,
                    static_cast<WPARAM>(args[2].asInt()),
                    static_cast<LPARAM>(args[3].asInt()));
      }
      entry.applying = false;
      entry.lastReportedText = text;
    }
    return true;
  }

  return false;
}

// ---------------------------------------------------------------------------
// Scripted typing
// ---------------------------------------------------------------------------

bool Win32TextInputManager::typeIntoFocused(const std::string &text) {
  HWND focused = GetFocus();
  if (!ownsControl(focused)) {
    return false;
  }
  // WM_CHAR per UTF-16 code unit, which is what a keyboard driver would send
  // and what an IME sends for a composed character. So this skips the driver
  // and nothing above it -- the EDIT's own handling, EN_CHANGE, the emitter,
  // the event beat and React all run exactly as they would.
  for (const wchar_t unit : widen(text)) {
    SendMessage(focused, WM_CHAR, static_cast<WPARAM>(unit), 1);
  }
  return true;
}

} // namespace basalt
