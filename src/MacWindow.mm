#include "MacWindow.h"
#include "I18n.h"

#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <CoreVideo/CoreVideo.h>
#import <objc/runtime.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <SDL3/SDL.h>

static NSWindow* nsWindowOf(SDL_Window* window) {
    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    return (NSWindow*)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
}

// The view that holds the traffic lights and the title.
static NSView* titlebarViewOf(NSWindow* win) {
    NSButton* close = [win standardWindowButton:NSWindowCloseButton];
    return close ? close.superview : nil;
}

// macOS draws a blurred, darkened band (a visual-effect / glass view) behind the title bar even
// when it is transparent: over the video's top while the controls show. Those views are hidden;
// the traffic lights and the title stay. TOLGA_TRACE: the title bar's views are listed once.
static void hideTitlebarBackdrop(NSView* v, int depth, bool list) {
    for (NSView* sub in v.subviews) {
        NSString* cls = NSStringFromClass([sub class]);
        // (macOS 26+: NSTitlebarBackgroundView holds a "scroll pocket", the blur and shade)
        const bool ours = [sub.identifier isEqualToString:@"tolga.titlebar"];
        const bool backdrop = !ours && ([cls isEqualToString:@"NSTitlebarBackgroundView"] ||
                                        [cls rangeOfString:@"ScrollPocket"].location != NSNotFound ||
                                        [sub isKindOfClass:[NSVisualEffectView class]]);
        if (ours) continue;
        if (list) fprintf(stderr, "[mac] title bar: %*s%s%s\n", depth * 2, "", cls.UTF8String, backdrop ? " (hidden)" : "");
        if (backdrop) {
            sub.hidden = YES;
            sub.alphaValue = 0;
            continue;
        }
        hideTitlebarBackdrop(sub, depth + 1, list);
    }
}
static void hideTitlebarBackdrop(NSWindow* win) {
    NSView* bar = titlebarViewOf(win);
    NSView* container = bar.superview ? bar.superview : bar;
    static bool listed = false;
    const bool list = !listed && getenv("TOLGA_TRACE");
    listed = true;
    if (container) hideTitlebarBackdrop(container, 0, list);
}

// Like IINA: the title bar gets a bar of its own (the title bar material, blurring the video under
// it, with a clean lower edge) that fades in and out with the controls, as it lies in the title bar
// view. macOS' own backdrop (a soft blurred fade, hidden above) is not used.
static void addTitlebarMaterial(NSWindow* win) {
    NSView* bar = titlebarViewOf(win);
    if (!bar) return;
    for (NSView* sub in bar.subviews)
        if ([sub.identifier isEqualToString:@"tolga.titlebar"]) return;  // there already
    NSVisualEffectView* fx = [[NSVisualEffectView alloc] initWithFrame:bar.bounds];
    fx.identifier = @"tolga.titlebar";
    fx.material = NSVisualEffectMaterialTitlebar;
    fx.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    fx.state = NSVisualEffectStateActive;
    fx.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [bar addSubview:fx positioned:NSWindowBelow relativeTo:nil];
    [fx release];
}

// ---- Full screen. macOS' animation scales a picture of the window taken as it starts: the
// controls in it grew and shrank with it, so they are hidden for it (App::fullscreenTransition).
// (Tolga's own animation, the window resized step by step, was tried: entering, each step waited
// for the window server, busy moving the window to its space, and it moved in jerks.)

// The video under the title bar. SDL's style for leaving full screen drops it: the view was the
// title bar's height (32 points) shorter, the video's shape made the window narrower with it,
// and each time out of full screen the window was smaller.
static void keepContentUnderTitlebar(NSWindow* win) {
    if (!(win.styleMask & NSWindowStyleMaskFullSizeContentView)) win.styleMask |= NSWindowStyleMaskFullSizeContentView;
    win.titlebarAppearsTransparent = YES;
}

static NSRect g_windowedFrame = NSZeroRect;  // (macNoteWindowedFrame)
void macNoteWindowedFrame(SDL_Window* window) {
    NSWindow* win = nsWindowOf(window);
    if (win && !(win.styleMask & NSWindowStyleMaskFullScreen)) g_windowedFrame = win.frame;
}

