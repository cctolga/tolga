// The home screen (nothing open) and a computer's page: included by TolgaIOS.mm inside its
// anonymous namespace, after the helpers they use.
//
// Home: the film left halfway (a big card with its picture: one tap goes on), the user's
// computers that are on (what plays there), and the recent files with a picture each and how
// far each was watched. "+" opens a file or a folder; slid left, a file shows Remove.
// A computer: what plays there as a small remote (seek bar, -10 / play / +10, volume), its
// sound and subtitles as one line each (a list opens), "Continue on this iPhone", and its
// recent files and playlist.
//
// One accent (turquoise), clean titles ("Troy (2004)", not the file name), no language codes.

void chevron(ImDrawList* dl, ImVec2 c, float dx, float dy, ImU32 col);   // (below, with the control bar)
void speakerIcon(ImDrawList* dl, ImVec2 c, ImU32 col, int waves);
void folderIcon(ImDrawList* dl, ImVec2 c, ImU32 col);   // (below, with the control bar)

const ImU32 kTeal = IM_COL32(43, 212, 205, 255);
const ImU32 kTealInk = IM_COL32(0, 22, 21, 255);        // text and icons on turquoise
const ImU32 kTealDeep = IM_COL32(14, 46, 45, 255);      // a tile behind a turquoise icon
const ImU32 kCard = IM_COL32(22, 22, 25, 255);
const ImU32 kCardHi = IM_COL32(34, 34, 38, 255);        // a card under a finger, a round button
const ImU32 kLine = IM_COL32(40, 40, 45, 255);
const ImU32 kGrey = IM_COL32(152, 152, 160, 255);       // second lines (readable on black and on cards)
const ImU32 kRed = IM_COL32(255, 105, 97, 255);
const ImU32 kTrack = IM_COL32(54, 54, 60, 255);         // a bar's empty part

// ---------------------------------------------------------------- titles and lengths
// "Troy (2004)", "Shogun · Season 1, Episode 4", "Like A Prayer"
std::string niceTitle(const std::string& name) {
    const CleanTitle c = cleanTitle(name);
    if (c.season > 0 && c.episode > 0)
        return c.title + " · " + TF("Season {0}, Episode {1}", {std::to_string(c.season), std::to_string(c.episode)});
    if (c.year > 0) return c.title + " (" + std::to_string(c.year) + ")";
    return c.title;
}

// "1 h 47 min", "22 min", "40 s"
std::string fmtLength(double seconds) {
    const long s = long(seconds + 0.5);
    if (s < 60) return TF("{} s", {std::to_string(std::max(0L, s))});
    const long m = (s + 30) / 60;
    if (m < 60) return TF("{} min", {std::to_string(m)});
    return TF("{0} h {1} min", {std::to_string(m / 60), std::to_string(m % 60)});
}

// the lengths of the files played here, kept (the recent list shows them, and how much is left)
void readLengths() {
    if (g->lengthsRead || g->configDir.empty()) return;
    g->lengthsRead = true;
    std::ifstream in(g->configDir + "lengths-ios.txt");
    for (std::string line; std::getline(in, line);) {
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) g->lengths[line.substr(tab + 1)] = std::atof(line.substr(0, tab).c_str());
    }
}
void noteLength(const std::string& path, double seconds) {
    readLengths();
    if (!(seconds > 0.0) || path.find_first_of("\t\n") != std::string::npos) return;
    double& known = g->lengths[path];
    if (std::fabs(known - seconds) < 1.0) return;
    known = seconds;
    if (!g->configDir.empty()) std::ofstream(g->configDir + "lengths-ios.txt", std::ios::app) << seconds << '\t' << path << '\n';
}
double lengthOf(const std::string& path) {
    readLengths();
    const auto it = g->lengths.find(path);
    if (it != g->lengths.end()) return it->second;
    return -1.0;
}

// ---------------------------------------------------------------- the pictures of the files
// One picture of each video played here (where it was left), 640 px wide, in <config>/posters/:
// made on a thread from the file itself now and then while it plays; read into a texture when
// the home screen shows it.
std::string posterFile(const std::string& path) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : path) h = (h ^ c) * 1099511628211ULL;
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.jpg", static_cast<unsigned long long>(h));
    return g->configDir + "posters/" + name;
}

void makePoster(const std::string& path, double seconds) {
    if (g->configDir.empty() || g->posterBusy.exchange(true)) return;
    const std::string file = posterFile(path);
    std::thread([path, seconds, file, gen = g->posterGen.load()] {
        std::vector<uint8_t> rgba, jpeg;
        int w = 0, h = 0;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = grabVideoFrame(path, seconds, 640, rgba, w, h) && encodeJpeg(rgba.data(), w, h, 82, jpeg);
        if (ok) {
            mkdir((g->configDir + "posters").c_str(), 0755);
            const std::string tmp = file + ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(jpeg.data()), std::streamsize(jpeg.size()));
            }
            std::rename(tmp.c_str(), file.c_str());
        }
        std::fprintf(stderr, "[home] picture of %s at %.0f s: %s (%dx%d, %zu bytes, %.0f ms)\n", fileName(path).c_str(),
                     seconds, ok ? "made" : "failed", w, h, jpeg.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        if (gen != g->posterGen.load()) return;   // (the app is ending)
        {
            std::lock_guard<std::mutex> lock(g->posterMutex);
            if (ok) g->posterDone.push_back(path);
        }
        g->posterBusy = false;
    }).detach();
}

// every frame while something plays: its picture now and then (at the start, then every minute)
void tickPoster(Uint64 now) {
    const PlayerState& st = g->player.state();
    if (st.idle || !(st.duration > 30.0) || isSoundFile(st) || st.path.find("://") != std::string::npos) return;
    noteLength(st.path, st.duration);
    const bool first = st.path != g->posterFor;
    if (!first && (st.paused || now - g->posterAt < 60000)) return;
    if (first && st.timePos < 0.5 && now - g->posterAt < 3000) return;   // (wait a moment: where it continues)
    if (g->posterBusy) return;
    // where it is (a film's first minutes are often black or a logo: a tenth of the way in then)
    const double at = st.timePos > std::min(st.duration * 0.05, 300.0) ? st.timePos : std::min(st.duration * 0.1, 600.0);
    g->posterFor = st.path;
    g->posterAt = now;
    makePoster(st.path, at);
}

// the picture's texture ("" none yet); a new one made since is read again
bool posterTexture(const std::string& path, unsigned& tex, int& w, int& h) {
    {
        std::lock_guard<std::mutex> lock(g->posterMutex);
        for (const std::string& p : g->posterDone) {
            auto it = g->posters.find(p);
            if (it != g->posters.end()) {
                if (it->second.tex) glDeleteTextures(1, &it->second.tex);
                g->posters.erase(it);
            }
        }
        g->posterDone.clear();
    }
    State::Poster& p = g->posters[path];
    if (!p.tried) {
        p.tried = true;
        std::ifstream in(posterFile(path), std::ios::binary);
        const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<uint8_t> rgba;
        if (!data.empty() && decodeImage(data.data(), data.size(), rgba, p.w, p.h)) {
            GLuint t = 0;
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p.w, p.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            p.tex = t;
        }
    }
    if (!p.tex) return false;
    tex = p.tex;
    w = p.w;
    h = p.h;
    return true;
}

void forgetPoster(const std::string& path) {
    auto it = g->posters.find(path);
    if (it != g->posters.end()) {
        if (it->second.tex) glDeleteTextures(1, &it->second.tex);
        g->posters.erase(it);
    }
    std::remove(posterFile(path).c_str());
}

// ---------------------------------------------------------------- a computer's films' pictures
// Asked of the computer (GET poster/<key>: made there with ffmpeg the first time, "202, ask
// again" meanwhile), one at a time on a thread, kept as the home screen's pictures are (by
// "remote:<computer>:<key>"): read from the disk at once the next time.

namespace rposter {
// (made once and never taken down: the thread waits on them until the app ends)
std::mutex& mutex = *new std::mutex;
std::condition_variable& cv = *new std::condition_variable;
std::deque<std::pair<std::string, std::string>>& queue = *new std::deque<std::pair<std::string, std::string>>;   // computer, key
std::map<std::string, int>& state = *new std::map<std::string, int>;   // its name: 1 asked, 2 here, 3 none, 4 later
std::map<std::string, Uint64>& again = *new std::map<std::string, Uint64>;   // ... when it is asked again
bool started = false;

std::string nameOf(const std::string& computer, const std::string& key) { return "remote:" + computer + ":" + key; }

void worker() {
    for (;;) {
        std::pair<std::string, std::string> job;
        {
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait(lock, [] { return !queue.empty(); });
            job = queue.front();
            queue.pop_front();
        }
        const std::string name = nameOf(job.first, job.second);
        int status = 0;
        std::string jpeg;
        const bool ok = g->link && g->link->get(job.first, "poster/" + job.second, 8000, status, jpeg);
        int now;   // 2 here, 3 none, 4 asked again later
        if (ok && status == 200 && !jpeg.empty()) {
            mkdir((g->configDir + "posters").c_str(), 0755);
            const std::string file = posterFile(name), tmp = file + ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                out.write(jpeg.data(), std::streamsize(jpeg.size()));
            }
            std::rename(tmp.c_str(), file.c_str());
            {
                std::lock_guard<std::mutex> lock(g->posterMutex);
                g->posterDone.push_back(name);   // (read again on the next frame)
            }
            g->frameReady = true;
            now = 2;
        } else if (ok && (status == 410 || status == 404)) {
            now = 3;
        } else {   // 202 (being made there), or no answer: again in a moment
            now = 4;
        }
        if (now != 4 || !ok)
            std::fprintf(stderr, "[home] the computer's picture of %s: %s\n", job.second.c_str(),
                         now == 2 ? "here" : now == 3 ? "none" : "no answer");
        std::lock_guard<std::mutex> lock(mutex);
        state[name] = now;
        if (now == 4) again[name] = SDL_GetTicks() + (ok && status == 202 ? 2500 : 15000);
    }
}
}  // namespace rposter

// a computer's film's picture (its texture when it is here; asked of the computer otherwise)
bool remotePoster(const std::string& computer, const std::string& key, unsigned& tex, int& w, int& h) {
    const std::string name = rposter::nameOf(computer, key);
    if (posterTexture(name, tex, w, h)) return true;
    std::lock_guard<std::mutex> lock(rposter::mutex);
    int& st = rposter::state[name];
    if (st == 4) {   // (being made there: asked again after a moment)
        const auto it = rposter::again.find(name);
        if (it != rposter::again.end() && SDL_GetTicks() < it->second) return false;
        st = 0;
    }
    if (st != 0) return false;
    st = 1;
    rposter::queue.emplace_back(computer, key);
    if (!rposter::started) {
        rposter::started = true;
        std::thread(rposter::worker).detach();
    }
    rposter::cv.notify_one();
    return false;
}

// ---------------------------------------------------------------- drawing pieces
void boldText(ImDrawList* dl, float size, ImVec2 p, ImU32 col, const char* text) {
    dl->AddText(ImGui::GetFont(), size, p, col, text);
    dl->AddText(ImGui::GetFont(), size, ImVec2(p.x + 0.55f, p.y), col, text);   // (one font: a little heavier)
}
float textW(const char* text, float size) { return ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x; }

// a picture filling a box (cut to its shape, as "cover"), rounded
void coverImage(ImDrawList* dl, unsigned tex, int w, int h, ImVec2 a, ImVec2 b, float r, ImDrawFlags flags = 0) {
    const float boxAr = (b.x - a.x) / std::max(1.0f, b.y - a.y), picAr = float(w) / float(std::max(1, h));
    ImVec2 uv0(0, 0), uv1(1, 1);
    if (picAr > boxAr) {
        const float keep = boxAr / picAr;
        uv0.x = (1 - keep) * 0.5f;
        uv1.x = 1 - uv0.x;
    } else {
        const float keep = picAr / boxAr;
        uv0.y = (1 - keep) * 0.5f;
        uv1.y = 1 - uv0.y;
    }
    dl->AddImageRounded(ImTextureRef((ImTextureID)(intptr_t)tex), a, b, uv0, uv1, IM_COL32_WHITE, r, flags);
}

// a box with no picture: a calm tint from the name, a film or a note in the middle
void placeholder(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, const std::string& name, bool sound, ImDrawFlags flags = 0) {
    static const ImU32 tints[] = {IM_COL32(38, 50, 58, 255), IM_COL32(46, 42, 36, 255), IM_COL32(38, 43, 54, 255),
                                  IM_COL32(51, 38, 41, 255), IM_COL32(30, 43, 42, 255), IM_COL32(44, 40, 52, 255)};
    uint32_t hsh = 2166136261u;
    for (unsigned char c : name) hsh = (hsh ^ c) * 16777619u;
    dl->AddRectFilled(a, b, tints[hsh % 6], r, flags);
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const float s = std::min(b.x - a.x, b.y - a.y) * 0.22f;
    const ImU32 ink = IM_COL32(255, 255, 255, 70);
    if (sound) {   // a note
        dl->AddLine(ImVec2(c.x + s * 0.35f, c.y - s), ImVec2(c.x + s * 0.35f, c.y + s * 0.6f), ink, 1.8f);
        dl->AddLine(ImVec2(c.x + s * 0.35f, c.y - s), ImVec2(c.x + s * 1.0f, c.y - s * 0.75f), ink, 1.8f);
        dl->AddCircleFilled(ImVec2(c.x - s * 0.05f, c.y + s * 0.65f), s * 0.42f, ink, 16);
    } else {       // a play mark
        dl->AddTriangleFilled(ImVec2(c.x - s * 0.5f, c.y - s * 0.65f), ImVec2(c.x - s * 0.5f, c.y + s * 0.65f),
                              ImVec2(c.x + s * 0.65f, c.y), ink);
    }
}

