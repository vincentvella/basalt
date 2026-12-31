// The AppKit half of a `<Canvas>` on Skia 3.x: a CAMetalLayer and its
// lifecycle, and nothing else.
//
// That really is all a host owes now. `RNSkWindowSurface` owns the whole
// swapchain over `wgpu::Surface` and says so in its own comment -- the
// platform view "only acquires the native handle and forwards its lifecycle
// (attach, resize, detach)". So where the 2.x peer beside this one built an
// `RNSkMetalCanvasProvider` and subclassed `RNSkView` to carry it, this makes
// a layer, hands it over, and lets Skia do the rest.
//
// A sublayer rather than a view of its own, exactly as the package does it and
// as the 2.x peer does: the Skia layer draws itself on the GPU and takes no
// part in layout, hit testing or the view tree. Making it a view would put it
// in all three.
//
// ## Why this file is in basalt-skia rather than in basalt-appkit
//
// Because it only compiles when the app installed a Skia that has Dawn, and a
// host package should not carry a file whose compilability depends on somebody
// else's node_modules. basalt-skia contributes it to
// `BASALT_PACKAGE_APPKIT_SOURCES`, which means it compiles inside the AppKit
// target and sees that target's headers -- `RnAppKitView.h` and
// `AppKitSkiaPeer.h` among them. The 2.x peer stays where it is: its
// dependency is `BASALT_SKIA`, which core's own cmake/Skia.cmake decides.
//
// The two share `applySkiaCanvas` and `forgetSkiaCanvas` and never exist
// together. `BASALT_HAS_SKIA` is set only where the Ganesh half was built, and
// cmake/Skia.cmake refuses a 3.x install by version, so exactly one definition
// of each is linked. AppKitMountingManager.mm calls them under a guard that
// covers either.
//
// ## Points and pixels
//
// 2.x took points: its canvas provider scaled by the layer's `contentsScale`
// itself. `RNSkWindowSurface::attach` takes *pixels* -- "at the given size in
// pixels" -- so the layout is multiplied by the pixel density here, and
// rounded rather than truncated, which is what upstream's own SkiaView.mm does
// and for the reason it gives: a product like 1169.9999 should give the pixel
// size the layout means.

#include "BasaltSkiaCanvasAppKit.h"

#include "AppKitSkiaPeer.h"

#import "AppKitSnapshot.h"
#import "RnAppKitView.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include "BasaltSkPlatformContext.h"
#include "BasaltSkiaModule.h"
#include "SkiaViewComponent.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdocumentation"
#include "RNDawnContext.h"
#include "RNSkManager.h"
#include "RNSkView.h"
#include "RNSkWindowSurface.h"
#if BASALT_SKIA_FRAME_HOST
#include "MetalLayerColorSpace.h"
#endif
#pragma clang diagnostic pop

#include <glog/logging.h>

#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>

#if BASALT_SKIA_FRAME_HOST
// Ticks a canvas's frame scheduler at the display's rate, while it asks.
// Made from the view, so it follows the view between displays, and stops by
// itself while the view is not on screen.
@interface BasaltSkiaFrames : NSObject
- (instancetype)initWithView:(NSView *)view
                      canvas:(std::weak_ptr<RNSkia::RNSkView>)canvas;
- (void)request;
- (void)stop;
@end

@implementation BasaltSkiaFrames {
  std::weak_ptr<RNSkia::RNSkView> _canvas;
  CADisplayLink *_link;
}

- (instancetype)initWithView:(NSView *)view
                      canvas:(std::weak_ptr<RNSkia::RNSkView>)canvas {
  if (self = [super init]) {
    _canvas = std::move(canvas);
    _link = [view displayLinkWithTarget:self selector:@selector(onFrame:)];
    _link.paused = YES;
    // Common modes, so that a canvas keeps moving while a window is resized
    // or a menu is open.
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
  }
  return self;
}

- (void)request {
  _link.paused = NO;
}

// The link holds its target, so without this neither is ever let go of.
- (void)stop {
  [_link invalidate];
  _link = nil;
}