void macOnFullscreenTransition(SDL_Window* window, void (*handler)(bool starting)) {
    NSWindow* win = nsWindowOf(window);
    if (!win || !handler) return;
    static bool added = false;
    if (added) return;
    added = true;
    NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];
    static int transitions = 0, ended = 0;  // (a transition that failed sends no "did" notification)
    for (NSNotificationName name in @[ NSWindowWillEnterFullScreenNotification, NSWindowWillExitFullScreenNotification ])
        [nc addObserverForName:name object:win queue:nil usingBlock:^(NSNotification* n) {
            // (out of full screen: before macOS works out where its animation ends)
            if ([n.name isEqualToString:NSWindowWillExitFullScreenNotification]) keepContentUnderTitlebar(n.object);
            const int mine = ++transitions;
            handler(true);
            // not ended within 3 s (it failed): the controls come back all the same
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
                if (ended < mine) {
                    ended = mine;
                    handler(false);
                }
            });
        }];
    [nc addObserverForName:NSWindowDidEnterFullScreenNotification object:win queue:nil usingBlock:^(NSNotification*) {
        ended = transitions;
        handler(false);
    }];
    [nc addObserverForName:NSWindowDidExitFullScreenNotification object:win queue:nil usingBlock:^(NSNotification* n) {
        ended = transitions;
        // (after SDL's own handling, its delegate being registered first) the frame it had as a window
        NSWindow* w = n.object;
        keepContentUnderTitlebar(w);
        if (!NSIsEmptyRect(g_windowedFrame) && !NSEqualRects(w.frame, g_windowedFrame))
            [w setFrame:g_windowedFrame display:YES];
        handler(false);
    }];
}

void macSetupWindow(SDL_Window* window) {
    NSWindow* win = nsWindowOf(window);
    if (!win) return;
    win.styleMask |= NSWindowStyleMaskFullSizeContentView;  // content (the video) under the title bar
    win.titlebarAppearsTransparent = YES;
    if (@available(macOS 11.0, *)) win.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;  // (no line or shade under it)
    win.titleVisibility = NSWindowTitleVisible;
    win.backgroundColor = [NSColor blackColor];
    hideTitlebarBackdrop(win);
    addTitlebarMaterial(win);
}

void macSetAppearance(SDL_Window* window, bool light) {
    NSWindow* win = nsWindowOf(window);
    if (!win) return;
    NSAppearanceName name = light ? NSAppearanceNameAqua : NSAppearanceNameDarkAqua;
    if (win.appearance && [win.appearance.name isEqualToString:name]) return;
    win.appearance = [NSAppearance appearanceNamed:name];  // the title and its shade agree with Tolga's
    hideTitlebarBackdrop(win);  // (made again for the new appearance)
}

void macSetTitlebarAlpha(SDL_Window* window, float alpha) {
    NSWindow* win = nsWindowOf(window);
    if (!win) return;
    if (win.styleMask & NSWindowStyleMaskFullScreen) return;  // macOS handles it in fullscreen
    NSView* bar = titlebarViewOf(win);
    if (!bar) return;
    const CGFloat a = alpha < 0.01f ? 0.0 : (alpha > 0.99f ? 1.0 : alpha);
    if (bar.alphaValue != a) bar.alphaValue = a;
    // invisible buttons must not catch clicks either
    const BOOL hide = a <= 0.0;
    if (bar.hidden != hide) {
        bar.hidden = hide;
        if (!hide) hideTitlebarBackdrop(win);  // (AppKit may have put it back meanwhile)
    }
}

// The window's OpenGL context, drawn with on the render thread (RenderThread). macOS lets the
// main thread only follow the view with it (-update), and the two must not use it at once (a
// crash while the window was dragged: SDL updated it meanwhile). So Tolga does the update
// itself, holding the context's lock, which the render thread holds while it draws and shows a
// frame; SDL's own update (in its swap) isn't used.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static NSOpenGLContext* g_gl = nil;
static void macMetalResize(int w, int h, double scale);
static std::atomic<int> g_surfaceW{0}, g_surfaceH{0};  // the size the context's surface has now

