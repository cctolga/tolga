#include "Keymap.h"
#include "Paths.h"

#include <array>
#include <fstream>
#include <sstream>

namespace keys {
namespace {

struct Entry {
    const char* id;     // in keys.txt
    const char* label;  // English (Settings > Keyboard Shortcuts)
    Combo def;
};

const std::array<Entry, Count> kEntries = {{
    {"play-pause",       "Play / Pause",                {SDLK_SPACE}},
    {"seek-back",        "5 seconds back",              {SDLK_LEFT}},
    {"seek-forward",     "5 seconds forward",           {SDLK_RIGHT}},
    {"volume-up",        "Volume up",                   {SDLK_UP}},
    {"volume-down",      "Volume down",                 {SDLK_DOWN}},
    {"mute",             "Mute",                        {SDLK_M}},
    {"full-screen",      "Full Screen",                 {SDLK_F}},
    {"next",             "Next in the playlist",        {SDLK_N}},
    {"playlist",         "Playlist",                    {SDLK_P}},
    {"audio-panel",      "Audio panel",                 {SDLK_A}},
    {"subtitles-panel",  "Subtitles panel",             {SDLK_S}},
    {"subtitles-toggle", "Show / hide subtitles",       {SDLK_V}},
    {"subtitle-cycle",   "Next subtitle track",         {SDLK_J}},
    {"ab-loop",          "A-B loop: start, end, off",   {SDLK_L}},
    {"frame-forward",    "One frame forward",           {SDLK_PERIOD}},
    {"frame-back",       "One frame back",              {SDLK_COMMA}},
    {"open-file",        "Open File...",                {SDLK_O, true}},
    {"open-url",         "Open URL...",                 {SDLK_U, true}},
    {"network",          "Network...",                  {SDLK_K, true}},
    {"screenshot",       "Take Screenshot",             {SDLK_S, true, true}},
    {"pip",              "Picture in Picture",          {SDLK_P, true, true}},
    {"quit",             "Quit",                        {SDLK_Q, true}},
}};

std::array<Combo, Count> g_keys;
std::string g_file;

std::string toString(const Combo& c) {
    if (c.empty()) return "none";
    std::string s;
    if (c.cmd) s += "cmd+";
    if (c.shift) s += "shift+";
    if (c.alt) s += "alt+";
    return s + SDL_GetKeyName(c.key);
}

Combo fromString(std::string s) {
    Combo c;
    if (s == "none") return c;
    for (;;) {
        if (s.rfind("cmd+", 0) == 0) { c.cmd = true; s.erase(0, 4); }
        else if (s.rfind("shift+", 0) == 0) { c.shift = true; s.erase(0, 6); }
        else if (s.rfind("alt+", 0) == 0) { c.alt = true; s.erase(0, 4); }
        else break;
    }
    c.key = s.empty() ? 0 : SDL_GetKeyFromName(s.c_str());
    if (c.key == SDLK_UNKNOWN) c = Combo{};
    return c;
}

void save() {
    if (g_file.empty()) return;
    std::ofstream out(utf8Path(g_file), std::ios::trunc);
    for (int i = 0; i < Count; ++i)
        if (!(g_keys[size_t(i)] == kEntries[size_t(i)].def))  // only what differs from the defaults
            out << kEntries[size_t(i)].id << '=' << toString(g_keys[size_t(i)]) << '\n';
}

}  // namespace

void load(const std::string& file) {
    g_file = file;
    for (int i = 0; i < Count; ++i) g_keys[size_t(i)] = kEntries[size_t(i)].def;
    std::ifstream in(utf8Path(file));
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string id = line.substr(0, eq), value = line.substr(eq + 1);
        for (int i = 0; i < Count; ++i)
            if (id == kEntries[size_t(i)].id) g_keys[size_t(i)] = fromString(value);
    }
}

const char* label(Action a) { return a >= 0 && a < Count ? kEntries[size_t(a)].label : ""; }
Combo get(Action a) { return a >= 0 && a < Count ? g_keys[size_t(a)] : Combo{}; }

Action set(Action a, const Combo& c) {
    if (a < 0 || a >= Count) return None;
    Action lost = None;
    if (!c.empty())
        for (int i = 0; i < Count; ++i)
            if (i != a && g_keys[size_t(i)] == c) {
                g_keys[size_t(i)] = Combo{};
                lost = Action(i);
            }
    g_keys[size_t(a)] = c;
    save();
    return lost;
}

void resetAll() {
    for (int i = 0; i < Count; ++i) g_keys[size_t(i)] = kEntries[size_t(i)].def;
    save();
}

bool isDefault() {
    for (int i = 0; i < Count; ++i)
        if (!(g_keys[size_t(i)] == kEntries[size_t(i)].def)) return false;
    return true;
}

Combo fromEvent(const SDL_KeyboardEvent& e) {
    Combo c;
    c.key = e.key;
#ifdef __APPLE__
    c.cmd = (e.mod & SDL_KMOD_GUI) != 0;
#else
    c.cmd = (e.mod & SDL_KMOD_CTRL) != 0;
#endif
    c.shift = (e.mod & SDL_KMOD_SHIFT) != 0;
    c.alt = (e.mod & SDL_KMOD_ALT) != 0;
    return c;
}

Action find(const SDL_KeyboardEvent& e) {
    const Combo c = fromEvent(e);
    for (int i = 0; i < Count; ++i)
        if (g_keys[size_t(i)] == c) return Action(i);
    return None;
}

std::string text(const Combo& c) {
    if (c.empty()) return "\xE2\x80\x94";  // —
    std::string s;
#ifdef __APPLE__
    if (c.cmd) s += "Cmd+";
#else
    if (c.cmd) s += "Ctrl+";
#endif
    if (c.shift) s += "Shift+";
#ifdef __APPLE__
    if (c.alt) s += "Option+";
#else
    if (c.alt) s += "Alt+";
#endif
    switch (c.key) {
    case SDLK_LEFT:  return s + "\xE2\x86\x90";  // ←
    case SDLK_RIGHT: return s + "\xE2\x86\x92";  // →
    case SDLK_UP:    return s + "\xE2\x86\x91";  // ↑
    case SDLK_DOWN:  return s + "\xE2\x86\x93";  // ↓
    default: break;
    }
    const char* name = SDL_GetKeyName(c.key);
    return s + (name && *name ? name : "?");
}

}  // namespace keys
