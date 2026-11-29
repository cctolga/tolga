#include "MacWindow.h"
#include "I18n.h"

#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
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

void macSetupWindow(SDL_Window* window) {
    NSWindow* win = nsWindowOf(window);
    if (!win) return;
    win.styleMask |= NSWindowStyleMaskFullSizeContentView;  // content (the video) under the title bar
    win.titlebarAppearsTransparent = YES;
    win.titleVisibility = NSWindowTitleVisible;
    win.backgroundColor = [NSColor blackColor];
}

void macSetAppearance(SDL_Window* window, bool light) {
    NSWindow* win = nsWindowOf(window);
    if (!win) return;
    NSAppearanceName name = light ? NSAppearanceNameAqua : NSAppearanceNameDarkAqua;
    if (win.appearance && [win.appearance.name isEqualToString:name]) return;
    win.appearance = [NSAppearance appearanceNamed:name];  // the title and its shade agree with Tolga's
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
    if (bar.hidden != hide) bar.hidden = hide;
}

// The window's OpenGL context, drawn with on the render thread (RenderThread). macOS lets the
// main thread only follow the view with it (-update), and the two must not use it at once (a
// crash while the window was dragged: SDL updated it meanwhile). So Tolga does the update
// itself, holding the context's lock, which the render thread holds while it draws and shows a
// frame; SDL's own update (in its swap) isn't used.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static NSOpenGLContext* g_gl = nil;
static std::atomic<int> g_surfaceW{0}, g_surfaceH{0};  // the size the context's surface has now

bool macSurfaceSize(int* w, int* h) {
    if (!g_gl) return false;
    *w = g_surfaceW.load();
    *h = g_surfaceH.load();
    return *w > 0 && *h > 0;
}

void macSetGLContext(void* sdlGlContext) { g_gl = (NSOpenGLContext*)sdlGlContext; }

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
        if (g_gl) {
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