bool macSurfaceSize(int* w, int* h) {
    if (!g_gl) return false;
    *w = g_surfaceW.load();
    *h = g_surfaceH.load();
    return *w > 0 && *h > 0;
}

// SDL starts a display link for every OpenGL context it makes: it wakes at each refresh of the
// screen (120 times a second on a ProMotion one) for the vsync wait in SDL_GL_SwapWindow. Tolga
// never calls that on macOS (Metal shows the picture, or CGLFlushDrawable), so it only cost
// time: a quarter of the app's busy time while a video played (measured with `sample`). SDL has
// no call for it: stopped through its context's own field (another SDL without that field:
// left as it is). TOLGA_MAC_DISPLAYLINK=1 leaves it running, to compare.
static void stopSdlDisplayLink(NSOpenGLContext* ctx) {
    const char* keep = getenv("TOLGA_MAC_DISPLAYLINK");
    if (!ctx || (keep && *keep == '1')) return;
    Ivar iv = class_getInstanceVariable([ctx class], "displayLink");
    const char* type = iv ? ivar_getTypeEncoding(iv) : nullptr;
    if (!type || type[0] != '^') return;  // (a pointer: CVDisplayLinkRef)
    CVDisplayLinkRef link = *(CVDisplayLinkRef*)((char*)(void*)ctx + ivar_getOffset(iv));
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (link && CVDisplayLinkIsRunning(link)) CVDisplayLinkStop(link);
#pragma clang diagnostic pop
}

void macSetGLContext(void* sdlGlContext) {
    g_gl = (NSOpenGLContext*)sdlGlContext;
    stopSdlDisplayLink(g_gl);
}

bool macGLMakeCurrent(int swapInterval) {
    if (!g_gl) return false;
    CGLContextObj c = [g_gl CGLContextObj];
    if (CGLSetCurrentContext(c) != kCGLNoError) return false;
    GLint interval = swapInterval;
    CGLSetParameter(c, kCGLCPSwapInterval, &interval);
    return true;
}
void macGLLock() { if (g_gl) CGLLockContext([g_gl CGLContextObj]); }
void macGLUnlock() { if (g_gl) CGLUnlockContext([g_gl CGLContextObj]); }
void macGLFlush() { if (g_gl) CGLFlushDrawable([g_gl CGLContextObj]); }
void macGLDone() { CGLSetCurrentContext(nullptr); }

bool macDrawableSize(SDL_Window* window, int* w, int* h, float* scale) {
    NSWindow* win = nsWindowOf(window);
    NSView* view = win ? win.contentView : nil;
    if (!view) return false;
    const NSRect px = [view convertRectToBacking:view.bounds];
    const int pw = (int)px.size.width, ph = (int)px.size.height;
    if (pw <= 0 || ph <= 0) return false;
    static int lastW = 0, lastH = 0;
    static NSScreen* lastScreen = nil;
    if (pw != lastW || ph != lastH || win.screen != lastScreen) {  // let the GL drawable follow the view
        lastW = pw;
        lastH = ph;
        lastScreen = win.screen;
        macMetalResize(pw, ph, win.backingScaleFactor);
        if (g_gl && macMetalActive()) {
            // Metal shows the picture: the render thread draws into its own surfaces, never the
            // view's, so the context needn't follow the view, nor its lock be taken here (the
            // render thread holds it while it waits for a free drawable, up to 35 ms, and the
            // window's steps while it changed size waited that long)
            g_surfaceW = pw;
            g_surfaceH = ph;
        } else if (g_gl) {
            CGLContextObj c = [g_gl CGLContextObj];
            CGLLockContext(c);  // (the render thread doesn't draw meanwhile)
            [g_gl update];
            g_surfaceW = pw;
            g_surfaceH = ph;
            CGLUnlockContext(c);
        } else {
            [[NSOpenGLContext currentContext] update];
        }
    }
    *w = pw;
    *h = ph;
    *scale = view.bounds.size.width > 0 ? (float)(px.size.width / view.bounds.size.width) : 1.0f;
    return true;
}
#pragma clang diagnostic pop

