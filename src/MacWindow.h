#pragma once
// macOS window look like IINA: the title bar is transparent and the video runs under it;
// the traffic-light buttons and the title fade in and out together with the controls.
// No-ops on other platforms.

#include <string>

struct SDL_Window;

#ifdef __APPLE__
void macSetupWindow(SDL_Window* window);                 // call again after leaving fullscreen
void macSetTitlebarAlpha(SDL_Window* window, float alpha);  // 0 = hidden (and not clickable), 1 = shown
void macSetAppearance(SDL_Window* window, bool light);     // the title bar in Tolga's light or dark look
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
inline void macSetTitlebarAlpha(SDL_Window*, float) {}
inline void macSetAppearance(SDL_Window*, bool) {}
inline bool macDrawableSize(SDL_Window*, int*, int*, float*) { return false; }
inline void macSetGLContext(void*) {}
inline bool macGLMakeCurrent(int) { return false; }
inline void macGLLock() {}
inline void macGLUnlock() {}
inline void macGLFlush() {}
inline void macGLDone() {}
inline bool macSurfaceSize(int*, int*) { return false; }
#endif
