#pragma once
// The keyboard shortcuts: what each key does, as the user set it in Settings > Keyboard
// Shortcuts (defaults otherwise). Kept in keys.txt in the config folder, one "action=keys" a line.
// Escape and the keyboard's media keys are fixed.
#include <SDL3/SDL.h>
#include <string>

namespace keys {

enum Action {
    PlayPause, SeekBack, SeekForward, VolumeUp, VolumeDown, Mute, FullScreen, Next, Playlist,
    AudioPanel, SubtitlesPanel, SubtitlesToggle, SubtitleCycle, AbLoop, FrameForward, FrameBack,
    OpenFile, OpenUrl, Network, Screenshot, PictureInPicture, Quit,
    Count,
    None = -1
};

// A key with its modifiers. `cmd` is Command on a Mac and Ctrl elsewhere.
struct Combo {
    SDL_Keycode key = 0;
    bool cmd = false, shift = false, alt = false;
    bool empty() const { return key == 0; }
    bool operator==(const Combo& o) const { return key == o.key && cmd == o.cmd && shift == o.shift && alt == o.alt; }
};

void load(const std::string& file);   // the defaults, then what the file changes
const char* label(Action a);           // English, for T()
Combo get(Action a);
// Gives `a` these keys; another action that had them loses them (returned, None if none). Saved.
Action set(Action a, const Combo& c);
void resetAll();                        // the defaults again (saved)
bool isDefault();
Combo fromEvent(const SDL_KeyboardEvent& e);
Action find(const SDL_KeyboardEvent& e);
// "Cmd+Shift+S", "Space", "←" ...; "—" for none
std::string text(const Combo& c);

}  // namespace keys