@interface TolgaAboutTarget : NSObject
@property (nonatomic) void (*callback)(void);
- (void)showAbout:(id)sender;
@end
@implementation TolgaAboutTarget
- (void)showAbout:(id)sender { (void)sender; if (self.callback) self.callback(); }
@end

void macHookAboutMenu(void (*onAbout)()) {
    static TolgaAboutTarget* target = nil;  // menu items don't retain their target
    if (!target) target = [TolgaAboutTarget new];
    target.callback = onAbout;
    NSMenu* appMenu = [[[NSApp mainMenu] itemAtIndex:0] submenu];
    for (NSMenuItem* item in appMenu.itemArray) {
        if (item.action == @selector(orderFrontStandardAboutPanel:)) {
            item.target = target;
            item.action = @selector(showAbout:);
            item.title = [NSString stringWithUTF8String:T("About Tolga Player")];
        }
    }
}

void macBringToFront(SDL_Window* window) {
    NSWindow* w = nsWindowOf(window);
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
    }
    if (w) [w makeKeyAndOrderFront:nil];
}

void macNoteRecentFile(const std::string& path) {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    if (url) [[NSDocumentController sharedDocumentController] noteNewRecentDocumentURL:url];
}

void macClearRecentFiles() {
    [[NSDocumentController sharedDocumentController] clearRecentDocuments:nil];
}


// ------------------------------------------------------------------ media keys, Now Playing

#import <MediaPlayer/MediaPlayer.h>

static void (*g_mediaCommand)(int, double) = nullptr;

void macWaitForEvents(int timeoutMs) {
    @autoreleasepool {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, timeoutMs / 1000.0, true);
    }
}

// (a stop, not a wake-up: woken without a source handled, the run loop goes on waiting)
void macWakeMain() { CFRunLoopStop(CFRunLoopGetMain()); }

void macMediaStart(void (*onCommand)(int command, double value)) {
    @autoreleasepool {
    if (@available(macOS 10.12.2, *)) {
        g_mediaCommand = onCommand;
        MPRemoteCommandCenter* c = [MPRemoteCommandCenter sharedCommandCenter];
        auto add = [](MPRemoteCommand* cmd, int what) {
            cmd.enabled = YES;
            [cmd addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
                (void)e;
                if (g_mediaCommand) g_mediaCommand(what, 0);
                return MPRemoteCommandHandlerStatusSuccess;
            }];
        };
        add(c.togglePlayPauseCommand, MediaTogglePause);
        add(c.playCommand, MediaPlay);
        add(c.pauseCommand, MediaPause);
        add(c.nextTrackCommand, MediaNext);
        add(c.previousTrackCommand, MediaPrevious);
        c.changePlaybackPositionCommand.enabled = YES;
        [c.changePlaybackPositionCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
            if (g_mediaCommand) g_mediaCommand(MediaSeekTo, ((MPChangePlaybackPositionCommandEvent*)e).positionTime);
            return MPRemoteCommandHandlerStatusSuccess;
        }];
        c.skipForwardCommand.enabled = YES;
        c.skipForwardCommand.preferredIntervals = @[ @10 ];
        [c.skipForwardCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
            if (g_mediaCommand) g_mediaCommand(MediaSkipBy, ((MPSkipIntervalCommandEvent*)e).interval);
            return MPRemoteCommandHandlerStatusSuccess;
        }];
        c.skipBackwardCommand.enabled = YES;
        c.skipBackwardCommand.preferredIntervals = @[ @10 ];
        [c.skipBackwardCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* e) {
            if (g_mediaCommand) g_mediaCommand(MediaSkipBy, -((MPSkipIntervalCommandEvent*)e).interval);
            return MPRemoteCommandHandlerStatusSuccess;
        }];
    }
    }
}

// on a queue of its own: telling the system took the main thread up to a second at a time
static dispatch_queue_t nowPlayingQueue() {
    static dispatch_queue_t queue = dispatch_queue_create("tolga.nowplaying", DISPATCH_QUEUE_SERIAL);
    return queue;
}
static id g_artwork = nil;  // MPMediaItemArtwork of the video playing (on that queue only)