void plusIcon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddLine(ImVec2(c.x - s, c.y), ImVec2(c.x + s, c.y), col, 2.4f);
    dl->AddLine(ImVec2(c.x, c.y - s), ImVec2(c.x, c.y + s), col, 2.4f);
}
void laptopIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect(ImVec2(c.x - 8, c.y - 7), ImVec2(c.x + 8, c.y + 4), col, 2.0f, 0, 1.8f);
    dl->AddLine(ImVec2(c.x - 11, c.y + 7.5f), ImVec2(c.x + 11, c.y + 7.5f), col, 1.8f);
}
void serverIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {   // Network: a screen on a stand
    dl->AddRect(ImVec2(c.x - 9, c.y - 8), ImVec2(c.x + 9, c.y + 4), col, 2.0f, 0, 1.8f);
    dl->AddLine(ImVec2(c.x, c.y + 4), ImVec2(c.x, c.y + 8), col, 1.8f);
    dl->AddLine(ImVec2(c.x - 5, c.y + 8.5f), ImVec2(c.x + 5, c.y + 8.5f), col, 1.8f);
}
void phoneIcon(ImDrawList* dl, ImVec2 c, ImU32 col) {
    dl->AddRect(ImVec2(c.x - 5.5f, c.y - 9.5f), ImVec2(c.x + 5.5f, c.y + 9.5f), col, 3.0f, 0, 1.9f);
    dl->AddLine(ImVec2(c.x - 1.5f, c.y + 6.5f), ImVec2(c.x + 1.5f, c.y + 6.5f), col, 1.9f);
}
// a round arrow with "10" in it: back (left) or on (right). As iOS draws them: the arrow's head
// at the top, pointing the way it turns (on: right, clockwise; back: left), and the circle open
// between the head and the side it turns to.
void tenIcon(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool forward) {
    const float pi = 3.14159265f;
    const float top = -pi * 0.5f, sweep = pi * 1.7f;
    // (on: from the top back round the left, the bottom and up the right side to ~2 o'clock;
    // back: the same mirrored)
    if (forward) dl->PathArcTo(c, r, top - sweep, top, 30);
    else         dl->PathArcTo(c, r, top, top + sweep, 30);
    dl->PathStroke(col, 0, 2.0f);
    const ImVec2 end(c.x, c.y - r);   // (the top)
    const float d = forward ? 1.0f : -1.0f;
    dl->AddTriangleFilled(ImVec2(end.x + d * 6.5f, end.y), ImVec2(end.x - d * 1.5f, end.y - 5.5f), ImVec2(end.x - d * 1.5f, end.y + 5.5f), col);
    centeredText(dl, ImVec2(c.x, c.y + 1), col, "10", r * 0.62f);
}

// a thin bar with its filled part (a seek bar's look, without a knob)
void progressLine(ImDrawList* dl, ImVec2 a, ImVec2 b, float f, ImU32 fill, ImU32 back, float r = 0.0f) {
    dl->AddRectFilled(a, b, back, r);
    if (f > 0.0f) dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * std::clamp(f, 0.0f, 1.0f), b.y), fill, r);
}

// a page that scrolls under a finger (its height known from the last frame); `from` its top
struct Scroller {
    float* offset;
    float top, bottom;
    bool down;      // a finger went down in it this frame
    bool tap;       // a short tap ended in it
};
Scroller scroller(float& offset, bool& drag, float& dragY, float contentH, float top, float bottom, bool enabled) {
    ImGuiIO& io = ImGui::GetIO();
    const bool pressIn = enabled && inRect(io.MouseClickedPos[0], ImVec2(-1e6f, top), ImVec2(1e6f, bottom));
    if (io.MouseClicked[0] && pressIn) {
        drag = true;
        dragY = io.MousePos.y;
    }
    if (drag) {
        if (io.MouseDown[0] && io.MousePos.y > -FLT_MAX * 0.5f) {
            offset -= io.MousePos.y - dragY;
            dragY = io.MousePos.y;
        } else if (!io.MouseDown[0]) {
            drag = false;
        }
    }
    offset = std::clamp(offset, 0.0f, std::max(0.0f, contentH - (bottom - top)));
    Scroller s;
    s.offset = &offset;
    s.top = top;
    s.bottom = bottom;
    s.down = io.MouseClicked[0] && pressIn;
    s.tap = pressIn && io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 14.0f * 14.0f;
    return s;
}

// ---------------------------------------------------------------- the home screen
void openRecent(const RecentItem& r) {
    const std::string now = library::reopen(r);
    if (now.empty()) {
        g->note = T("This file is no longer there.");
        g->noteUntil = SDL_GetTicks() + 3000;
        library::forget(r.path);
        g->recentRead = false;
    } else {
        queueFile(now);
    }
}

void drawComputer(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now);

// The recent list: this iPhone's files and those of the computers paired that are on (one user,
// one list), newest first; a file on both (the same name) once, the one opened last.
struct HomeRow {
    std::string id;           // this list's name for it: the path here, or "<computer>:<key>"
    int local = -1;           // g->recent's (-1: a computer's)
    std::string device, deviceName;   // the computer it is on, its name
    LinkFile file;            // ... the file there
    std::string name;         // its file name
    double at = -1.0, len = -1.0;     // where it was left, its length
    long long when = 0;
    bool sound = false;
};

std::vector<HomeRow> homeRows(const std::vector<LinkComputer>& computers) {
    std::vector<HomeRow> rows;
    for (size_t i = 0; i < g->recent.size(); ++i) {
        const RecentItem& r = g->recent[i];
        HomeRow h;
        h.id = r.path;
        h.local = int(i);
        h.name = r.name;
        h.at = g->resume ? g->resume->get(r.path) : -1.0;
        h.len = lengthOf(r.path);
        h.when = r.when;
        rows.push_back(h);
    }
    if (g->link)
        for (const auto& [id, list] : g->link->recents()) {
            const auto c = std::find_if(computers.begin(), computers.end(), [&](const LinkComputer& k) { return k.id == id; });
            if (c == computers.end()) continue;
            for (const LinkFile& f : list) {
                HomeRow h;
                h.id = id + ":" + f.key;
                h.device = id;
                h.deviceName = c->name;
                h.file = f;
                h.name = f.name;
                h.at = f.pos;
                h.len = f.dur;
                h.when = f.when;
                rows.push_back(h);
            }
        }
    for (HomeRow& h : rows) h.sound = mediaKind(h.name) == 2;
    std::stable_sort(rows.begin(), rows.end(), [](const HomeRow& a, const HomeRow& b) { return a.when > b.when; });
    std::set<std::string> seen;
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&](const HomeRow& h) {
                                  std::string n = h.name;
                                  for (char& ch : n) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                                  return !seen.insert(n).second;
                              }),
               rows.end());
    if (rows.size() > 40) rows.resize(40);
    return rows;
}

// a computer's file: a small laptop in its picture's corner
void computerMark(ImDrawList* dl, const HomeRow& h, ImVec2 b) {
    if (h.device.empty()) return;
    const ImVec2 m(b.x - 15, b.y - 12);
    dl->AddRectFilled(ImVec2(m.x - 12, m.y - 9), ImVec2(m.x + 12, m.y + 9), IM_COL32(0, 0, 0, 150), 6.0f);
    dl->AddRect(ImVec2(m.x - 6.5f, m.y - 5), ImVec2(m.x + 6.5f, m.y + 3), IM_COL32(255, 255, 255, 220), 1.5f, 0, 1.4f);
    dl->AddLine(ImVec2(m.x - 8.5f, m.y + 5.5f), ImVec2(m.x + 8.5f, m.y + 5.5f), IM_COL32(255, 255, 255, 220), 1.4f);
}

// ---------------------------------------------------------------- the computer's sleep timer
// in this phone's language (the computer says its choices as minutes too)
std::string sleepChoiceText(const LinkState& ls, size_t i) {
    if (i >= ls.sleepMinutes.size()) return i < ls.sleepChoices.size() ? ls.sleepChoices[i] : std::string();
    const int m = ls.sleepMinutes[i];
    return m == 0 ? std::string(T("Off")) : m < 0 ? std::string(T("End of video")) : TF("{} min", {std::to_string(m)});
}
std::string sleepNowText(const LinkState& ls) {
    if (ls.sleep < 0 || size_t(ls.sleep) >= ls.sleepMinutes.size()) return ls.sleepText;
    const int m = ls.sleepMinutes[size_t(ls.sleep)];
    return m == 0 ? std::string(T("Off")) : m < 0 ? std::string(T("End of video"))
                                       : TF("{} min left", {std::to_string(std::max(1, (ls.sleepLeft + 59) / 60))});
}

// ---------------------------------------------------------------- where a thing is
// A section's heading with where its things are under it: "Folders" / "on Tolga's MacBook Pro"
// (a small computer before it), so a computer's folders aren't taken for this phone's.
void placeHeading(ImDrawList* dl, float L, float& y, const char* heading, const std::string& computer) {
    boldText(dl, 21.0f, ImVec2(L, y), kWhite, heading);
    y += 30;
    const ImVec2 m(L + 9, y + 8);
    dl->AddRect(ImVec2(m.x - 7, m.y - 5), ImVec2(m.x + 7, m.y + 3), kGrey, 1.5f, 0, 1.3f);
    dl->AddLine(ImVec2(m.x - 9, m.y + 5.5f), ImVec2(m.x + 9, m.y + 5.5f), kGrey, 1.3f);
    dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L + 24, y), kGrey, TF("On {}", {computer}).c_str());
    y += 30;
}

// ---------------------------------------------------------------- downloads (IosDownloads.h)

std::string fmtSize(int64_t b) {
    char t[32];
    if (b >= 1000LL * 1000 * 1000) std::snprintf(t, sizeof t, "%.1f GB", double(b) / 1e9);
    else std::snprintf(t, sizeof t, "%.0f MB", double(b) / 1e6);
    return t;
}

// A computer's file's download button (a row's right end): an arrow down; while it comes, a
// ring of how much came, with a stop; once here, a tick; failed, the arrow again in red.
void downloadMark(ImDrawList* dl, ImVec2 c, const downloads::Item* d, bool pressed) {
    const float r = 15.0f;
    if (pressed) dl->AddCircleFilled(c, r + 4, IM_COL32(255, 255, 255, 24), 32);
    if (d && d->state == downloads::Item::Done) {
        dl->AddCircleFilled(c, r, kTealDeep, 32);
        dl->PathLineTo(ImVec2(c.x - 6, c.y + 0.5f));
        dl->PathLineTo(ImVec2(c.x - 1.5f, c.y + 5));
        dl->PathLineTo(ImVec2(c.x + 6.5f, c.y - 4.5f));
        dl->PathStroke(kTeal, 0, 2.2f);
        return;
    }
    if (d && d->state == downloads::Item::Running) {
        dl->AddCircle(c, r, IM_COL32(255, 255, 255, 40), 32, 2.5f);
        const float f = d->total > 0 ? std::clamp(float(double(d->bytes) / double(d->total)), 0.0f, 1.0f) : 0.0f;
        if (f > 0.0f) {
            dl->PathArcTo(c, r, -1.5708f, -1.5708f + f * 6.2832f, 40);
            dl->PathStroke(kTeal, 0, 2.5f);
        } else {   // (its size not known yet: a turning arc)
            const float a0 = float(SDL_GetTicks() % 1000) / 1000.0f * 6.2832f;
            dl->PathArcTo(c, r, a0, a0 + 1.6f, 16);
            dl->PathStroke(kTeal, 0, 2.5f);
        }
        dl->AddRectFilled(ImVec2(c.x - 4, c.y - 4), ImVec2(c.x + 4, c.y + 4), kWhite, 1.5f);
        return;
    }
    const ImU32 col = d && d->state == downloads::Item::Failed ? kRed : kGrey;
    dl->AddCircle(c, r, col, 32, 1.6f);
    dl->AddLine(ImVec2(c.x, c.y - 7), ImVec2(c.x, c.y + 5), col, 1.8f);
    dl->PathLineTo(ImVec2(c.x - 5, c.y + 0.5f));
    dl->PathLineTo(ImVec2(c.x, c.y + 5.5f));
    dl->PathLineTo(ImVec2(c.x + 5, c.y + 0.5f));
    dl->PathStroke(col, 0, 1.8f);
}

// its button tapped: starts it (or again, failed), stops it while it comes; here already: says so
void downloadTapped(const std::string& computerId, const std::string& computerName, const std::string& key,
                    const std::string& name, double pos, double dur, const downloads::Item* d, Uint64 now) {
    const std::string id = computerId + ":" + key;
    if (d && d->state == downloads::Item::Running) {
        downloads::cancel(id);
        return;
    }
    if (d && d->state == downloads::Item::Done) {
        g->note = TF("{} is on this iPhone.", {niceTitle(name)});
        g->noteUntil = now + 3000;
        return;
    }
    const std::string url = g->link->fileUrl(computerId, key, name);
    if (url.empty()) return;
    downloads::start(id, name, computerName, url, g->link->address(computerId) + "subs/" + key, pos, dur);
    g->note = TF("Downloading {}...", {niceTitle(name)});
    g->noteUntil = now + 2500;
}

// every frame: the finished ones to the recent list (from where they were left there), the
// failed ones said; while one comes, frames now and then (its ring moves)
void tickDownloads(Uint64 now) {
    for (const downloads::Item& d : downloads::takeFinished()) {
        library::noteOpened(d.path);
        if (g->resume && d.pos > 0 && d.dur > 0) g->resume->update(d.path, d.pos, d.dur);
        if (d.dur > 0) noteLength(d.path, d.dur);
        g->recentRead = false;
        g->note = TF("{} downloaded.", {niceTitle(d.name)});
        g->noteUntil = now + 4000;
        g->frameReady = true;
    }
    for (const downloads::Item& d : downloads::takeFailed()) {
        g->note = TF("Couldn't download {}: {}", {niceTitle(d.name), T(d.error.c_str())});
        g->noteUntil = now + 5000;
        g->frameReady = true;
    }
    static Uint64 drawnAt = 0;
    if (now - drawnAt > 500) {
        drawnAt = now;
        for (const downloads::Item& d : downloads::items())
            if (d.state == downloads::Item::Running) g->frameReady = true;
    }
}

