#pragma once
// macOS window look like IINA: the title bar is transparent and the video runs under it;
// the traffic-light buttons and the title fade in and out together with the controls.
// No-ops on other platforms.

#include <string>

struct SDL_Window;

// what the media keys / Control Center ask for (macMediaStart)
enum MediaCommand { MediaTogglePause = 1, MediaPlay, MediaPause, MediaNext, MediaPrevious, MediaSeekTo, MediaSkipBy };

#ifdef __APPLE__
void macSetupWindow(SDL_Window* window);                 // call again after leaving fullscreen
// `handler(true)` as macOS' full screen animation (in or out) starts, before it takes the window's
// picture; `handler(false)` when it has ended (or failed). Main thread.
void macOnFullscreenTransition(SDL_Window* window, void (*handler)(bool starting));
// main thread, while the window is a window and settled: its frame, given back after full screen
void macNoteWindowedFrame(SDL_Window* window);
void macSetTitlebarAlpha(SDL_Window* window, float alpha);  // 0 = hidden (and not clickable), 1 = shown
void macSetAppearance(SDL_Window* window, bool light);     // the title bar in Tolga's light or dark look
// The window drawn see-through where the picture is (the idle screen's background is partly
// transparent): the desktop shows behind it. Only with the picture shown through Metal. Main
// thread; does nothing when `on` is as it was.
void macSetSeeThrough(SDL_Window* window, bool on);
// The size of the OpenGL drawable in pixels and its pixels per point, read from the view
// itself. While the window zooms or goes fullscreen, SDL's window and pixel sizes can come
// from different moments of the animation; this one always matches what is drawn.
// Also lets the GL context catch up with a new view size.
bool macDrawableSize(SDL_Window* window, int* w, int* h, float* scale);
// The OpenGL context used from the render thread (see MacWindow.mm): set on the main thread
// before it starts; the rest is called on the render thread.
void macSetGLContext(void* sdlGlContext);
bool macGLMakeCurrent(int swapInterval);
void macGLLock();
void macGLUnlock();
void macGLFlush();
void macGLDone();
// the size (pixels) the context's surface was last made to follow (render thread, under macGLLock)
bool macSurfaceSize(int* w, int* h);
// The keyboard's media keys, the Control Center and the headphones' buttons ("Now Playing"),
// handled by Tolga (mpv's own handling held the main thread up). `onCommand` gets a
// MediaCommand and its value (seconds, for SeekTo / SkipBy) on the main thread.
void macMediaStart(void (*onCommand)(int command, double value));
// The main thread waits for events in its run loop at most `timeoutMs` (SDL's wait didn't
// return while Control Center was open); macWakeMain (any thread) ends the wait.
void macWaitForEvents(int timeoutMs);
void macWakeMain();
// The picture shown through Metal (TOLGA_MAC_METAL=0: through OpenGL as before). Main thread,
// before the render thread starts; false: not used.
bool macMetalAttach(SDL_Window* window, void* sdlGlContext);
bool macMetalActive();
// render thread, under macGLLock: the framebuffer to draw a w x h frame into (0: none), then shown
int macMetalBegin(int w, int h);
void macMetalPresent();
void macMetalBindFirst();  // (before mpv's render context is made)
void macMetalFree();
// What is playing (shown in Control Center); `active` false: nothing (the entry goes away)
void macMediaUpdate(bool active, const std::string& title, double duration, double position, bool playing);
// Its picture there: w x h pixels, 4 bytes each (red, green, blue, unused); null: none. Any thread.
void macMediaSetArtwork(const unsigned char* rgba, int w, int h);
// ... or from an image file's bytes (JPEG / PNG). Any thread.
void macMediaSetArtworkImage(const std::string& imageFile);
// "About Tolga Player" in the app menu calls `onAbout` instead of the standard panel.
void macHookAboutMenu(void (*onAbout)());
// Brings the app and the window to the front. Since macOS 14 SDL leaves activation to the
// system, and when Finder opens a file with the app ("Open With") the window then stays
// invisible for several seconds while the movie already plays.
void macBringToFront(SDL_Window* window);
// The system's recent documents (shown in the app's Dock menu).
void macNoteRecentFile(const std::string& path);
void macClearRecentFiles();
#else
inline void macNoteRecentFile(const std::string&) {}
inline void macClearRecentFiles() {}
inline void macBringToFront(SDL_Window*) {}
inline void macHookAboutMenu(void (*)()) {}
inline void macSetupWindow(SDL_Window*) {}
inline void macOnFullscreenTransition(SDL_Window*, void (*)(bool)) {}
inline void macNoteWindowedFrame(SDL_Window*) {}
inline void macSetTitlebarAlpha(SDL_Window*, float) {}
inline void macSetAppearance(SDL_Window*, bool) {}
inline void macSetSeeThrough(SDL_Window*, bool) {}
inline bool macDrawableSize(SDL_Window*, int*, int*, float*) { return false; }
inline void macSetGLContext(void*) {}
inline bool macGLMakeCurrent(int) { return false; }
inline void macGLLock() {}
inline void macGLUnlock() {}
inline void macGLFlush() {}
inline void macGLDone() {}
inline bool macSurfaceSize(int*, int*) { return false; }
inline void macMediaStart(void (*)(int, double)) {}
inline void macWaitForEvents(int) {}
inline void macWakeMain() {}
inline bool macMetalAttach(SDL_Window*, void*) { return false; }
inline bool macMetalActive() { return false; }
inline int macMetalBegin(int, int) { return 0; }
inline void macMetalPresent() {}
inline void macMetalBindFirst() {}
inline void macMetalFree() {}
inline void macMediaUpdate(bool, const std::string&, double, double, bool) {}
inline void macMediaSetArtwork(const unsigned char*, int, int) {}
inline void macMediaSetArtworkImage(const std::string&) {}
#endif