void macMediaSetArtwork(const unsigned char* rgba, int w, int h) {
    NSData* data = (rgba && w > 0 && h > 0) ? [[NSData alloc] initWithBytes:rgba length:size_t(w) * size_t(h) * 4] : nil;
    dispatch_async(nowPlayingQueue(), ^{
    @autoreleasepool {
    if (@available(macOS 10.13.2, *)) {
        if (g_artwork) { [g_artwork release]; g_artwork = nil; }
        if (data) {
            // made smaller (Control Center shows it small): at most 640 pixels wide
            const int tw = std::min(w, 640), th = std::max(1, int(double(h) * tw / w));
            CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGDataProviderRef src = CGDataProviderCreateWithCFData((CFDataRef)data);
            CGImageRef full = CGImageCreate(size_t(w), size_t(h), 8, 32, size_t(w) * 4, cs,
                                            kCGBitmapByteOrderDefault | kCGImageAlphaNoneSkipLast, src, nullptr, false,
                                            kCGRenderingIntentDefault);
            CGContextRef ctx = CGBitmapContextCreate(nullptr, size_t(tw), size_t(th), 8, 0, cs,
                                                     kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst);
            CGImageRef small = nullptr;
            if (full && ctx) {
                CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
                CGContextDrawImage(ctx, CGRectMake(0, 0, tw, th), full);
                small = CGBitmapContextCreateImage(ctx);
            }
            if (small) {
                NSImage* img = [[NSImage alloc] initWithCGImage:small size:NSMakeSize(tw, th)];
                g_artwork = [[MPMediaItemArtwork alloc] initWithBoundsSize:img.size
                                                            requestHandler:^NSImage*(CGSize size) { (void)size; return img; }];
                [img release];  // (the handler keeps it)
                CGImageRelease(small);
            }
            if (ctx) CGContextRelease(ctx);
            if (full) CGImageRelease(full);
            CGDataProviderRelease(src);
            CGColorSpaceRelease(cs);
            [data release];
        }
        MPNowPlayingInfoCenter* center = [MPNowPlayingInfoCenter defaultCenter];
        if (center.nowPlayingInfo) {
            NSMutableDictionary* info = [[center.nowPlayingInfo mutableCopy] autorelease];
            if (g_artwork) info[MPMediaItemPropertyArtwork] = g_artwork;
            else [info removeObjectForKey:MPMediaItemPropertyArtwork];
            center.nowPlayingInfo = info;
        }
    }
    }
    });
}

void macMediaSetArtworkImage(const std::string& imageFile) {
    NSData* data = [[NSData alloc] initWithBytes:imageFile.data() length:imageFile.size()];
    dispatch_async(nowPlayingQueue(), ^{
    @autoreleasepool {
    if (@available(macOS 10.13.2, *)) {
        NSImage* img = [[NSImage alloc] initWithData:data];
        [data release];
        if (!img) return;
        if (g_artwork) [g_artwork release];
        g_artwork = [[MPMediaItemArtwork alloc] initWithBoundsSize:img.size
                                                    requestHandler:^NSImage*(CGSize size) { (void)size; return img; }];
        [img release];  // (the handler keeps it)
        MPNowPlayingInfoCenter* center = [MPNowPlayingInfoCenter defaultCenter];
        if (center.nowPlayingInfo) {
            NSMutableDictionary* info = [[center.nowPlayingInfo mutableCopy] autorelease];
            info[MPMediaItemPropertyArtwork] = g_artwork;
            center.nowPlayingInfo = info;
        }
    }
    }
    });
}