void drawIdle(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe) {
    ImGuiIO& io = ImGui::GetIO();
    const Uint64 now = SDL_GetTicks();
    if (!g->linkPage.empty() && g->link && g->panel == 0) {
        drawComputer(dl, size, safe, now);
        return;
    }
    if (!g->recentRead) {
        g->recent = library::recent();
        g->recentRead = true;
    }
    const bool panelOpen = g->panel == 6 || g->panel == 7;   // (the network's; Files)
    const bool live = !panelOpen;   // taps reach the page
    const float L = safe.x + std::max(20.0f, (safe.w - 600.0f) * 0.5f), R = safe.x + safe.w - (L - safe.x);
    const float W = R - L;

    // ---- the top: the name and Files (a file or a folder here, the computers', the network's),
    // a turquoise pill with a folder and its name
    const float barY = safe.y + 10.0f;
    boldText(dl, 30.0f, ImVec2(L, barY + 4), kWhite, "Tolga Player");
    {
        const char* label = T("Files");
        const float bw = 16 + 22 + 8 + textW(label, 16.0f) + 18, bh = 40;
        const ImVec2 ba(R - bw, barY + 22 - bh * 0.5f), bb(R, ba.y + bh);
        const bool down = live && io.MouseDown[0] && inRect(io.MouseClickedPos[0], ba, bb);
        dl->AddRectFilled(ba, bb, down ? IM_COL32(36, 186, 180, 255) : kTeal, bh * 0.5f);
        folderIcon(dl, ImVec2(ba.x + 16 + 11, ba.y + bh * 0.5f), kTealInk);
        // (dark on turquoise: one draw, not the doubled "heavier" one, which smears there)
        dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(ba.x + 16 + 22 + 8, ba.y + (bh - 16.0f) * 0.5f - 1), kTealInk, label);
        if (live && tapped(ImVec2(ba.x - 4, ba.y - 6), ImVec2(bb.x + 4, bb.y + 6))) {
            g->filesComputer.clear();
            g->panel = 7;
            g->panelAnim = 0.0f;
            g->panelScroll = 0.0f;
        }
    }

    // ---- what the page lists
    std::vector<LinkComputer> computers;
    if (g->link)
        for (const LinkComputer& c : g->link->computers())
            if (c.online) computers.push_back(c);
    const std::vector<HomeRow> all = homeRows(computers);
    const HomeRow* hero = nullptr;   // the latest one left halfway: the big card
    for (const HomeRow& h : all)
        if (h.at > 0.0 && !h.sound) {
            hero = &h;
            break;
        }
    const double heroAt = hero ? hero->at : -1.0;
    bool mixed = false;   // (the list has a computer's files: each says where it is)
    for (const HomeRow& h : all) mixed |= h.local < 0;

    const float top = barY + 58.0f, bottom = size.y;
    Scroller sc = scroller(g->idleScroll, g->idleDrag, g->idleDragY, g->idleContentH, top, bottom, live);
    // a row slid left: a touch anywhere else closes it
    if (io.MouseClicked[0] && !g->homeSwipe.empty()) {
        if (!inRect(io.MouseClickedPos[0], g->homeSwipeA, g->homeSwipeB)) {
            g->homeSwipe.clear();
            g->homeSwipeX = 0.0f;
        }
    }
    const bool tap = live && sc.tap && !g->homeSliding;
    dl->PushClipRect(ImVec2(0, top), ImVec2(size.x, bottom), true);
    float y = top + 6.0f - g->idleScroll;
    std::string open;          // tapped: opened after the drawing
    const HomeRow* removeIt = nullptr;

    // ---- nothing yet: how files come in (Files, at the top, opens them: no second button for it)
    if (all.empty() && computers.empty()) {
        const float cy = y + 50.0f;   // (under the title: nothing else above it)
        centeredText(dl, ImVec2((L + R) * 0.5f, cy), kGrey, T("Tap Files to open a video."), 16.0f);
        centeredText(dl, ImVec2((L + R) * 0.5f, cy + 24), kGrey, T("Or send one here with AirDrop or Share."), 14.0f);
        y = cy + 70.0f;
    }

    // ---- the film left halfway
    if (hero) {
        const float imgH = std::min(W * 9.0f / 16.0f, std::max(150.0f, (bottom - top) * 0.36f));
        const ImVec2 ca(L, y), cb(R, y + imgH + 4 + 78);
        const bool pressed = io.MouseDown[0] && live && inRect(io.MouseClickedPos[0], ca, cb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14;
        dl->AddRectFilled(ca, cb, pressed ? kCardHi : kCard, 18.0f);
        unsigned tex = 0;
        int tw = 0, th = 0;
        if (hero->local >= 0 ? posterTexture(hero->id, tex, tw, th) : remotePoster(hero->device, hero->file.key, tex, tw, th))
            coverImage(dl, tex, tw, th, ca, ImVec2(R, y + imgH), 18.0f, ImDrawFlags_RoundCornersTop);
        else placeholder(dl, ca, ImVec2(R, y + imgH), 18.0f, hero->name, false, ImDrawFlags_RoundCornersTop);
        computerMark(dl, *hero, ImVec2(R - 6, y + imgH - 8));
        const double len = hero->len;
        progressLine(dl, ImVec2(L, y + imgH), ImVec2(R, y + imgH + 4), len > 0 ? float(heroAt / len) : 0.0f, kTeal, kTrack);
        const float ty = y + imgH + 4;
        const ImVec2 pc(R - 16 - 26, ty + 39);
        dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(L + 16, ty + 12), kTeal, T("Pick up where you left off"));
        const std::string title = niceTitle(hero->name);
        boldText(dl, 19.0f, ImVec2(L + 16, ty + 29), kWhite, fitText(title, 19.0f, pc.x - 30 - (L + 16)).c_str());
        std::string meta = len > 0 ? fmtTime(heroAt) + "  ·  " + TF("{} left", {fmtLength(len - heroAt)})
                                   : TF("Continue: {}", {fmtTime(heroAt)});
        if (!hero->deviceName.empty()) meta += "  ·  " + hero->deviceName;
        else if (mixed) meta += std::string("  ·  ") + (g->isPad ? T("This iPad") : T("This iPhone"));
        dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L + 16, ty + 53), kGrey, fitText(meta, 13.5f, pc.x - 30 - (L + 16)).c_str());
        dl->AddCircleFilled(pc, 26, kTeal, 40);
        playIcon(dl, ImVec2(pc.x + 1, pc.y), 17.0f, kTealInk);
        if (tap && inRect(io.MouseClickedPos[0], ca, cb)) open = hero->id;
        y = cb.y + 16.0f;
    }

    // ---- the user's computers (all paired, on or off): one that is on opens its page; each has
    // its "x" (forget it, asked first); "+ Add" reads another one's code. None yet: one card
    // that says how (the camera reads the code in Tolga Player on the computer).
    if (g->link) {
        const std::vector<LinkComputer> paired = g->link->computers();
        const LinkState ls = g->link->state();
        const LinkLibrary lib = g->link->library();
        y += 6.0f;
        boldText(dl, 21.0f, ImVec2(L, y), kWhite, T("Computers"));
        if (!paired.empty()) {   // "+ Add" at the heading's right end
            const char* add = T("Add");
            const float aw = 14 + 12 + 6 + textW(add, 15.0f) + 14, ah = 32;
            const ImVec2 aa(R - aw, y - 3), ab(R, y - 3 + ah);
            const bool aDown = live && io.MouseDown[0] && inRect(io.MouseClickedPos[0], aa, ab);
            dl->AddRectFilled(aa, ab, aDown ? kCardHi : kTealDeep, ah * 0.5f);
            plusIcon(dl, ImVec2(aa.x + 14 + 6, aa.y + ah * 0.5f), 6.0f, kTeal);
            dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(aa.x + 14 + 12 + 6, aa.y + (ah - 15.0f) * 0.5f - 1), kTeal, add);
            if (tap && inRect(io.MouseClickedPos[0], ImVec2(aa.x - 6, aa.y - 6), ImVec2(ab.x + 6, ab.y + 6))) scanComputerCode();
        }
        y += 40.0f;
        if (paired.empty()) {
            const ImVec2 ra(L, y), rb(R, y + 66);
            const bool pressed = io.MouseDown[0] && live && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14;
            dl->AddRectFilled(ra, rb, pressed ? kCardHi : kCard, 16.0f);
            const ImVec2 ic(L + 14 + 21, y + 33);
            dl->AddRectFilled(ImVec2(ic.x - 21, ic.y - 21), ImVec2(ic.x + 21, ic.y + 21), kTealDeep, 12.0f);
            plusIcon(dl, ic, 8.0f, kTeal);
            const float tx = L + 14 + 42 + 14, tr = R - 34;
            boldText(dl, 16.0f, ImVec2(tx, y + 13), kWhite, fitText(T("Connect to a Computer..."), 16.0f, tr - tx).c_str());
            dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(tx, y + 36), kGrey, fitText(T("Tolga Player on your Mac or PC"), 13.5f, tr - tx).c_str());
            chevron(dl, ImVec2(R - 20, y + 33), 1, 0, kGrey);
            if (tap && inRect(io.MouseClickedPos[0], ra, rb)) scanComputerCode();
            y += 66 + 10;
        }
        for (const LinkComputer& c : paired) {
            const ImVec2 ra(L, y), rb(R, y + 66);
            const ImVec2 xc(R - 28, y + 33), xa(xc.x - 24, ra.y), xb(R, rb.y);   // its "x" (a finger-sized place)
            const bool onX = inRect(io.MouseClickedPos[0], xa, xb);
            const bool pressed = io.MouseDown[0] && live && !onX && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14;
            dl->AddRectFilled(ra, rb, pressed ? kCardHi : kCard, 16.0f);
            const ImVec2 ic(L + 14 + 21, y + 33);
            dl->AddRectFilled(ImVec2(ic.x - 21, ic.y - 21), ImVec2(ic.x + 21, ic.y + 21), c.online ? kTealDeep : kCardHi, 12.0f);
            laptopIcon(dl, ic, c.online ? kTeal : kGrey);
            const float tx = L + 14 + 42 + 14, tr = xc.x - 24;
            boldText(dl, 16.0f, ImVec2(tx, y + 13), c.online ? kWhite : kGrey, fitText(c.name, 16.0f, tr - tx).c_str());
            std::string sub = c.online ? T("Connected") : T("Off");
            if (c.online && g->homeWatch == c.id && ls.ok && lib.ok && lib.hasNow) {
                const double pos = std::min(ls.dur > 0 ? ls.dur : 1e9,
                                            ls.pos + (ls.paused || ls.idle ? 0.0 : double(steadyMs() - ls.atMs) / 1000.0));
                const std::string what = niceTitle(lib.nowTitle.empty() ? lib.now.name : lib.nowTitle);
                sub = TF(ls.paused ? "Paused: {}" : "Playing: {}", {what}) + "  ·  " + fmtTime(pos);
            }
            dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(tx, y + 36), kGrey, fitText(sub, 13.5f, tr - tx).c_str());
            const bool xDown = io.MouseDown[0] && live && onX;
            dl->AddCircleFilled(xc, 15, xDown ? kCardHi : IM_COL32(255, 255, 255, 16), 28);
            dl->AddLine(ImVec2(xc.x - 5, xc.y - 5), ImVec2(xc.x + 5, xc.y + 5), kGrey, 1.8f);
            dl->AddLine(ImVec2(xc.x - 5, xc.y + 5), ImVec2(xc.x + 5, xc.y - 5), kGrey, 1.8f);
            if (tap && onX) {
                askForgetComputer(c.id, c.name, false);
            } else if (tap && inRect(io.MouseClickedPos[0], ra, rb)) {
                if (c.online) {
                    g->linkPage = c.id;
                    g->compScroll = 0.0f;
                    g->compSub = 0;
                    g->folderStack.clear();
                } else {
                    askForgetComputer(c.id, c.name, true);   // (it is off: said so, how to turn it on)
                }
            }
            y += 66 + 10;
        }
        y += 8.0f;
    }

    // ---- the downloads coming (and the ones that failed): the finished ones are in Recent
    {
        std::vector<downloads::Item> coming;
        for (const downloads::Item& d : downloads::items())
            if (d.state != downloads::Item::Done) coming.push_back(d);
        if (!coming.empty()) {
            y += 6.0f;
            boldText(dl, 21.0f, ImVec2(L, y), kWhite, T("Downloads"));
            y += 38;
            for (const downloads::Item& d : coming) {
                const ImVec2 ra(L, y), rb(R, y + 62);
                dl->AddRectFilled(ra, rb, kCard, 14.0f);
                const float tx = L + 16, tr = R - 56;
                dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(tx, y + 11), kWhite, fitText(niceTitle(d.name), 15.5f, tr - tx).c_str());
                std::string meta;
                if (d.state == downloads::Item::Failed) {
                    meta = T(d.error.c_str());
                } else if (d.total > 0) {
                    char pc[16];
                    std::snprintf(pc, sizeof pc, "%d%%", int(100.0 * double(d.bytes) / double(d.total)));
                    meta = std::string(pc) + "  ·  " + fmtSize(d.bytes) + " / " + fmtSize(d.total) + "  ·  " + d.computer;
                } else {
                    meta = std::string(T("Downloading...")) + "  ·  " + d.computer;
                }
                dl->AddText(ImGui::GetFont(), 12.5f, ImVec2(tx, y + 34), d.state == downloads::Item::Failed ? kRed : kGrey,
                            fitText(meta, 12.5f, tr - tx).c_str());
                if (d.state == downloads::Item::Running && d.total > 0)
                    progressLine(dl, ImVec2(tx, y + 54), ImVec2(tr, y + 56.5f), float(double(d.bytes) / double(d.total)), kTeal, kTrack);
                // its "x": stops it (or takes the failed one off)
                const ImVec2 xc(R - 28, y + 31);
                const bool xDown = io.MouseDown[0] && live && inRect(io.MouseClickedPos[0], ImVec2(xc.x - 22, xc.y - 22), ImVec2(xc.x + 22, xc.y + 22));
                dl->AddCircleFilled(xc, 15, xDown ? kCardHi : IM_COL32(255, 255, 255, 16), 28);
                dl->AddLine(ImVec2(xc.x - 5, xc.y - 5), ImVec2(xc.x + 5, xc.y + 5), kGrey, 1.8f);
                dl->AddLine(ImVec2(xc.x - 5, xc.y + 5), ImVec2(xc.x + 5, xc.y - 5), kGrey, 1.8f);
                if (tap && inRect(io.MouseClickedPos[0], ImVec2(xc.x - 22, xc.y - 22), ImVec2(xc.x + 22, xc.y + 22))) downloads::cancel(d.id);
                y += 62 + 10;
            }
            y += 6.0f;
        }
    }

    // ---- the recent files
    std::vector<const HomeRow*> rows;
    for (const HomeRow& h : all)
        if (&h != hero) rows.push_back(&h);
    if (!rows.empty()) {
        y += 6.0f;
        boldText(dl, 21.0f, ImVec2(L, y), kWhite, T("Recent"));
        y += 40.0f;
        constexpr float kRowH = 68.0f, kThumbW = 86.0f, kThumbH = 50.0f;
        for (const HomeRow* r : rows) {
            const ImVec2 ra(L, y), rb(R, y + kRowH);
            // sliding sideways: follows the finger (left only); let go: open (Remove showing) or closed
            if (io.MouseClicked[0] && live && inRect(io.MouseClickedPos[0], ra, rb) && g->homeSwipe != r->id) {
                g->homeMaybe = r->id;
            }
            float slide = g->homeSwipe == r->id ? g->homeSwipeX : 0.0f;
            if (g->homeMaybe == r->id && io.MouseDown[0]) {
                const float dx = io.MousePos.x - io.MouseClickedPos[0].x, dy = io.MousePos.y - io.MouseClickedPos[0].y;
                if (!g->homeSliding && std::fabs(dx) > 10.0f && std::fabs(dx) > std::fabs(dy) * 1.5f) {
                    g->homeSliding = true;
                    g->idleDrag = false;   // (the page doesn't scroll with it)
                }
                if (g->homeSliding) {
                    slide = std::clamp(dx, -110.0f, 0.0f);
                    g->homeSwipe = r->id;
                    g->homeSwipeX = slide;
                }
            }
            if (g->homeSwipe == r->id && !io.MouseDown[0] && g->homeSliding) {
                g->homeSwipeX = g->homeSwipeX < -45.0f ? -92.0f : 0.0f;
                if (g->homeSwipeX == 0.0f) g->homeSwipe.clear();
                slide = g->homeSwipeX;
            }
            if (rb.y > top && ra.y < bottom) {
                if (slide < -1.0f) {   // Remove, under the row
                    const ImVec2 xa(R + slide, ra.y + 6), xb(R, rb.y - 6);
                    dl->AddRectFilled(xa, xb, IM_COL32(235, 64, 52, 255), 12.0f);
                    iconTrash(dl, ImVec2((xa.x + xb.x) * 0.5f, (xa.y + xb.y) * 0.5f), kWhite);
                    if (g->homeSwipe == r->id) {
                        g->homeSwipeA = xa;
                        g->homeSwipeB = xb;
                    }
                    if (tap && slide <= -91.0f && inRect(io.MouseClickedPos[0], xa, xb)) removeIt = r;
                }
                const float ox = slide;
                dl->PushClipRect(ImVec2(L - 2, std::max(ra.y, top)), ImVec2(R + std::min(ox, 0.0f) - 6, std::min(rb.y, bottom)), true);
                const bool pressed = io.MouseDown[0] && live && !g->homeSliding && inRect(io.MouseClickedPos[0], ra, rb) &&
                                     io.MouseDragMaxDistanceSqr[0] < 14 * 14;
                if (pressed) dl->AddRectFilled(ImVec2(L - 8 + ox, ra.y), ImVec2(R + 8 + ox, rb.y), IM_COL32(255, 255, 255, 18), 12.0f);
                const ImVec2 pa(L + ox, y + (kRowH - kThumbH) * 0.5f), pb(pa.x + kThumbW, pa.y + kThumbH);
                const bool sound = r->sound;
                unsigned tex = 0;
                int tw = 0, th = 0;
                if (!sound && (r->local >= 0 ? posterTexture(r->id, tex, tw, th) : remotePoster(r->device, r->file.key, tex, tw, th)))
                    coverImage(dl, tex, tw, th, pa, pb, 9.0f);
                else placeholder(dl, pa, pb, 9.0f, r->name, sound);
                computerMark(dl, *r, ImVec2(pb.x + 2, pb.y + 2));
                const double at = r->at, len = r->len;
                if (at > 0.0 && len > 0.0) {
                    dl->PushClipRect(pa, pb, true);
                    progressLine(dl, ImVec2(pa.x, pb.y - 3.5f), pb, float(at / len), kTeal, IM_COL32(0, 0, 0, 140));
                    dl->PopClipRect();
                }
                const float tx = pb.x + 14, tr = R - 4 + ox;
                dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(tx, y + 15), kWhite, fitText(niceTitle(r->name), 16.5f, tr - tx).c_str());
                std::string meta = at > 0.0 ? (len > 0 ? TF("{} left", {fmtLength(len - at)}) : TF("Continue: {}", {fmtTime(at)}))
                                            : len > 0 ? fmtLength(len) : std::string();
                if (meta.empty()) meta = withoutExtension(r->name) != niceTitle(r->name) ? withoutExtension(r->name) : "";
                // where it is: a computer's (its name), or, when the list has a computer's too, this phone's
                const std::string where = !r->deviceName.empty() ? r->deviceName
                                        : mixed ? std::string(g->isPad ? T("This iPad") : T("This iPhone")) : std::string();
                if (!where.empty()) meta = meta.empty() ? where : meta + "  ·  " + where;
                if (!meta.empty()) dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(tx, y + 38), kGrey, fitText(meta, 13.5f, tr - tx).c_str());
                dl->PopClipRect();
            }
            if (tap && slide == 0.0f && g->homeSwipe.empty() && inRect(io.MouseClickedPos[0], ra, rb)) open = r->id;
            y += kRowH;
        }
    }
    // "Clear Recent": here and on the computers that are on (one list)
    bool clearAll = false;
    if (!all.empty()) {
        const char* label = T("Clear Recent");
        const float lw = textW(label, 15.0f);
        const ImVec2 ca((L + R - lw) * 0.5f - 16, y + 10), cb(ca.x + lw + 32, y + 50);
        const bool pressed = io.MouseDown[0] && live && inRect(io.MouseClickedPos[0], ca, cb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14;
        dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(ca.x + 16, y + 21), pressed ? kWhite : kGrey, label);
        if (tap && g->homeSwipe.empty() && inRect(io.MouseClickedPos[0], ca, cb)) clearAll = true;
        y += 56.0f;
    }
    if (!io.MouseDown[0] && !io.MouseReleased[0]) {
        g->homeSliding = false;
        g->homeMaybe.clear();
    }
    dl->PopClipRect();
    g->idleContentH = y + g->idleScroll - top + 24.0f + (size.y - safe.y - safe.h);

    // ---- what was tapped
    if (clearAll) {
        std::fprintf(stderr, "[home] clearing the recent list (and the computers')\n");
        for (const RecentItem& r : g->recent) forgetPoster(r.path);
        library::clear();
        g->recentRead = false;
        if (g->link) {
            for (const LinkComputer& c : computers) g->link->command(c.id, "clearrecent", "");
            g->link->readRecentsSoon();
        }
    } else if (removeIt) {
        if (removeIt->local >= 0) {
            std::fprintf(stderr, "[home] removing %s\n", removeIt->name.c_str());
            forgetPoster(removeIt->id);
            library::forget(removeIt->id);
            g->recentRead = false;
        } else if (g->link) {   // (one list: the computer takes it off its own)
            std::fprintf(stderr, "[home] removing %s (%s's)\n", removeIt->name.c_str(), removeIt->deviceName.c_str());
            g->link->command(removeIt->device, "forget", removeIt->file.key);
            g->link->readRecentsSoon();
        }
        g->homeSwipe.clear();
        g->homeSwipeX = 0.0f;
    } else if (!open.empty()) {
        for (const HomeRow& h : all)
            if (h.id == open) {
                if (h.local >= 0) {
                    openRecent(g->recent[size_t(h.local)]);
                } else {   // a computer's: streamed from it, from where it was left
                    std::fprintf(stderr, "[home] playing %s from %s\n", h.name.c_str(), h.deviceName.c_str());
                    linkPlayHere(h.device, h.file, now);
                }
                break;
            }
    }

    // ---- the network panel over it: a tap beside it closes it, nothing under it reacts
    if (panelOpen) {
        ImVec2 pa, pb;
        panelRect(size, safe, pa, pb);
        if (io.MouseReleased[0] && io.MouseDragMaxDistanceSqr[0] < 20.0f * 20.0f && !inRect(io.MouseClickedPos[0], pa, pb)) {
            g->panel = 0;
        } else {
            dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 120));
            drawPanel(dl, size, safe, now);
        }
    }
}