- (void)onFrame:(CADisplayLink *)link {
  auto canvas = _canvas.lock();
  if (canvas != nullptr && canvas->hasPendingAnimationFrame()) {
    // The last quarter of the frame is left to the compositor, which is what
    // upstream's SkiaView.mm leaves it.
    const auto nanos = [](CFTimeInterval seconds) {
      return static_cast<rnsurface::FrameScheduler::Nanos>(seconds * 1.0e9);
    };
    const auto interval = nanos(link.targetTimestamp - link.timestamp);
    canvas->onAnimationFrame({nanos(link.timestamp), interval,
                              nanos(link.targetTimestamp) - interval / 4});
  }
  if (canvas == nullptr || !canvas->hasPendingAnimationFrame()) {
    link.paused = YES;
  }
}
@end
#endif

namespace basalt {

std::pair<int, int> skiaCanvasPixelSize(double widthInPoints,
                                        double heightInPoints,
                                        double density) {
  if (!(density > 0.0)) {
    // A scale of zero is what `currentDeviceMetrics()` used to answer before a
    // host reported anything, and multiplying by it turns a laid-out canvas
    // into no canvas. One point is one pixel until somebody says otherwise.
    density = 1.0;
  }
  return {static_cast<int>(std::lround(widthInPoints * density)),
          static_cast<int>(std::lround(heightInPoints * density))};
}

namespace {

// Everything one canvas owns. The layer is retained by its superlayer while it
// is in the tree, and strongly here as well so that detaching the surface in
// the destructor still has one.
struct Canvas {
  CAMetalLayer *layer = nil;
  std::shared_ptr<RNSkia::RNSkWindowSurface> surface;
  std::shared_ptr<RNSkia::RNSkView> view;
  // The id it was registered under, kept so the unregister matches: a view
  // whose nativeID changed would otherwise leave the old registration behind,
  // pointing at a canvas nothing draws into.
  size_t nativeId = 0;
  // The size the surface was last attached at, in pixels. A layout that did
  // not change the pixel size must not reconfigure the swapchain, which is
  // work and a visible flicker on every unrelated prop change.
  int width = 0;
  int height = 0;
  // A picture of the canvas over its layer, only while a snapshot is rendered.
  CALayer *overlay = nil;
#if BASALT_SKIA_FRAME_HOST
  BasaltSkiaFrames *frames = nil;
#endif
};

std::unordered_map<facebook::react::Tag, Canvas> &canvases() {
  static std::unordered_map<facebook::react::Tag, Canvas> map;
  return map;
}

// `<Canvas>` stringifies a counter into nativeID. Anything else on a SkiaView
// is not ours to interpret.
bool parseNativeId(NSString *identifier, size_t &out) {
  if (identifier == nil || identifier.length == 0) {
    return false;
  }
  const std::string text = identifier.UTF8String;
  try {
    size_t consumed = 0;
    const unsigned long long value = std::stoull(text, &consumed);
    if (consumed != text.size()) {
      return false;
    }
    out = static_cast<size_t>(value);
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

// Whether the window can show a frame right now. Presenting into a hidden
// app's layer can clear it, leaving the canvas empty when the app comes back --
// upstream carries the same check and cites
// Shopify/react-native-skia#1257 for it. The surface requests a redraw instead,
// so the frame is not lost.
bool canPresentNow() {
  return [[NSThread currentThread] isMainThread] && !NSApplication.sharedApplication.isHidden;
}

#if BASALT_SKIA_FRAME_HOST
// Frames recorded while the app is hidden wait until the view is told it can
// present again. One observer for every canvas, for the life of the process.
void presentWhenUnhidden() {
  static id observer = [NSNotificationCenter.defaultCenter
      addObserverForName:NSApplicationDidUnhideNotification
                  object:nil
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification *) {
                for (auto &entry : canvases()) {
                  entry.second.view->onCanPresent();
                }
              }];
  (void)observer;
}
#endif

// RnAppKitSnapshotOverlays. The picture is rendered afresh rather than read off
// the swapchain, which has nothing to read once a frame is presented.
void showSnapshotOverlays(bool showing) {
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (auto &entry : canvases()) {
    Canvas &canvas = entry.second;
    [canvas.overlay removeFromSuperlayer];
    canvas.overlay = nil;
    if (!showing || canvas.surface == nullptr || !canvas.surface->isAttached()) {
      continue;
    }
    sk_sp<SkImage> image = skiaRasterImage(canvas.view->makeImageSnapshot(nullptr));
    if (image == nullptr) {
      LOG(WARNING) << "SkiaView tag " << entry.first << " could not be read for a snapshot";
      continue;
    }
    const SkImageInfo info = SkImageInfo::Make(
        image->width(), image->height(), kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    NSMutableData *pixels = [NSMutableData dataWithLength:info.computeMinByteSize()];
    if (!image->readPixels(nullptr, info, pixels.mutableBytes, info.minRowBytes(), 0, 0)) {
      continue;
    }
    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)pixels);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef picture = CGImageCreate(info.width(), info.height(), 8, 32, info.minRowBytes(),
                                       space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast,
                                       provider, nullptr, false, kCGRenderingIntentDefault);
    canvas.overlay = [CALayer layer];
    canvas.overlay.frame = canvas.layer.frame;
    canvas.overlay.contents = (__bridge id)picture;
    [canvas.layer.superlayer insertSublayer:canvas.overlay above:canvas.layer];
    CGImageRelease(picture);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
  }
  [CATransaction commit];
}

} // namespace

bool applySkiaCanvas(RnAppKitView *view, const facebook::react::ShadowView &shadowView) {
  if (shadowView.componentName == nullptr ||
      std::string(shadowView.componentName) != facebook::react::SkiaViewComponentName) {
    return false;
  }

  const auto tag = shadowView.tag;
  size_t nativeId = 0;
  if (!parseNativeId(view.rnNativeId, nativeId)) {
    // Not an error: a SkiaView is mounted before its nativeID has been applied
    // in some orders, and the next updateView carries it.
    return true;
  }

  RNSkia::RNSkManager *manager = BasaltSkiaModule::manager();
  if (manager == nullptr) {
    LOG(WARNING) << "SkiaView tag " << tag
                 << " mounted before RNSkiaModule.install ran, so it has no canvas";
    return true;
  }

  auto &canvas = canvases()[tag];
  if (canvas.view == nullptr) {
    RnAppKitSnapshotOverlays = showSnapshotOverlays;
    canvas.layer = [CAMetalLayer layer];
    canvas.surface = std::make_shared<RNSkia::RNSkWindowSurface>();
    canvas.surface->setCanPresent(canPresentNow);
    canvas.view = std::make_shared<RNSkia::RNSkView>(manager->getPlatformContext(),
                                                     canvas.surface);
    canvas.nativeId = nativeId;
#if BASALT_SKIA_FRAME_HOST
    // What the surface did when it was configured, and now leaves to whoever
    // makes the layer. Non-opaque is what its premultiplied alpha needs.
    const bool useP3 = manager->getPlatformContext()->prefersP3ColorSpace();
    canvas.layer.opaque = NO;
    RNSkia::applyCAMetalLayerColorSpace(canvas.layer, /* highBitDepth= */ false, useP3);
    canvas.surface->setHighBitDepth(false);
    canvas.surface->setUseP3ColorSpace(useP3);
#endif
    // Under the view's own layer, and below nothing: a canvas has no React
    // children to sit above, and the package adds it the same way.
    [view.layer addSublayer:canvas.layer];
#if BASALT_SKIA_FRAME_HOST
    // Presented from the main thread, which is what RNSkView does unless it is
    // given another, at the display's pace.
    canvas.view->setPresentMode(rnsurface::FrameScheduler::PresentMode::kFifo);
    canvas.frames = [[BasaltSkiaFrames alloc] initWithView:view canvas:canvas.view];
    __weak BasaltSkiaFrames *frames = canvas.frames;
    RNSkia::RNSkView::FrameHost host;
    host.requestAnimationFrame = [frames] { [frames request]; };
    canvas.view->setFrameHost(std::move(host));
    presentWhenUnhidden();
#else
    // Present what is queued, as soon as the main thread gets to it. This is
    // upstream's macOS answer and not a paraphrase of it: SkiaView.mm's
    // `scheduleFrame` is `_view->presentFrame()` under `#else`, where iOS arms
    // a CADisplayLink instead.
    //
    // Installing none is a different thing, and the comment here used to say
    // otherwise. `scheduleFrame` is called when a recording is queued, and
    // without a scheduler it falls through to `redraw()` -- which calls
    // `_producer->requestFrame()`, marks the content dirty and records the
    // scene *again*. That recording queues, which schedules a frame, which
    // redraws. A `<Canvas>` with nothing happening in it re-recorded and
    // re-presented forever. Measured on the Windows host, which had the same
    // line copied from here: 128 frames a second and 35% of a core with the
    // editor untouched, React committing nothing and the JS thread at 0.3%.
    std::weak_ptr<RNSkia::RNSkView> weakView = canvas.view;
    canvas.view->setFrameScheduler([weakView] {
      if (auto view = weakView.lock()) {
        view->presentFrame();
      }
    });
#endif
    manager->registerSkiaView(nativeId, canvas.view);
    LOG(INFO) << "SkiaView tag " << tag << " registered as Skia view " << nativeId;
  } else if (canvas.nativeId != nativeId) {
    // The id moved. Re-register rather than leave the manager pointing the old
    // canvas at the new id's frames.
    manager->unregisterSkiaView(canvas.nativeId);
    canvas.nativeId = nativeId;
#if !BASALT_SKIA_FRAME_HOST
    canvas.view->setNativeId(nativeId);
#endif
    manager->registerSkiaView(nativeId, canvas.view);
  }

  // In points from the shadow view, in pixels for the surface.
  const auto &frame = shadowView.layoutMetrics.frame;
  const double density = manager->getPlatformContext()->getPixelDensity();
  const auto [width, height] =
      skiaCanvasPixelSize(frame.size.width, frame.size.height, density);
  if (width <= 0 || height <= 0) {
    return true;
  }

  // The layer's own frame is in points, like every other layer's: AppKit lays
  // it out in the superlayer's coordinate space and the contents scale makes
  // the pixels. Inside a transaction with actions disabled, so a resize does
  // not animate the layer to its new bounds while the surface is already
  // drawing at the new size.
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  canvas.layer.frame = CGRectMake(0, 0, frame.size.width, frame.size.height);
  canvas.layer.contentsScale = density;
  canvas.layer.drawableSize = CGSizeMake(width, height);
  // The size the surface will have, which a recorder may ask for before the
  // surface exists. Always, not only on a change: it is the layout rather than
  // the swapchain.
  canvas.surface->setLayoutSize(width, height);
  if (!canvas.surface->isAttached()) {
    // The layer is owned here and by its superlayer, so there is nothing for
    // the surface to release: no releaser.
    canvas.surface->attach((__bridge void *)canvas.layer, width, height,
                           /* highBitDepth= */ false,
                           manager->getPlatformContext()->prefersP3ColorSpace(), nullptr);
    canvas.width = width;
    canvas.height = height;
  } else if (width != canvas.width || height != canvas.height) {
    canvas.surface->resize(width, height);
    canvas.width = width;
    canvas.height = height;
  }
  [CATransaction commit];
  return true;
}

std::optional<std::pair<int, int>> skiaCanvasAttachedSize(facebook::react::Tag tag) {
  const auto it = canvases().find(tag);
  if (it == canvases().end() || it->second.surface == nullptr ||
      !it->second.surface->isAttached()) {
    return std::nullopt;
  }
  return std::make_pair(it->second.surface->getWidth(), it->second.surface->getHeight());
}

void forgetSkiaCanvas(facebook::react::Tag tag) {
  auto it = canvases().find(tag);
  if (it == canvases().end()) {
    return;
  }
  Canvas &canvas = it->second;
  if (RNSkia::RNSkManager *manager = BasaltSkiaModule::manager()) {
    manager->unregisterSkiaView(canvas.nativeId);
  }
#if BASALT_SKIA_FRAME_HOST
  canvas.view->cancelFrames();
  [canvas.frames stop];
#endif
  // The surface before the layer: detaching destroys the Dawn surface over it,
  // and a layer taken out of the tree with a live swapchain still on it is the
  // one order that leaves Dawn holding a handle to nothing.
  if (canvas.surface != nullptr) {
    canvas.surface->detach();
  }
  [canvas.overlay removeFromSuperlayer];
  [canvas.layer removeFromSuperlayer];
  canvases().erase(it);
}

} // namespace basalt