void macMediaUpdate(bool active, const std::string& title, double duration, double position, bool playing) {
    dispatch_queue_t queue = nowPlayingQueue();
    const std::string name8 = title;
    dispatch_async(queue, ^{
    @autoreleasepool {
    if (@available(macOS 10.12.2, *)) {
        const std::string& title = name8;
        MPNowPlayingInfoCenter* center = [MPNowPlayingInfoCenter defaultCenter];
        if (!active) {
            center.nowPlayingInfo = nil;
            center.playbackState = MPNowPlayingPlaybackStateStopped;
            return;
        }
        NSString* name = [NSString stringWithUTF8String:title.c_str()];
        NSMutableDictionary* info = [NSMutableDictionary dictionary];
        info[MPMediaItemPropertyTitle] = name ? name : @"";
        if (duration > 0) info[MPMediaItemPropertyPlaybackDuration] = @(duration);
        info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = @(position);
        info[MPNowPlayingInfoPropertyPlaybackRate] = @(playing ? 1.0 : 0.0);
        info[MPNowPlayingInfoPropertyMediaType] = @(MPNowPlayingInfoMediaTypeVideo);
        if (g_artwork) info[MPMediaItemPropertyArtwork] = g_artwork;
        center.nowPlayingInfo = info;
        center.playbackState = playing ? MPNowPlayingPlaybackStatePlaying : MPNowPlayingPlaybackStatePaused;
    }
    }
    });
}

// ------------------------------------------------------------------ the picture through Metal

#import <QuartzCore/QuartzCore.h>
#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#import <OpenGL/gl3.h>

// The view holding the Metal layer: above SDL's, letting the mouse through to it
@interface TolgaPassView : NSView
@end
@implementation TolgaPassView
- (NSView*)hitTest:(NSPoint)point { (void)point; return nil; }
- (BOOL)acceptsFirstResponder { return NO; }
@end

// The picture shown through Metal (as mpv's own window, whose layer is a CAMetalLayer): the
// render thread draws with the OpenGL context into one of three IOSurfaces, and the surface is
// copied into the layer's drawable and presented by Metal. Shown through OpenGL
// (CGLFlushDrawable), a frame had to wait for the WindowServer, which kept it back while the
// system's volume / brightness indicator or Control Center faded (a stutter in the video).
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <IOSurface/IOSurface.h>
#import <OpenGL/CGLIOSurface.h>

namespace {
struct MetalSlot {
    IOSurfaceRef surface = nullptr;
    GLuint tex = 0, fbo = 0;
    id<MTLTexture> texture = nil;
};
id<MTLDevice> g_mtlDevice = nil;
id<MTLCommandQueue> g_mtlQueue = nil;
id<MTLRenderPipelineState> g_mtlPipe = nil;
CAMetalLayer* g_mtlLayer = nil;
MetalSlot g_slots[3];
int g_slotW = 0, g_slotH = 0, g_slot = 0;

const char* kMetalShader = R"(
#include <metal_stdlib>
using namespace metal;
struct V { float4 p [[position]]; float2 t; };
vertex V vs(uint i [[vertex_id]]) {
    float2 q = float2((i << 1) & 2, i & 2);
    V o;
    o.p = float4(q * 2.0 - 1.0, 0.0, 1.0);
    o.t = q;  // (OpenGL's bottom row is the surface's first: the picture comes out upright)
    return o;
}
fragment float4 fs(V in [[stage_in]], texture2d<float> tex [[texture(0)]]) {
    constexpr sampler s(filter::nearest, address::clamp_to_edge);
    return tex.sample(s, in.t);
}
)";

void freeSlots() {
    for (MetalSlot& s : g_slots) {
        if (s.fbo) glDeleteFramebuffers(1, &s.fbo);
        if (s.tex) glDeleteTextures(1, &s.tex);
        if (s.texture) [s.texture release];
        if (s.surface) CFRelease(s.surface);
        s = MetalSlot{};
    }
    g_slotW = g_slotH = 0;
}