// ---------------------------------------------------------------- a computer's folders
// Movies, Music, Downloads (what the computer shares: RemoteServer::setSharedFolders) and the
// folders in them. One stack of open folders (g->folderStack) for the computer's page and for
// Files while a film plays; the shared folders themselves are asked for once per computer.
void folderReset(const std::string& id) {
    if (g->folderFor == id) return;
    g->folderFor = id;
    g->folderStack.clear();
    g->folderRoots.clear();
    g->folderRootsOk = false;
    g->folderAskedAt = 0;
}
// the shared folders (asked for now and then until they come)
const std::vector<LinkFolder::Entry>& sharedFolders(const std::string& id, Uint64 now) {
    folderReset(id);
    const LinkFolder f = g->link->folder();
    if (f.done && f.ok && f.id == id && f.key.empty()) {
        g->folderRoots = f.entries;
        g->folderRootsOk = true;
    }
    if (!g->folderRootsOk && g->folderStack.empty() && (g->folderAskedAt == 0 || now - g->folderAskedAt > 6000)) {
        g->folderAskedAt = now;
        g->link->browse(id, "");
    }
    return g->folderRoots;
}
void folderOpen(const std::string& id, const std::string& key, const std::string& name) {
    folderReset(id);
    g->folderStack.push_back({key, name});
    g->link->browse(id, key);
}
void folderBack(const std::string& id) {
    if (!g->folderStack.empty()) g->folderStack.pop_back();
    if (!g->folderStack.empty()) g->link->browse(id, g->folderStack.back().first);
}
// A file of an open folder tapped: here (streamed, the ones after it of its kind after it: an
// album, the next episodes) or on the computer
void folderPlay(const std::string& id, const LinkFolder& f, size_t index, Uint64 now) {
    const LinkFolder::Entry& e = f.entries[index];
    if (g->linkOnComputer) {
        g->link->command(id, "open", e.key);
        g->folderStack.clear();   // (back to the remote: it plays there now)
        g->compFiles = false;
        g->compScroll = 0.0f;
        return;
    }
    LinkFile file;
    file.key = e.key;
    file.name = e.name;
    linkPlayHere(id, file, now);
    int added = 0;
    for (size_t j = index + 1; j < f.entries.size() && added < 200; ++j) {
        const LinkFolder::Entry& n = f.entries[j];
        if (n.dir || n.kind != e.kind) continue;
        g->player.append(g->link->fileUrl(id, n.key, n.name), withoutExtension(n.name));
        ++added;
    }
    std::fprintf(stderr, "[link] folder: %s here, %d after it\n", e.name.c_str(), added);
}

// ---------------------------------------------------------------- a computer's page
// The computer's picture at a time (asked for while a finger seeks: the pad, the seek bar): the
// nearest one that came, as a texture (g->compThumbTex)
void askCompThumb(const std::string& id, double seconds, Uint64 now) {
    if (std::fabs(seconds - g->compThumbAsked) >= 1.0 && now - g->compThumbAskedAt > 120) {
        g->compThumbAsked = seconds;
        g->compThumbAskedAt = now;
        g->link->askThumbnail(id, seconds);
    }
}
void takeCompThumb() {
    std::string jpeg;
    double at = -1.0;
    uint64_t serial = 0;
    if (!g->link->thumbnail(jpeg, at, serial) || serial == g->compThumbSerial) return;
    g->compThumbSerial = serial;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!decodeImage(reinterpret_cast<const uint8_t*>(jpeg.data()), jpeg.size(), rgba, w, h)) return;
    if (!g->compThumbTex) glGenTextures(1, &g->compThumbTex);
    glBindTexture(GL_TEXTURE_2D, g->compThumbTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    g->compThumbW = w;
    g->compThumbH = h;
    g->compThumbAt = at;
}