bool makeSlots(int w, int h) {
    freeSlots();
    CGLContextObj ctx = CGLGetCurrentContext();
    if (!ctx) return false;
    for (MetalSlot& s : g_slots) {
        NSDictionary* props = @{
            (id)kIOSurfaceWidth: @(w),
            (id)kIOSurfaceHeight: @(h),
            (id)kIOSurfaceBytesPerElement: @4,
            (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA'),
        };
        s.surface = IOSurfaceCreate((CFDictionaryRef)props);
        if (!s.surface) { freeSlots(); return false; }
        glGenTextures(1, &s.tex);
        glBindTexture(GL_TEXTURE_RECTANGLE, s.tex);
        if (CGLTexImageIOSurface2D(ctx, GL_TEXTURE_RECTANGLE, GL_RGBA, w, h, GL_BGRA,
                                   GL_UNSIGNED_INT_8_8_8_8_REV, s.surface, 0) != kCGLNoError) {
            glBindTexture(GL_TEXTURE_RECTANGLE, 0);
            freeSlots();
            return false;
        }
        glBindTexture(GL_TEXTURE_RECTANGLE, 0);
        glGenFramebuffers(1, &s.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, s.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, s.tex, 0);
        const GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (st != GL_FRAMEBUFFER_COMPLETE) { freeSlots(); return false; }
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                     width:NSUInteger(w)
                                                                                    height:NSUInteger(h)
                                                                                 mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModeShared;
        s.texture = [g_mtlDevice newTextureWithDescriptor:d iosurface:s.surface plane:0];
        if (!s.texture) { freeSlots(); return false; }
    }
    g_slotW = w;
    g_slotH = h;
    g_slot = 0;
    return true;
}
}  // namespace

bool macMetalAttach(SDL_Window* window, void* sdlGlContext) {
    const char* on = getenv("TOLGA_MAC_METAL");
    if (on && *on == '0') return false;
    NSWindow* win = nsWindowOf(window);
    NSView* content = win ? win.contentView : nil;
    if (!content) return false;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return false;
    NSError* err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:[NSString stringWithUTF8String:kMetalShader] options:nil error:&err];
    if (!lib) {
        fprintf(stderr, "[mac] Metal: the shader: %s\n", err ? err.localizedDescription.UTF8String : "?");
        [device release];
        return false;
    }
    MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
    id<MTLFunction> vs = [lib newFunctionWithName:@"vs"];
    id<MTLFunction> fs = [lib newFunctionWithName:@"fs"];
    pd.vertexFunction = vs;
    pd.fragmentFunction = fs;
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    id<MTLRenderPipelineState> pipe = [device newRenderPipelineStateWithDescriptor:pd error:&err];
    [pd release];
    [vs release];
    [fs release];
    [lib release];
    if (!pipe) {
        fprintf(stderr, "[mac] Metal: the pipeline: %s\n", err ? err.localizedDescription.UTF8String : "?");
        [device release];
        return false;
    }
    CAMetalLayer* layer = [[CAMetalLayer alloc] init];
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    layer.opaque = YES;
    layer.presentsWithTransaction = NO;
    layer.maximumDrawableCount = 3;
    layer.allowsNextDrawableTimeout = YES;
    layer.contentsScale = win.backingScaleFactor;
    const NSRect px = [content convertRectToBacking:content.bounds];
    layer.drawableSize = CGSizeMake(px.size.width, px.size.height);
    CGColorRef black = CGColorCreateGenericRGB(0, 0, 0, 1);
    layer.backgroundColor = black;
    CGColorRelease(black);
    TolgaPassView* view = [[TolgaPassView alloc] initWithFrame:content.bounds];
    view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    view.layer = layer;  // (layer-hosting: the layer first, then wantsLayer)
    view.wantsLayer = YES;
    [content addSubview:view];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [(NSOpenGLContext*)sdlGlContext clearDrawable];  // SDL's surface isn't shown any more
#pragma clang diagnostic pop
    g_mtlDevice = device;
    g_mtlQueue = [device newCommandQueue];
    g_mtlPipe = pipe;
    g_mtlLayer = layer;  // (all kept for the app's life)
    fprintf(stderr, "[mac] the picture is shown through Metal\n");
    return true;
}

bool macMetalActive() { return g_mtlLayer != nil; }

void macSetSeeThrough(SDL_Window* window, bool on) {
    static int state = -1;
    static bool redo = false;   // (put back after something made it opaque: not logged each time)
    if (!g_mtlLayer) return;
    NSWindow* win = nsWindowOf(window);
    if (!win) return;
    if (state == int(on)) {
        // something (SDL, AppKit) may make the window or the layers opaque again: noticed and undone
        if (on) {
            const bool winOpaque = win.isOpaque, layerOpaque = g_mtlLayer.isOpaque;
            const double sdlBg = win.contentView.layer && win.contentView.layer.backgroundColor
                                     ? CGColorGetAlpha(win.contentView.layer.backgroundColor) : 0.0;
            if (winOpaque || layerOpaque || sdlBg > 0.0) {
                // how often, and by what: one line every 10 s at most (it was once a line a frame)
                static int count = 0, byWindow = 0, byLayer = 0, bySdl = 0;
                static double since = 0;
                ++count;
                byWindow += int(winOpaque);
                byLayer += int(layerOpaque);
                bySdl += int(sdlBg > 0.0);
                const double now = CACurrentMediaTime();
                if (since == 0 || now - since >= 10.0) {
                    fprintf(stderr, "[mac] see-through: made opaque again %d time(s) in %.0f s (the window %d, the Metal layer %d, SDL's view %d): undone\n",
                            count, since == 0 ? 0.0 : now - since, byWindow, byLayer, bySdl);
                    count = byWindow = byLayer = bySdl = 0;
                    since = now;
                }
                redo = true;
                state = -1;  // (set again below)
            } else {
                return;
            }
        } else {
            return;
        }
    }
    state = int(on);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    win.opaque = !on;
    win.backgroundColor = on ? [NSColor clearColor] : [NSColor blackColor];
    g_mtlLayer.opaque = !on;
    CGColorRef bgc = CGColorCreateGenericRGB(0, 0, 0, on ? 0 : 1);
    g_mtlLayer.backgroundColor = bgc;
    // SDL's own view under the picture: its OpenGL layer is filled black (seen in the list
    // below: layer.bg alpha 1), which hid the desktop
    NSView* sdlView = win.contentView;
    if (sdlView.layer) {
        sdlView.layer.backgroundColor = bgc;
        sdlView.layer.opaque = NO;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (g_gl) {
        const GLint opacity = on ? 0 : 1;
        [g_gl setValues:&opacity forParameter:NSOpenGLContextParameterSurfaceOpacity];
    }
#pragma clang diagnostic pop
    CGColorRelease(bgc);
    [CATransaction commit];
    if (!redo)
        fprintf(stderr, "[mac] see-through %s (SDL's view layer bg alpha now %.2f)\n", on ? "on" : "off",
                sdlView.layer && sdlView.layer.backgroundColor ? CGColorGetAlpha(sdlView.layer.backgroundColor) : -1.0);
    redo = false;
}

// main thread (macDrawableSize): the layer follows the view
static void macMetalResize(int w, int h, double scale) {
    if (!g_mtlLayer) return;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    g_mtlLayer.contentsScale = scale;
    g_mtlLayer.drawableSize = CGSizeMake(w, h);
    [CATransaction commit];
}

int macMetalBegin(int w, int h) {
    if (!g_mtlLayer || w <= 0 || h <= 0) return 0;
    if ((w != g_slotW || h != g_slotH) && !makeSlots(w, h)) {
        fprintf(stderr, "[mac] Metal: no surface of %dx%d\n", w, h);
        return 0;
    }
    return int(g_slots[g_slot].fbo);
}

void macMetalPresent() {
    if (!g_mtlLayer || !g_slotW) return;
    glFlush();
    glFinish();  // (OpenGL is done with the surface before Metal reads it)
    @autoreleasepool {
        id<CAMetalDrawable> d = [g_mtlLayer nextDrawable];
        if (d) {
            id<MTLCommandBuffer> cb = [g_mtlQueue commandBuffer];
            MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = d.texture;
            rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
            [e setRenderPipelineState:g_mtlPipe];
            [e setFragmentTexture:g_slots[g_slot].texture atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [e endEncoding];
            [cb presentDrawable:d];
            [cb commit];
        }
    }
    g_slot = (g_slot + 1) % 3;
}

void macMetalBindFirst() {  // (render thread, before mpv's render context: it draws a test into the bound framebuffer)
    if (const int fbo = macMetalBegin(64, 64)) glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fbo));
}

void macMetalFree() { freeSlots(); }  // (render thread, its context current)