// The computer's track names come in its own language ("English (UK) - SDH"); shown as they are.
void drawComputer(ImDrawList* dl, ImVec2 size, const SDL_Rect& safe, Uint64 now) {
    ImGuiIO& io = ImGui::GetIO();
    LinkComputer c;
    for (const LinkComputer& k : g->link->computers())
        if (k.id == g->linkPage) c = k;
    if (c.id.empty()) {   // (forgotten)
        g->linkPage.clear();
        return;
    }
    const std::string id = c.id;
    const LinkState ls = g->link->state();
    const LinkLibrary lib = g->link->library();
    // (sideways the page is wider: its remote has the pad beside the buttons)
    const float maxW = size.x > size.y && safe.w >= 560.0f ? 940.0f : 600.0f;
    const float L = safe.x + std::max(20.0f, (safe.w - maxW) * 0.5f), R = safe.x + safe.w - (L - safe.x);
    const float W = R - L;
    const std::vector<downloads::Item> dls = downloads::items();   // (the download buttons)

    // ---- the top: back, the computer's name and how it is
    const float barY = safe.y + 8.0f;
    const ImVec2 backA(L - 14, barY), backB(L + 30, barY + 48);
    chevron(dl, ImVec2(L + 4, barY + 24), -1, 0, kTeal);
    folderReset(id);
    const bool inFolder = !g->compSub && !g->folderStack.empty();
    // something plays there: the page is its remote; its folders and files are a page of their own
    const bool playingThere = ls.ok && lib.hasNow;
    if (ls.ok && !playingThere) g->compFiles = false;   // (the next film there opens on its remote again)
    const bool filesPage = playingThere && g->compFiles && !g->compSub && !inFolder;
    const char* subPage = g->compSub == 1 ? T("Audio") : g->compSub == 2 ? T("Subtitles")
                        : g->compSub == 3 ? T("Speed") : g->compSub == 4 ? T("Sleep Timer") : g->compSub == 5 ? "OpenSubtitles"
                        : inFolder ? g->folderStack.back().second.c_str() : filesPage ? T("Files") : nullptr;
    // (the remote: its Files at the top right, a small button, so the remote fits on the screen)
    const bool filesButton = playingThere && !subPage;
    boldText(dl, 22.0f, ImVec2(L + 26, barY + (subPage ? 12 : 4)), kWhite,
             fitText(subPage ? std::string(subPage) : c.name, 22.0f, R - L - 30 - (filesButton ? 50 : 0)).c_str());
    if (filesButton) {
        const ImVec2 fc(R - 20, barY + 24), fa(fc.x - 24, fc.y - 24), fb(fc.x + 24, fc.y + 24);
        const bool fDown = io.MouseDown[0] && inRect(io.MouseClickedPos[0], fa, fb);
        dl->AddCircleFilled(fc, 20.0f, fDown ? kCardHi : kCard, 32);
        folderIcon(dl, fc, kTeal);
        if (tapped(fa, fb)) {
            g->compFiles = true;
            g->compScroll = 0.0f;
            return;
        }
    }
    if (!subPage) {
        std::string status = !c.problem.empty() && !ls.ok ? std::string(T(c.problem.c_str()))
                           : !ls.ok ? std::string(T("Connecting..."))
                                    : std::string(T("Connected")) + (c.os.empty() ? "" : "  ·  " + c.os);
        const ImU32 dot = ls.ok ? kTeal : !c.problem.empty() ? kRed : kGrey;
        dl->AddCircleFilled(ImVec2(L + 30, barY + 37), 4.0f, dot, 12);
        dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L + 40, barY + 29), kGrey, fitText(status, 13.5f, R - L - 44).c_str());
    }
    if (tapped(backA, backB)) {
        if (g->compSub == 5) g->compSub = 2;   // (the results: back to the subtitles)
        else if (g->compSub) g->compSub = 0;
        else if (inFolder) folderBack(id);
        else if (filesPage) g->compFiles = false;   // (back to the remote)
        else g->linkPage.clear();
        g->compScroll = 0.0f;
        return;
    }

    const float top = barY + 60.0f, bottom = size.y;
    // a finger on the seek bar or the volume moves it, not the page
    const bool onSlider = g->compGrab != 0;
    if (onSlider) g->compDrag = false;   // (before it moves the page)
    // the remote fits on the screen (the pad takes what is left): the page doesn't move then, so
    // a finger on the pad or beside it can't push it up (it moved a little before)
    if (g->compFits) g->compScroll = 0.0f;
    Scroller sc = scroller(g->compScroll, g->compDrag, g->compDragY, g->compFits ? 0.0f : g->compContentH, top, bottom, !onSlider);
    const bool tap = sc.tap && !onSlider;
    g->compFits = false;   // (said again below by the remote, while it is shown and fits)
    dl->PushClipRect(ImVec2(0, top), ImVec2(size.x, bottom), true);
    float y = top + 6.0f - g->compScroll;

    // ---- what OpenSubtitles found, looked for by the computer for the film it plays (as this
    // app's own list: language and release, how often downloaded, a tick for one made for exactly
    // this file); a tap has the computer download it and show it, then back to the subtitles
    if (g->compSub == 5) {
        const Uint64 nowMs = SDL_GetTicks();
        const bool waiting = g->compSubFindAt && nowMs - g->compSubFindAt < 3000 && !ls.subFindBusy;   // (said back soon)
        if (g->compSubFindAt && !waiting && !ls.subFindBusy) g->compSubFindAt = 0;
        const bool busy = ls.subFindBusy || waiting;
        if (g->compSubPicked && !busy) {   // picked and done: back to the subtitles (it is chosen there)
            std::fprintf(stderr, "[link] subtitle %lld: %s\n", (long long)g->compSubPicked, ls.subFindText.c_str());
            g->compSubPicked = 0;
            g->compSub = 2;
            g->compScroll = 0.0f;
            g->note = ls.subFindText;
            g->noteUntil = nowMs + 3000;
        }
        const std::string head = waiting ? std::string(T("Searching...")) : ls.subFindText;
        if (!head.empty()) {
            dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L + 4, y), kGrey, head.c_str(), nullptr, W - 8);
            y += 26.0f;
        }
        if (busy) g->drawFrames = std::max(g->drawFrames, 2);
        const std::vector<LinkState::SubResult>& rs = waiting ? std::vector<LinkState::SubResult>{} : ls.subResults;
        const float rowH = 54.0f;
        if (!rs.empty()) dl->AddRectFilled(ImVec2(L, y), ImVec2(R, y + rowH * rs.size()), kCard, 16.0f);
        for (size_t i = 0; i < rs.size(); ++i) {
            const LinkState::SubResult& r = rs[i];
            const ImVec2 ra(L, y), rb(R, y + rowH);
            if (io.MouseDown[0] && !g->compDrag && !busy && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14)
                dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 18), 16.0f,
                                  i == 0 ? ImDrawFlags_RoundCornersTop : i + 1 == rs.size() ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone);
            if (i > 0) dl->AddLine(ImVec2(L + 18, y), ImVec2(R, y), kLine, 1.0f);
            std::string lang = r.lang;
            for (char& ch : lang) ch = char(std::toupper(static_cast<unsigned char>(ch)));
            const std::string detail = g->compSubPicked == r.id ? std::string(T("Downloading..."))
                                     : r.done ? std::string(T("Downloaded")) : std::to_string(r.downloads);
            const float dw = ImGui::GetFont()->CalcTextSizeA(14.0f, FLT_MAX, 0.0f, detail.c_str()).x;
            const float right = R - 16 - dw - (r.match ? 30 : 0);
            dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(L + 18, y + 19), kTeal, lang.c_str());
            dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(L + 52, y + 18), kWhite, fitText(r.name, 15.5f, right - L - 60).c_str());
            dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(R - 16 - dw, y + 19), kGrey, detail.c_str());
            if (r.match) checkMark(dl, ImVec2(R - 26 - dw - 14, y + rowH * 0.5f), kTeal);   // (made for exactly this file)
            if (tap && !busy && inRect(io.MouseClickedPos[0], ra, rb)) {
                std::fprintf(stderr, "[link] subdl %lld %s\n", (long long)r.id, r.name.c_str());
                g->link->command(id, "subdl", std::to_string(r.id));
                g->compSubPicked = r.id;
                g->compSubFindAt = nowMs;
            }
            y += rowH;
        }
        y += 20.0f;
    } else if (g->compSub) {   // ---- a list of its sound or subtitle tracks
        // one list to pick from: its sound, its subtitles, its speed, its sleep timer
        const bool audio = g->compSub == 1;
        std::vector<std::pair<int64_t, std::string>> items;   // id, name (-1: Off)
        int64_t chosen = audio ? 0 : -1;
        static const double kSpeeds[] = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0};
        const char* command = audio ? "audio" : "sub";
        if (g->compSub == 3) {   // (the speeds of the computer's own remote page)
            command = "speed";
            for (int i = 0; i < 6; ++i) {
                char t[16];
                std::snprintf(t, sizeof t, "%gx", kSpeeds[i]);
                items.push_back({i, t});
                if (std::fabs(ls.speed - kSpeeds[i]) < 0.001) chosen = i;
            }
        } else if (g->compSub == 4) {
            command = "sleep";
            for (size_t i = 0; i < ls.sleepChoices.size(); ++i) items.push_back({int64_t(i), sleepChoiceText(ls, i)});
            chosen = ls.sleep;
        } else {
            if (!audio) items.push_back({-1, T("Off")});
            for (const LinkTrack& t : audio ? ls.audio : ls.subs) {
                items.push_back({t.id, t.name});
                if (t.selected) chosen = t.id;
            }
        }
        const float rowH = 54.0f;
        const ImVec2 ca(L, y), cb(R, y + rowH * items.size());
        dl->AddRectFilled(ca, cb, kCard, 16.0f);
        for (size_t i = 0; i < items.size(); ++i) {
            const ImVec2 ra(L, y), rb(R, y + rowH);
            if (io.MouseDown[0] && !g->compDrag && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14)
                dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 18), 16.0f,
                                  i == 0 ? ImDrawFlags_RoundCornersTop : i + 1 == items.size() ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone);
            if (i > 0) dl->AddLine(ImVec2(L + 18, y), ImVec2(R, y), kLine, 1.0f);
            const bool on = items[i].first == chosen;
            dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(L + 18, y + 17), kWhite, fitText(items[i].second, 16.5f, W - 70).c_str());
            if (on) checkMark(dl, ImVec2(R - 26, y + rowH * 0.5f), kTeal);
            if (tap && inRect(io.MouseClickedPos[0], ra, rb)) {
                std::string v = std::to_string(items[i].first);
                if (g->compSub == 3) {
                    char t[16];
                    std::snprintf(t, sizeof t, "%g", kSpeeds[items[i].first]);
                    v = t;
                }
                std::fprintf(stderr, "[link] %s %s\n", command, v.c_str());
                g->link->command(id, command, v);
                g->compSub = 0;
                g->compScroll = 0.0f;
            }
            y += rowH;
        }
        y += 20.0f;
        // the subtitles' delay on the computer: a ruler, as in this app's own Subtitles panel (a
        // drag moves it a step, a flick glides, a tap on a mark goes there, a tap on the value back
        // to zero). Each step goes to the computer (at most ten a second); the value set here shows
        // till the computer's state says it back.
        // "Search Online...": the computer looks on OpenSubtitles (by its file's hash and name, in
        // the languages set there); what it finds opens as a list here (page 5)
        if (g->compSub == 2 && ls.hasSubFind) {
            const float rowH = 54.0f;
            const ImVec2 ra(L, y), rb(R, y + rowH);
            const bool down = io.MouseDown[0] && !g->compDrag && g->compGrab == 0 && inRect(io.MouseClickedPos[0], ra, rb) &&
                              io.MouseDragMaxDistanceSqr[0] < 14 * 14;
            dl->AddRectFilled(ra, rb, down ? kCardHi : kCard, 16.0f);
            dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(L + 18, y + 17), kWhite, fitText(T("Search Online..."), 16.5f, W - 70).c_str());
            chevron(dl, ImVec2(R - 22, y + rowH * 0.5f), 1, 0, kGrey);
            if (tap && inRect(io.MouseClickedPos[0], ra, rb)) {
                std::fprintf(stderr, "[link] subsearch\n");
                g->link->command(id, "subsearch", "");
                g->compSubFindAt = SDL_GetTicks();
                g->compSubPicked = 0;
                g->compSub = 5;
                g->compScroll = 0.0f;
            }
            y += rowH + 20.0f;
        }
        // how they look on the computer: size, color, outline or a box, how high (as its own
        // Subtitles panel has them); a tap sends all four, shown here till the computer says it back
        if (g->compSub == 2 && ls.hasSubStyle) {
            const Uint64 nowMs = SDL_GetTicks();
            if (g->compStyleAt && nowMs - g->compStyleAt > 2500) g->compStyleAt = 0;
            int* style = g->compStyleAt ? g->compStyle : const_cast<int*>(ls.subStyle);
            static const char* const kSizes[] = {"80%", "100%", "125%", "150%"};
            static const char* const kColors[] = {"White", "Yellow"};
            static const char* const kBacks[] = {"Outline", "Box"};
            static const char* const kPlaces[] = {"Bottom", "Higher"};
            struct Row { const char* title; const char* const* labels; int count; bool translate; };
            const Row rows[4] = {{"Size", kSizes, 4, false}, {"Color", kColors, 2, true},
                                 {"Background", kBacks, 2, true}, {"Position", kPlaces, 2, true}};
            dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(L, y + 8), kWhite, T("Style"));
            y += 36.0f;
            const float rowH = 74.0f;
            dl->AddRectFilled(ImVec2(L, y), ImVec2(R, y + rowH * 4 + 8), kCard, 16.0f);
            y += 8.0f;
            int changed = -1, value = 0;
            for (int r = 0; r < 4; ++r) {
                dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L + 16, y + 6), kGrey, T(rows[r].title));
                const ImVec2 sa(L + 12, y + 28), sb(R - 12, y + 66);
                dl->AddRectFilled(sa, sb, kCardHi, 10.0f);
                const float segW = (sb.x - sa.x - 6) / float(rows[r].count);
                for (int i = 0; i < rows[r].count; ++i) {
                    const ImVec2 oa(sa.x + 3 + segW * i, sa.y + 3), ob(oa.x + segW, sb.y - 3);
                    const bool on = style[r] == i;
                    if (on) dl->AddRectFilled(oa, ob, IM_COL32(72, 72, 80, 255), 8.0f);
                    const char* label = rows[r].translate ? T(rows[r].labels[i]) : rows[r].labels[i];
                    centeredText(dl, ImVec2((oa.x + ob.x) * 0.5f, (oa.y + ob.y) * 0.5f), on ? kWhite : kGrey, label, 14.5f);
                    if (tap && !on && inRect(io.MouseClickedPos[0], oa, ob)) {
                        changed = r;
                        value = i;
                    }
                }
                y += rowH;
            }
            if (changed >= 0) {
                if (style != g->compStyle) std::copy(ls.subStyle, ls.subStyle + 4, g->compStyle);
                g->compStyle[changed] = value;
                g->compStyleAt = nowMs;
                char v[32];
                std::snprintf(v, sizeof v, "%d,%d,%d,%d", g->compStyle[0], g->compStyle[1], g->compStyle[2], g->compStyle[3]);
                std::fprintf(stderr, "[link] substyle %s\n", v);
                g->link->command(id, "substyle", v);
                hapticTick();
            }
            if (g->compStyleAt) g->drawFrames = std::max(g->drawFrames, 2);
            y += 28.0f;
        }
        if (g->compSub == 2 && ls.hasSubDelay) {
            constexpr float kGap = 9.0f;
            constexpr double kStep = 0.1, kLo = -30.0, kHi = 30.0;
            const Uint64 nowMs = SDL_GetTicks();
            double v = ls.subDelay;
            if (g->compDelayAt && (nowMs - g->compDelayAt < 2000 || g->compGrab == 4 || g->rulerId == 4)) v = g->compDelay;
            else g->compDelayAt = 0;
            auto setDelay = [&](double nv) {
                nv = std::clamp(std::round(nv / kStep) * kStep, kLo, kHi);
                if (std::fabs(nv - v) < kStep * 0.5) return;
                v = g->compDelay = nv;
                g->compDelayAt = nowMs;
                g->compDelayDirty = true;
                hapticTick();
            };
            const std::string shown = secs(v);
            dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(L, y + 8), kWhite, T("Delay"));
            const float vw = ImGui::GetFont()->CalcTextSizeA(15.0f, FLT_MAX, 0.0f, shown.c_str()).x;
            const ImVec2 va(R - vw - 10, y + 2), vb(R + 4, y + 30);
            const bool atZero = std::fabs(v) < kStep * 0.5;
            if (!atZero) dl->AddRectFilled(va, vb, IM_COL32(255, 255, 255, 22), 9.0f);
            dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(R - vw - 3, y + 8), atZero ? kMuted : kWhite, shown.c_str());
            if (tap && !atZero && inRect(io.MouseClickedPos[0], ImVec2(va.x - 8, va.y - 6), ImVec2(vb.x + 8, vb.y + 6))) {
                g->rulerId = 0;
                setDelay(0.0);
            }
            const float sy = y + 36.0f, sh = 46.0f, cx = (L + R) * 0.5f, half = (R - L) * 0.5f;
            const double loS = std::ceil(kLo / kStep - 1e-9), hiS = std::floor(kHi / kStep + 1e-9);
            const double steps = std::round(v / kStep);
            if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], ImVec2(L - 6, sy), ImVec2(R + 6, sy + sh))) {
                g->compGrab = 4;   // (the ruler, not the page)
                g->rulerId = 4;
                g->rulerPos = steps;
                g->rulerLastX = io.MousePos.x;
                g->rulerVel = 0.0;
            }
            if (g->compGrab == 4) {
                if (io.MouseDown[0]) {
                    const float dx = io.MousePos.x - g->rulerLastX;
                    g->rulerLastX = io.MousePos.x;
                    const double moved = -double(dx) / kGap;
                    g->rulerPos = std::clamp(g->rulerPos + moved, loS, hiS);
                    if (io.DeltaTime > 0.0f) g->rulerVel = g->rulerVel * 0.6 + (moved / io.DeltaTime) * 0.4;
                } else {   // let go: a tap goes to its mark; a flick glides on
                    g->compGrab = 0;
                    if (io.MouseDragMaxDistanceSqr[0] < 10 * 10) {
                        g->rulerId = 0;
                        setDelay((steps + std::round((io.MouseClickedPos[0].x - cx) / kGap)) * kStep);
                    }
                }
            } else if (g->rulerId == 4) {
                if (std::fabs(g->rulerVel) > 3.0) {
                    g->rulerPos = std::clamp(g->rulerPos + g->rulerVel * io.DeltaTime, loS, hiS);
                    g->rulerVel *= std::pow(0.04, double(io.DeltaTime));   // (about 1 s to stop)
                    if (g->rulerPos <= loS || g->rulerPos >= hiS) g->rulerVel = 0.0;
                    g->drawFrames = std::max(g->drawFrames, 2);
                } else {
                    g->rulerId = 0;
                }
            }
            if (g->rulerId == 4 && std::round(g->rulerPos) != steps) setDelay(std::round(g->rulerPos) * kStep);
            if (g->compDelayDirty && (nowMs - g->compDelaySentAt >= 100 || (g->rulerId != 4 && g->compGrab != 4))) {
                char t[24];
                std::snprintf(t, sizeof t, "%.2f", g->compDelay);
                std::fprintf(stderr, "[link] subdelay %s\n", t);
                g->link->command(id, "subdelay", t);
                g->compDelaySentAt = nowMs;
                g->compDelayDirty = false;
            }
            if (g->compDelayDirty || g->compDelayAt) g->drawFrames = std::max(g->drawFrames, 2);
            // the marks, sliding smoothly (between steps while a finger has it)
            const double at = g->rulerId == 4 ? g->rulerPos : std::round(v / kStep);
            const int first = int(std::floor(at - half / kGap)) - 1, last = int(std::ceil(at + half / kGap)) + 1;
            for (int k = std::max(first, int(loS)); k <= std::min(last, int(hiS)); ++k) {
                const float x = cx + float(k - at) * kGap;
                if (x < L - 2 || x > R + 2) continue;
                const float d = std::fabs(x - cx) / half;
                const int alpha = int(255 * std::clamp(1.0f - d * d, 0.0f, 1.0f));
                const bool big = k % 10 == 0;
                const float th = big ? 18.0f : 9.0f;
                dl->AddLine(ImVec2(x, sy + 6), ImVec2(x, sy + 6 + th), IM_COL32(255, 255, 255, big ? alpha : alpha / 2), big ? 1.6f : 1.0f);
                if (big) {
                    char num[24];
                    const double val = k * kStep;
                    std::snprintf(num, sizeof num, "%gs", std::fabs(val) < 1e-9 ? 0.0 : val);
                    centeredText(dl, ImVec2(x, sy + 36), IM_COL32(255, 255, 255, alpha * 3 / 5), num, 11.0f);
                }
            }
            dl->AddLine(ImVec2(cx, sy + 1), ImVec2(cx, sy + 30), kAccent, 2.5f);
            dl->AddTriangleFilled(ImVec2(cx - 5, sy), ImVec2(cx + 5, sy), ImVec2(cx, sy + 6), kAccent);
            y += 36.0f + sh + 20.0f;
        }
    } else if (inFolder) {
        // ---- a folder: its folders, then its videos and songs
        const LinkFolder f = g->link->folder();
        const bool here = f.id == id && f.key == g->folderStack.back().first && f.done;
        // where a tap plays them
        {
            const char* opts[2] = {g->isPad ? T("This iPad") : T("This iPhone"), T("The Computer")};
            const float segW = std::max(textW(opts[0], 13.5f), textW(opts[1], 13.5f)) + 24.0f;
            const ImVec2 sa(R - segW * 2 - 6, y), sb(R, y + 34);
            dl->AddRectFilled(sa, sb, kCardHi, 10.0f);
            for (int i = 0; i < 2; ++i) {
                const ImVec2 oa(sa.x + 3 + segW * i, sa.y + 3), ob(oa.x + segW, sb.y - 3);
                const bool on = (i == 1) == g->linkOnComputer;
                if (on) dl->AddRectFilled(oa, ob, IM_COL32(72, 72, 80, 255), 8.0f);
                centeredText(dl, ImVec2((oa.x + ob.x) * 0.5f, (oa.y + ob.y) * 0.5f), on ? kWhite : kGrey, opts[i], 13.5f);
                if (tap && inRect(io.MouseClickedPos[0], oa, ob)) g->linkOnComputer = i == 1;
            }
            dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L, y + 9), kGrey, T("Play On"));
            y += 34 + 14;
        }
        if (!here) {
            dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(L, y + 8), kGrey, T("Loading..."));
            y += 40;
        } else if (!f.ok) {
            dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(L, y + 8), kGrey, T("This folder can't be read."));
            y += 40;
        } else if (f.entries.empty()) {
            dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(L, y + 8), kGrey, T("No videos or music here."));
            y += 40;
        }
        int openIndex = -1;
        for (size_t i = 0; here && f.ok && i < f.entries.size(); ++i) {
            const LinkFolder::Entry& e = f.entries[i];
            const float rowH = e.dir ? 56.0f : 64.0f;
            const ImVec2 ra(L, y), rb(R, y + rowH);
            if (rb.y > top && ra.y < bottom) {
                if (io.MouseDown[0] && !g->compDrag && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14)
                    dl->AddRectFilled(ImVec2(L - 8, ra.y), ImVec2(R + 8, rb.y), IM_COL32(255, 255, 255, 18), 12.0f);
                if (e.dir) {
                    const ImVec2 ic(L + 20, y + rowH * 0.5f);
                    dl->AddRectFilled(ImVec2(ic.x - 20, ic.y - 18), ImVec2(ic.x + 20, ic.y + 18), kTealDeep, 10.0f);
                    folderIcon(dl, ic, kTeal);
                    dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(L + 54, y + 18), kWhite, fitText(e.name, 16.5f, W - 90).c_str());
                    chevron(dl, ImVec2(R - 14, y + rowH * 0.5f), 1, 0, kGrey);
                } else {
                    const ImVec2 pa(L, y + 7), pb(L + 86, y + 57);
                    unsigned tex = 0;
                    int tw = 0, th = 0;
                    if (e.kind != 2 && remotePoster(id, e.key, tex, tw, th)) coverImage(dl, tex, tw, th, pa, pb, 9.0f);
                    else placeholder(dl, pa, pb, 9.0f, e.name, e.kind == 2);
                    const float tx = pb.x + 14, tr = R - 44;
                    dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(tx, y + 13), kWhite, fitText(niceTitle(e.name), 16.5f, tr - tx).c_str());
                    dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(tx, y + 36), kGrey, fitText(e.name, 13.0f, tr - tx).c_str());
                }
            }
            // (a file: its download button at the right end, not a tap on the row)
            if (!e.dir) {
                const ImVec2 dc(R - 18, y + rowH * 0.5f), da(dc.x - 24, ra.y), db(R + 8, rb.y);
                const downloads::Item* d = downloads::find(dls, id + ":" + e.key);
                if (rb.y > top && ra.y < bottom)
                    downloadMark(dl, dc, d, io.MouseDown[0] && !g->compDrag && inRect(io.MouseClickedPos[0], da, db));
                if (tap && inRect(io.MouseClickedPos[0], da, db)) {
                    downloadTapped(id, c.name, e.key, e.name, -1.0, -1.0, d, now);
                    y += rowH;
                    continue;
                }
            }
            if (tap && inRect(io.MouseClickedPos[0], ra, rb)) openIndex = int(i);
            y += rowH;
        }
        if (openIndex >= 0) {
            const LinkFolder::Entry e = f.entries[size_t(openIndex)];
            if (e.dir) {
                folderOpen(id, e.key, e.name);
                g->compScroll = 0.0f;
            } else {
                folderPlay(id, f, size_t(openIndex), now);
            }
        }
        y += 20.0f;
    } else {
        // ---- what plays there: a small remote (the page is that alone; Files under it)
        if (filesPage) {
            // (its folders and files below: the remote is a tap on back away)
        } else if (ls.ok && lib.hasNow) {
            const double pos = std::min(ls.dur > 0 ? ls.dur : 1e9,
                                        ls.pos + (ls.paused || ls.idle ? 0.0 : double(steadyMs() - ls.atMs) / 1000.0));
            const bool tv = !lib.nowTv.empty();
            // upright: one column (the pad, the bar, the buttons, the volume, the tracks, then
            // "Continue" under the card). Sideways: the screen's height is the card's, the pad on
            // the left, all the rest beside it on the right.
            const bool wide = size.x > size.y && safe.w >= 560.0f;
            const float cL = wide ? safe.x + std::max(20.0f, (safe.w - 940.0f) * 0.5f) : L;
            const float cR = wide ? safe.x + safe.w - (cL - safe.x) : R;
            const std::string ownKey = lib.now.key.empty() ? ownKeyOf(lib.now.url) : std::string();
            const bool canContinue = !lib.now.key.empty() || !ownKey.empty();
            // its lines: sound and subtitles (when there is a choice), speed (not on a TV), sleep timer
            const bool hasSpeed = !tv && !ls.speedText.empty(), hasSleep = !ls.sleepChoices.empty();
            // Subtitles: also with none in the film, when the computer can look for some online
            // (a phone's own film played there has none in it, often)
            const bool hasSubs = !ls.subs.empty() || ls.hasSubFind;
            // its file's name under the title, small (the episode, the release, as it is there)
            const bool fileLine = !lib.now.name.empty();
            const float fileH = fileLine ? 18.0f : 0.0f;
            const int nLines = int(ls.audio.size() > 1) + int(hasSubs) + int(hasSpeed) + int(hasSleep);
            const float lineH = wide ? 46.0f : 54.0f;
            float padH, cardH;
            if (wide) {
                cardH = std::clamp(bottom - y - 14.0f, 290.0f, 520.0f);   // (an iPad: not the whole screen)
                if (bottom - y - 14.0f >= 290.0f && !subPage) g->compFits = true;
                padH = cardH - 84.0f - fileH - (canContinue ? 58.0f : 0.0f);   // ("Continue" under it)
            } else {   // (most of an upright screen's room)
                // (the pad has the 10 s buttons' room too: they are at its sides now)
                // the pad takes what the rest leaves: the whole remote on the screen, no scrolling
                // (a small phone: the pad smaller, down to 150 pt; only below that it scrolls)
                const float rowsH = float(nLines <= 3 ? 1 : 2) * 52.0f;   // (the tracks: up to three in a row, four two by two)
                const float rest = 18 + 18 + 30 + fileH + 14 + 46 + 80 + (tv ? 0 : 40) + 8 + rowsH;
                const float footH = canContinue ? 54.0f + 16.0f : 0.0f;
                const float inset = size.y - float(safe.y + safe.h);
                const float room = bottom - inset - y - rest - footH - 12.0f;
                padH = std::clamp(room, 150.0f, 340.0f);
                cardH = rest + padH;
                if (room >= 150.0f && !subPage) g->compFits = true;
            }
            const float colR = wide ? cL + (cR - cL) * 0.55f : cR;   // the pad's column ends here
            const ImVec2 ca(cL, y), cb(cR, y + cardH);
            dl->AddRectFilled(ca, cb, kCard, 20.0f);
            float cy = y + 18;
            dl->AddText(ImGui::GetFont(), 13.0f, ImVec2(cL + 18, cy), kTeal,
                        tv ? TF("Playing on {}", {lib.nowTv}).c_str() : T("Playing on the computer"));
            cy += 18;
            // (a show's episode as its file's name says it: "Breaking Bad · S01E05"; the title
            // there may be the show's alone)
            const CleanTitle fileTitle = cleanTitle(lib.now.name);
            std::string title;
            if (fileTitle.season > 0 && fileTitle.episode > 0) {
                char se[24];
                std::snprintf(se, sizeof se, "S%02dE%02d", fileTitle.season, fileTitle.episode);
                title = fileTitle.title + " · " + se;
            } else {
                title = niceTitle(lib.nowTitle.empty() ? lib.now.name : lib.nowTitle);
            }
            boldText(dl, 20.0f, ImVec2(cL + 18, cy + 2), kWhite, fitText(title, 20.0f, colR - cL - 36).c_str());
            cy += 30;
            if (fileLine) {   // (the whole name, its middle left out when it is long)
                std::string name = lib.now.name;
                const float maxW = colR - cL - 36;
                if (textW(name.c_str(), 12.5f) > maxW) {
                    std::string head = name, tail = name;
                    size_t keep = name.size() / 2;
                    while (keep > 4) {
                        head = name.substr(0, keep);
                        tail = name.substr(name.size() - keep);
                        while (!head.empty() && (static_cast<unsigned char>(head.back()) & 0xC0) == 0x80) head.pop_back();
                        while (!tail.empty() && (static_cast<unsigned char>(tail.front()) & 0xC0) == 0x80) tail.erase(0, 1);
                        if (textW((head + "..." + tail).c_str(), 12.5f) <= maxW) break;
                        --keep;
                    }
                    name = head + "..." + tail;
                }
                dl->AddText(ImGui::GetFont(), 12.5f, ImVec2(cL + 18, cy - 2), kGrey, name.c_str());
                cy += fileH;
            }
            // ---- the touch pad (as the TV's remote has it): a tap plays or pauses, sideways
            // seeks (the computer's picture there over it), up and down is the volume
            {
                const ImVec2 pA(cL + 12, cy + 4), pB(colR - (wide ? 4 : 12), cy + 4 + padH);
                const float padW = pB.x - pA.x;
                if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], pA, pB)) {
                    g->padHintUntil = 0;   // (the first time's words: gone at a touch)
                    g->compGrab = 3;
                    g->compPadTouch = 1;
                    g->compPadStartPos = pos;
                    g->compPadStartVol = now - g->compVolumeAt < 2500 ? g->compVolume : ls.volume;
                }
                if (g->compGrab == 3) {
                    const ImVec2 cur = io.MousePos.x > -FLT_MAX * 0.5f ? io.MousePos : io.MouseClickedPos[0];
                    const float dx = cur.x - io.MouseClickedPos[0].x, dy = cur.y - io.MouseClickedPos[0].y;
                    if (g->compPadTouch == 1 && dx * dx + dy * dy > 14.0f * 14.0f)
                        g->compPadTouch = std::fabs(dx) > std::fabs(dy) || tv ? 2 : 3;
                    if (g->compPadTouch == 2) {
                        // a short move is a few seconds, the whole pad about 11 minutes
                        const double x = std::clamp(double(dx / padW), -1.0, 1.0);
                        g->compPadTo = std::clamp(g->compPadStartPos + 600.0 * x * std::fabs(x) + 60.0 * x, 0.0, ls.dur > 0 ? ls.dur : 1e9);
                        askCompThumb(id, g->compPadTo, now);
                    } else if (g->compPadTouch == 3) {
                        const int vol = int(std::lround(std::clamp(g->compPadStartVol - dy / padH * 120.0f, 0.0f, 100.0f)));
                        if (vol != g->compVolume || !io.MouseDown[0]) {
                            g->compVolume = vol;
                            if (now - g->compVolumeAt > 200 || !io.MouseDown[0]) {
                                g->compVolumeAt = now;
                                g->link->command(id, "volume", std::to_string(vol));
                            }
                        }
                        g->compVolumeAt = std::max(g->compVolumeAt, now - 2000);   // (shown as moved until the computer has it)
                    }
                    if (!io.MouseDown[0]) {
                        if (g->compPadTouch == 1) {
                            // a tap: its left third back 10 s, its right third on 10 s, the
                            // middle plays or pauses (no buttons for these under it)
                            const float at = (io.MouseClickedPos[0].x - pA.x) / padW;
                            const int kind = at < 1.0f / 3.0f ? 2 : at > 2.0f / 3.0f ? 3 : 1;
                            if (kind == 1) {
                                std::fprintf(stderr, "[link] pad tap: %s\n", ls.paused ? "play" : "pause");
                                g->link->command(id, "toggle", "");
                                g->padFlashSecs = ls.paused ? 1 : 0;   // (1: it plays now, 0: paused)
                            } else {
                                std::fprintf(stderr, "[link] pad tap: %s 10 s\n", kind == 2 ? "back" : "on");
                                g->link->command(id, "seek", kind == 2 ? "-10" : "10");
                                // (taps in a row on one side: the seconds add up on the pad)
                                g->padFlashSecs = g->padFlashKind == kind && now - g->padFlashAt < 1200 ? g->padFlashSecs + 10 : 10;
                            }
                            g->padFlashKind = kind;
                            g->padFlashAt = now;
                            hapticTick();
                        } else if (g->compPadTouch == 2) {
                            char v[32];
                            std::snprintf(v, sizeof v, "%.1f", g->compPadTo);
                            std::fprintf(stderr, "[link] pad seek %.1f -> %.1f s\n", g->compPadStartPos, g->compPadTo);
                            g->link->command(id, "seekto", v);
                        } else if (g->compPadTouch == 3) {
                            g->link->command(id, "volume", std::to_string(g->compVolume));
                            g->compVolumeAt = now;
                        }
                        g->compPadTouch = 0;
                        g->compGrab = 0;
                    }
                }
                // a finger seeking, here or on the seek bar: the computer's picture there, in the pad
                const bool barSeek = g->compGrab == 1 && io.MouseDown[0] && ls.dur > 0;
                const int touch = g->compGrab == 3 ? g->compPadTouch : barSeek ? 2 : 0;
                const double seekTo = barSeek ? g->compSeekTo : g->compPadTo, seekFrom = barSeek ? pos : g->compPadStartPos;
                if (touch == 2) g->drawFrames = std::max(g->drawFrames, 2);   // (the picture comes a moment later)
                dl->AddRectFilled(pA, pB, IM_COL32(255, 255, 255, touch ? 24 : 10), 18.0f);
                dl->AddRect(pA, pB, IM_COL32(255, 255, 255, 34), 18.0f, 0, 1.0f);
                const ImVec2 pm((pA.x + pB.x) * 0.5f, (pA.y + pB.y) * 0.5f);
                const ImU32 hint = IM_COL32(255, 255, 255, 70);
                if (touch == 2) {
                    const double off = seekTo - seekFrom;
                    const std::string jump = (off < 0 ? "-" : "+") + fmtTime(std::fabs(off));
                    // the computer's picture there (the nearest one that came)
                    takeCompThumb();
                    if (g->compThumbTex && padH > 150.0f && std::fabs(g->compThumbAt - seekTo) < 30.0) {
                        const float dh = std::min(padH - 70.0f, 150.0f), dw = std::min(padW - 40.0f, dh * float(g->compThumbW) / float(std::max(1, g->compThumbH)));
                        const float dh2 = dw * float(g->compThumbH) / float(std::max(1, g->compThumbW));
                        const ImVec2 ia(pm.x - dw * 0.5f, pm.y - dh2 * 0.5f + 8.0f), ib(pm.x + dw * 0.5f, ia.y + dh2);
                        dl->AddImageRounded(ImTextureRef((ImTextureID)(intptr_t)g->compThumbTex), ia, ib, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 10.0f);
                        centeredText(dl, ImVec2(pm.x, ia.y - 18.0f), kWhite, jump.c_str(), 24.0f);
                        centeredText(dl, ImVec2(pm.x, ib.y + 13.0f), kGrey, fmtTime(seekTo).c_str(), 14.0f);
                    } else {
                        centeredText(dl, ImVec2(pm.x, pm.y - 12.0f), kWhite, jump.c_str(), 34.0f);
                        centeredText(dl, ImVec2(pm.x, pm.y + 22.0f), kGrey, fmtTime(seekTo).c_str(), 16.0f);
                    }
                } else if (touch == 3) {
                    const float bw = std::min(220.0f, padW - 60.0f);
                    speakerIcon(dl, ImVec2(pm.x - bw * 0.5f - 4.0f, pm.y + 18.0f), kWhite, 2);
                    const ImVec2 ta(pm.x - bw * 0.5f + 14.0f, pm.y + 15.0f), tb(pm.x + bw * 0.5f, pm.y + 21.0f);
                    dl->AddRectFilled(ta, tb, IM_COL32(255, 255, 255, 60), 3.0f);
                    dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * g->compVolume / 100.0f, tb.y), kWhite, 3.0f);
                    centeredText(dl, ImVec2(pm.x, pm.y - 16.0f), kWhite, std::to_string(g->compVolume).c_str(), 34.0f);
                } else {
                    // what the pad does, faintly: its sides, set off by thin dashed lines, 10 s back
                    // and on (a tap there); in the middle only the volume (up and down). No play or
                    // pause mark there: the one button for that is under the bar.
                    const float third = padW / 3.0f;
                    for (int k = 1; k <= 2; ++k) {
                        const float lx = pA.x + third * k;
                        for (float ly = pA.y + 14.0f; ly < pB.y - 14.0f; ly += 9.0f)
                            dl->AddLine(ImVec2(lx, ly), ImVec2(lx, std::min(ly + 4.0f, pB.y - 14.0f)), IM_COL32(255, 255, 255, 30), 1.0f);
                    }
                    const bool flashing = g->padFlashKind && now - g->padFlashAt < 700;
                    if (flashing) g->drawFrames = std::max(g->drawFrames, 2);
                    const int fade = flashing ? int(255 * (1.0f - float(now - g->padFlashAt) / 700.0f)) : 0;
                    for (int side = 0; side < 2; ++side) {   // back, on
                        const float sx = side == 0 ? pA.x + third * 0.5f : pB.x - third * 0.5f;
                        const bool lit = flashing && g->padFlashKind == (side == 0 ? 2 : 3);
                        if (lit) {   // (the side tapped lights up, with the seconds so far)
                            const ImVec2 ga(side == 0 ? pA.x : pB.x - third, pA.y), gb(side == 0 ? pA.x + third : pB.x, pB.y);
                            dl->AddRectFilled(ga, gb, IM_COL32(255, 255, 255, fade / 8), 18.0f,
                                              side == 0 ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersRight);
                            const std::string t = (side == 0 ? "-" : "+") + std::to_string(g->padFlashSecs);
                            centeredText(dl, ImVec2(sx, pm.y), IM_COL32(255, 255, 255, std::max(fade, 90)), t.c_str(), 26.0f);
                        } else {
                            tenIcon(dl, ImVec2(sx, pm.y), 19.0f, IM_COL32(255, 255, 255, 150), side == 1);
                        }
                    }
                    if (flashing && g->padFlashKind == 1) {   // (what the tap did: plays, or paused)
                        const ImU32 ink = IM_COL32(255, 255, 255, std::max(fade, 70));
                        if (g->padFlashSecs == 1) playIcon(dl, ImVec2(pm.x + 2, pm.y), 28.0f, ink);
                        else pauseIcon(dl, pm, 26.0f, ink);
                    }
                    if (padH > 150.0f && !tv) {
                        speakerIcon(dl, ImVec2(pm.x - 1.0f, pA.y + 26.0f), hint, 2);
                        chevron(dl, ImVec2(pm.x, pA.y + 46.0f), 0, -1, hint);
                        chevron(dl, ImVec2(pm.x, pB.y - 22.0f), 0, 1, hint);
                    }
                    // the first time: what it does, in words, a few seconds (a touch ends it)
                    if (!g->padHintChecked) {
                        g->padHintChecked = true;
                        const std::string seen = g->configDir + "remote-hint-seen";
                        if (!std::ifstream(seen)) {
                            g->padHintUntil = now + 6000;
                            std::ofstream(seen) << "1\n";
                            std::fprintf(stderr, "[link] the remote's pad: its hint shown (once)\n");
                        }
                    }
                    if (g->padHintUntil && now < g->padHintUntil) {
                        const float a = std::min(1.0f, float(g->padHintUntil - now) / 600.0f);
                        dl->AddRectFilled(ImVec2(pA.x + 1, pA.y + 1), ImVec2(pB.x - 1, pB.y - 1), IM_COL32(20, 20, 24, int(225 * a)), 17.0f);
                        centeredText(dl, ImVec2(pm.x, pm.y - 12.0f), IM_COL32(255, 255, 255, int(235 * a)), T("Tap the sides: 10 seconds"), 15.5f);
                        centeredText(dl, ImVec2(pm.x, pm.y + 14.0f), IM_COL32(255, 255, 255, int(170 * a)),
                                     tv ? T("Swipe sideways to seek") : T("Swipe: seek and volume"), 14.0f);
                        g->drawFrames = std::max(g->drawFrames, 2);
                    } else {
                        g->padHintUntil = 0;
                    }
                }
                cy += padH + 14;
            }
            // the rest: under the pad (upright), or beside it, in the middle of its height
            const float xL = wide ? colR + 22 : cL + 18, xR = cR - (wide ? 24 : 18);
            if (wide) {
                const float h = 46 + 74 + (tv ? 0 : 40) + 8 + float(nLines <= 3 ? 1 : 2) * 52;
                cy = y + std::max(16.0f, (cardH - h) * 0.5f);
            }
            // the seek bar: a finger on it moves the knob; let go, the computer goes there
            const float sL = xL, sR = xR, sy = cy + 14;
            const ImVec2 sa(sL - 6, sy - 18), sb(sR + 6, sy + 18);
            if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], sa, sb)) g->compGrab = 1;
            double shown = pos;
            if (g->compGrab == 1) {
                const double f = std::clamp((io.MousePos.x - sL) / (sR - sL), 0.0f, 1.0f);
                if (io.MouseDown[0]) {
                    g->compSeekTo = f * ls.dur;
                    shown = g->compSeekTo;
                    if (ls.dur > 0) askCompThumb(id, g->compSeekTo, now);
                } else {
                    char v[32];
                    std::snprintf(v, sizeof v, "%.1f", g->compSeekTo);
                    g->link->command(id, "seekto", v);
                    g->compGrab = 0;
                    shown = g->compSeekTo;
                }
            }
            const float f = ls.dur > 0 ? float(shown / ls.dur) : 0.0f;
            progressLine(dl, ImVec2(sL, sy - 2.5f), ImVec2(sR, sy + 2.5f), f, kTeal, kTrack, 2.5f);
            dl->AddCircleFilled(ImVec2(sL + (sR - sL) * std::clamp(f, 0.0f, 1.0f), sy), g->compGrab == 1 ? 10.0f : 7.5f, kWhite, 24);
            const std::string t0 = fmtTime(shown), t1 = "-" + fmtTime(std::max(0.0, ls.dur - shown));
            dl->AddText(ImGui::GetFont(), 12.5f, ImVec2(sL, sy + 12), kGrey, t0.c_str());
            dl->AddText(ImGui::GetFont(), 12.5f, ImVec2(sR - textW(t1.c_str(), 12.5f), sy + 12), kGrey, t1.c_str());
            cy += 46;
            // play / pause: one big button (the pad's sides do 10 s; its middle a tap too)
            {
                const ImVec2 pc((xL + xR) * 0.5f, cy + (wide ? 32 : 36));
                const bool pDown = io.MouseDown[0] && g->compGrab == 0 && inRect(io.MouseClickedPos[0], ImVec2(pc.x - 38, pc.y - 38), ImVec2(pc.x + 38, pc.y + 38));
                dl->AddCircleFilled(pc, pDown ? 31.0f : 33.0f, kWhite, 48);
                if (ls.paused) playIcon(dl, ImVec2(pc.x + 2, pc.y), 24.0f, IM_COL32(0, 0, 0, 255));
                else pauseIcon(dl, pc, 22.0f, IM_COL32(0, 0, 0, 255));
                if (tapped(ImVec2(pc.x - 40, pc.y - 40), ImVec2(pc.x + 40, pc.y + 40))) g->link->command(id, "toggle", "");
                cy += wide ? 74 : 80;
            }
            // the computer's volume (a TV has its own)
            if (!tv) {
                const float vL = xL + 28, vR = xR - 28, vy = cy + 14;
                speakerIcon(dl, ImVec2(xL + 6, vy), kGrey, 0);
                speakerIcon(dl, ImVec2(xR - 8, vy), kGrey, 2);
                if (io.MouseClicked[0] && inRect(io.MouseClickedPos[0], ImVec2(vL - 10, vy - 18), ImVec2(vR + 10, vy + 18))) g->compGrab = 2;
                int vol = ls.volume;
                if (g->compGrab == 2) {
                    vol = int(std::lround(std::clamp((io.MousePos.x - vL) / (vR - vL), 0.0f, 1.0f) * 100.0f));
                    g->compVolume = vol;
                    // (sent as it moves, a few times a second, and where it is let go)
                    if (!io.MouseDown[0] || now - g->compVolumeAt > 200) {
                        g->compVolumeAt = now;
                        g->link->command(id, "volume", std::to_string(vol));
                    }
                    if (!io.MouseDown[0]) g->compGrab = 0;
                } else if (now - g->compVolumeAt < 2500) {
                    vol = g->compVolume;   // (the computer's next answer may still have the old one)
                }
                progressLine(dl, ImVec2(vL, vy - 2.5f), ImVec2(vR, vy + 2.5f), vol / 100.0f, IM_COL32(210, 210, 216, 255), kTrack, 2.5f);
                if (g->compGrab == 2) dl->AddCircleFilled(ImVec2(vL + (vR - vL) * vol / 100.0f, vy), 9.0f, kWhite, 24);
                cy += 40;
            }
            cy += 8;
            // its sound and subtitles: one line each
            // (upright: the card's width, its last one with its rounded foot; sideways: the right column)
            const float lA = wide ? xL - 10 : cL, lB = wide ? xR + 10 : cR;
            auto line = [&](const char* label, const std::string& value, int page, bool last) {
                const ImVec2 ra(lA, cy), rb(lB, cy + lineH);
                const float ty = cy + (lineH - 17.0f) * 0.5f;
                if (io.MouseDown[0] && !g->compDrag && g->compGrab == 0 && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14)
                    dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 18), wide ? 12.0f : 20.0f,
                                      wide ? ImDrawFlags_RoundCornersAll : last ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone);
                dl->AddLine(ImVec2(lA + (wide ? 10 : 0), cy), ImVec2(lB - (wide ? 10 : 0), cy), kLine, 1.0f);
                dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(lA + (wide ? 10 : 18), ty), kWhite, label);
                const float lw = textW(label, 16.5f);
                const std::string v = fitText(value, 15.5f, lB - lA - lw - 80);
                dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(lB - 38 - textW(v.c_str(), 15.5f), ty + 1), kGrey, v.c_str());
                chevron(dl, ImVec2(lB - 22, cy + lineH * 0.5f), 1, 0, kGrey);
                if (tap && inRect(io.MouseClickedPos[0], ra, rb)) {
                    g->compSub = page;
                    g->compScroll = 0.0f;
                }
                cy += lineH;
            };
            std::string audioNow, subsNow = T("Off");
            for (const LinkTrack& t : ls.audio)
                if (t.selected) audioNow = t.name;
            for (const LinkTrack& t : ls.subs)
                if (t.selected) subsNow = t.name;
            // (on its small card: the language alone; the whole name is in its list)
            if (const size_t dash = subsNow.find(" - "); dash != std::string::npos && dash > 0) subsNow.erase(dash);
            if (nLines > 0) {
                // side by side, each a small card (what it is, above what is on): up to three in
                // one row, evenly; four two by two (no card left alone half a row wide)
                std::vector<std::tuple<const char*, std::string, int>> chips;
                if (ls.audio.size() > 1) chips.emplace_back(T("Audio"), audioNow, 1);
                if (hasSubs) chips.emplace_back(T("Subtitles"), subsNow, 2);
                if (hasSpeed) chips.emplace_back(T("Speed"), ls.speedText, 3);
                if (hasSleep) chips.emplace_back(T("Sleep Timer"), sleepNowText(ls), 4);
                const size_t perRow = chips.size() == 4 ? 2 : chips.size();
                const float gap = 10.0f, cw = (xR - xL - gap * float(perRow - 1)) / float(perRow);
                float cx = xL;
                for (size_t ci = 0; ci < chips.size(); ++ci) {
                    const auto& [label, value, page] = chips[ci];
                    if (ci > 0 && ci % perRow == 0) {   // (the next row)
                        cx = xL;
                        cy += 52;
                    }
                    const ImVec2 ra(cx, cy), rb(cx + cw, cy + 46);
                    const bool down = io.MouseDown[0] && !g->compDrag && g->compGrab == 0 && inRect(io.MouseClickedPos[0], ra, rb) &&
                                      io.MouseDragMaxDistanceSqr[0] < 14 * 14;
                    dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, down ? 30 : 14), 12.0f);
                    dl->AddText(ImGui::GetFont(), 12.0f, ImVec2(cx + 12, cy + 7), kGrey, fitText(label, 12.0f, cw - 32).c_str());
                    dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(cx + 12, cy + 23), kWhite, fitText(value, 15.0f, cw - 40).c_str());
                    chevron(dl, ImVec2(cx + cw - 16, cy + 23), 1, 0, kGrey);
                    if (tap && inRect(io.MouseClickedPos[0], ra, rb)) {
                        g->compSub = page;
                        g->compScroll = 0.0f;
                    }
                    cx += cw + gap;
                }
                cy += 52;
            } else {
                if (ls.audio.size() > 1) line(T("Audio"), audioNow, 1, !hasSubs && !hasSpeed && !hasSleep);
                if (hasSubs) line(T("Subtitles"), subsNow, 2, !hasSpeed && !hasSleep);
                if (hasSpeed) line(T("Speed"), ls.speedText, 3, !hasSleep);
                if (hasSleep) line(T("Sleep Timer"), sleepNowText(ls), 4, true);
            }
            y = cb.y + 16;
            // the page's one big action: on here, from where it is there (the computer pauses). A
            // stream there: only when it is one of this phone's files (played from here then).
            // Upright under the card; sideways under the pad.
            if (canContinue) {
            const float bH = wide ? 48.0f : 54.0f;
            // (sideways: under the pad)
            const float padFoot = ca.y + 66 + fileH + 4 + padH;
            const ImVec2 ba = wide ? ImVec2(cL + 12, padFoot + 10) : ImVec2(L, y), bb = wide ? ImVec2(colR - 4, padFoot + 10 + bH) : ImVec2(R, y + bH);
            const bool bDown = io.MouseDown[0] && !g->compDrag && inRect(io.MouseClickedPos[0], ba, bb);
            dl->AddRectFilled(ba, bb, bDown ? IM_COL32(36, 186, 180, 255) : kTeal, bH * 0.5f);
            const char* label = g->isPad ? T("Continue on This iPad") : T("Continue on This iPhone");
            const float lw = textW(label, 17.0f), bm = (ba.x + bb.x) * 0.5f, bmy = (ba.y + bb.y) * 0.5f;
            phoneIcon(dl, ImVec2(bm - lw * 0.5f - 16, bmy), kTealInk);
            // (dark on turquoise: one draw, not the doubled "heavier" one, which smears there)
            dl->AddText(ImGui::GetFont(), 17.0f, ImVec2(bm - lw * 0.5f + 4, bmy - 10), kTealInk, label);
            if (tap && inRect(io.MouseClickedPos[0], ba, bb)) {
                if (!ls.paused) g->link->command(id, "toggle", "");
                // (its sound, subtitles, delays as they are there: applied once loaded here)
                if (!ownKey.empty()) {   // (ours: from here, not back and forth over the network)
                    const std::string before = g->player.state().path;
                    if (playOwnHere(ownKey, pos, now)) takeStyle(ls.style, before, now, true);
                } else {
                    LinkFile f = lib.now;
                    f.pos = pos;
                    if (f.dur <= 0) f.dur = ls.dur;
                    linkPlayHere(id, f, now);
                    takeStyle(ls.style, g->linkUrl, now);
                }
            }
            if (!wide) y += bH + 22;
            }
        } else if (g->remoteWanted == id) {   // it said it plays: its state is on its way (not "nothing")
            const ImVec2 ca(L, y), cb(R, y + 78);
            dl->AddRectFilled(ca, cb, kCard, 16.0f);
            boldText(dl, 18.0f, ImVec2(L + 18, y + 16), kWhite,
                     fitText(g->remoteWantedTitle.empty() ? c.name : niceTitle(g->remoteWantedTitle), 18.0f, W - 70).c_str());
            dl->AddText(ImGui::GetFont(), 14.0f, ImVec2(L + 18, y + 44), kGrey, T("Connecting..."));
            const ImVec2 sc(R - 30, y + 39);   // (a turning arc)
            const float a0 = float(now % 1000) / 1000.0f * 6.2832f;
            dl->PathArcTo(sc, 10.0f, a0, a0 + 4.4f, 24);
            dl->PathStroke(kTeal, 0, 2.5f);
            g->frameReady = true;   // (it turns)
            y += 78 + 22;
        } else if (ls.ok && lib.ok) {
            const ImVec2 ca(L, y), cb(R, y + 64);
            dl->AddRectFilled(ca, cb, kCard, 16.0f);
            dl->AddText(ImGui::GetFont(), 15.5f, ImVec2(L + 18, y + 22), kGrey, T("Nothing is playing on the computer."));
            y += 64 + 22;
        } else if (!c.problem.empty()) {
            const float w = W;
            const char* text = T(c.problem.c_str());
            const ImVec2 sz = ImGui::GetFont()->CalcTextSizeA(15.0f, FLT_MAX, w, text);
            dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(L, y + 8), kGrey, text, nullptr, w);
            y += sz.y + 30;
        }

        if (!playingThere || filesPage) {
        // ---- its folders (Movies, Music...): each opens as a page of its own
        const std::vector<LinkFolder::Entry> roots = ls.ok ? sharedFolders(id, now) : std::vector<LinkFolder::Entry>{};
        if (!roots.empty()) {
            placeHeading(dl, L, y, T("Folders"), c.name);
            const ImVec2 ca(L, y), cb(R, y + 54.0f * roots.size());
            dl->AddRectFilled(ca, cb, kCard, 16.0f);
            for (size_t i = 0; i < roots.size(); ++i) {
                const ImVec2 ra(L, y), rb(R, y + 54);
                if (io.MouseDown[0] && !g->compDrag && inRect(io.MouseClickedPos[0], ra, rb) && io.MouseDragMaxDistanceSqr[0] < 14 * 14)
                    dl->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 18), 16.0f,
                                      i == 0 ? ImDrawFlags_RoundCornersTop : i + 1 == roots.size() ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone);
                if (i > 0) dl->AddLine(ImVec2(L + 52, y), ImVec2(R, y), kLine, 1.0f);
                folderIcon(dl, ImVec2(L + 26, y + 27), kTeal);
                dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(L + 52, y + 17), kWhite, T(roots[i].name.c_str()));   // ("Movies": in this phone's language)
                chevron(dl, ImVec2(R - 20, y + 27), 1, 0, kGrey);
                if (tap && inRect(io.MouseClickedPos[0], ra, rb)) {
                    folderOpen(id, roots[i].key, T(roots[i].name.c_str()));
                    g->compScroll = 0.0f;
                }
                y += 54;
            }
            y += 22;
        }

        // ---- its files: where a tap plays them, then the recent ones and the playlist
        if (ls.ok && lib.ok && (!lib.recent.empty() || lib.playlist.size() > 1)) {
            // "on this iPhone" / "on the computer": a two-part switch
            const char* opts[2] = {g->isPad ? T("This iPad") : T("This iPhone"), T("The Computer")};
            const float segW = std::max(textW(opts[0], 13.5f), textW(opts[1], 13.5f)) + 24.0f;
            const ImVec2 sa(R - segW * 2 - 6, y), sb(R, y + 34);
            dl->AddRectFilled(sa, sb, kCardHi, 10.0f);
            for (int i = 0; i < 2; ++i) {
                const ImVec2 oa(sa.x + 3 + segW * i, sa.y + 3), ob(oa.x + segW, sb.y - 3);
                const bool on = (i == 1) == g->linkOnComputer;
                if (on) dl->AddRectFilled(oa, ob, IM_COL32(72, 72, 80, 255), 8.0f);
                centeredText(dl, ImVec2((oa.x + ob.x) * 0.5f, (oa.y + ob.y) * 0.5f), on ? kWhite : kGrey, opts[i], 13.5f);
                if (tap && inRect(io.MouseClickedPos[0], oa, ob)) g->linkOnComputer = i == 1;
            }
            dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(L, y + 9), kGrey, T("Play On"));
            y += 34 + 14;
            auto open = [&](const LinkFile& f, int playlistIndex) {
                if (!g->linkOnComputer) linkPlayHere(id, f, now);
                else if (playlistIndex >= 0) g->link->command(id, "play", std::to_string(playlistIndex));
                else g->link->command(id, "open", f.key);
                if (g->linkOnComputer) {   // (back to the remote: it plays there now)
                    g->compFiles = false;
                    g->compScroll = 0.0f;
                }
            };
            auto fileRow = [&](const LinkFile& f, bool current) {
                constexpr float kRowH = 68.0f, kThumbW = 86.0f, kThumbH = 50.0f;
                const ImVec2 ra(L, y), rb(R, y + kRowH);
                if (rb.y > top && ra.y < bottom) {
                    if (io.MouseDown[0] && !g->compDrag && g->compGrab == 0 && inRect(io.MouseClickedPos[0], ra, rb) &&
                        io.MouseDragMaxDistanceSqr[0] < 14 * 14)
                        dl->AddRectFilled(ImVec2(L - 8, ra.y), ImVec2(R + 8, rb.y), IM_COL32(255, 255, 255, 18), 12.0f);
                    const ImVec2 pa(L, y + (kRowH - kThumbH) * 0.5f), pb(pa.x + kThumbW, pa.y + kThumbH);
                    unsigned tex = 0;
                    int tw = 0, th = 0;
                    const bool song = mediaKind(f.name) == 2;
                    if (!song && remotePoster(id, f.key, tex, tw, th)) coverImage(dl, tex, tw, th, pa, pb, 9.0f);
                    else placeholder(dl, pa, pb, 9.0f, f.name, song);
                    if (f.pos > 0 && f.dur > 0) {
                        dl->PushClipRect(pa, pb, true);
                        progressLine(dl, ImVec2(pa.x, pb.y - 3.5f), pb, float(f.pos / f.dur), kTeal, IM_COL32(0, 0, 0, 140));
                        dl->PopClipRect();
                    }
                    const float tx = pb.x + 14, tr = R - 44;
                    dl->AddText(ImGui::GetFont(), 16.5f, ImVec2(tx, y + 15), current ? kTeal : kWhite,
                                fitText(niceTitle(f.name), 16.5f, tr - tx).c_str());
                    const std::string meta = f.pos > 0 ? (f.dur > 0 ? TF("{} left", {fmtLength(f.dur - f.pos)}) : TF("Continue: {}", {fmtTime(f.pos)}))
                                                       : f.dur > 0 ? fmtLength(f.dur) : std::string();
                    if (!meta.empty()) dl->AddText(ImGui::GetFont(), 13.5f, ImVec2(tx, y + 38), kGrey, fitText(meta, 13.5f, tr - tx).c_str());
                }
                // its download button at the right end (not a tap on the row)
                const ImVec2 dc(R - 18, y + kRowH * 0.5f), da(dc.x - 24, ra.y), db(R + 8, rb.y);
                const downloads::Item* d = downloads::find(dls, id + ":" + f.key);
                if (rb.y > top && ra.y < bottom)
                    downloadMark(dl, dc, d, io.MouseDown[0] && !g->compDrag && inRect(io.MouseClickedPos[0], da, db));
                const bool onButton = tap && inRect(io.MouseClickedPos[0], da, db);
                if (onButton) downloadTapped(id, c.name, f.key, f.name, f.pos, f.dur, d, now);
                const bool hit = tap && !onButton && inRect(io.MouseClickedPos[0], ra, rb);
                y += kRowH;
                return hit;
            };
            if (!lib.recent.empty()) {
                placeHeading(dl, L, y, T("Recent"), c.name);
                for (const LinkFile& f : lib.recent)
                    if (fileRow(f, false)) open(f, -1);
                y += 14;
            }
            if (lib.playlist.size() > 1) {
                placeHeading(dl, L, y, T("Playlist"), c.name);
                for (size_t i = 0; i < lib.playlist.size(); ++i)
                    if (fileRow(lib.playlist[i], lib.playlist[i].current)) open(lib.playlist[i], int(i));
                y += 14;
            }
        }
        // ---- forget it
        const char* forget = T("Forget This Computer");
        const float fw = textW(forget, 16.0f);
        const ImVec2 fa((L + R - fw) * 0.5f - 16, y + 4), fb(fa.x + fw + 32, y + 48);
        dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(fa.x + 16, y + 16), kRed, forget);
        if (tap && inRect(io.MouseClickedPos[0], fa, fb)) askForgetComputer(id, c.name, false);   // (asked first)
        y += 60;
        }   // (its folders and files)
    }
    dl->PopClipRect();
    g->compContentH = y + g->compScroll - top + (size.y - safe.y - safe.h) + 12.0f;
}
