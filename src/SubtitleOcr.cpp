#include "SubtitleOcr.h"
#include "Paths.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <functional>
#include <set>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX  // (std::min / std::max)
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

struct Event {
    double start = 0, end = -1;  // seconds from the start of the video; end < 0: until the next one
    std::string text;
};

std::string srtTime(double s) {
    if (s < 0) s = 0;
    const long long ms = (long long)std::llround(s * 1000.0);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld,%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60,
                  ms % 1000);
    return buf;
}

// The picture of one subtitle as dark text on white (`sw` x `sh`, unscaled). Bright letters
// become dark, their dark outline and the transparent parts become white.
bool subtitlePicture(const AVSubtitle& sub, std::vector<uint8_t>& src, int& sw, int& sh) {
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
    for (unsigned i = 0; i < sub.num_rects; ++i) {
        const AVSubtitleRect* r = sub.rects[i];
        if (r->type != SUBTITLE_BITMAP || r->w <= 0 || r->h <= 0 || !r->data[0] || !r->data[1]) continue;
        x0 = std::min(x0, r->x); y0 = std::min(y0, r->y);
        x1 = std::max(x1, r->x + r->w); y1 = std::max(y1, r->y + r->h);
    }
    if (x1 < 0) return false;
    sw = x1 - x0;
    sh = y1 - y0;
    src.assign(size_t(sw) * sh, 255);
    for (unsigned i = 0; i < sub.num_rects; ++i) {
        const AVSubtitleRect* r = sub.rects[i];
        if (r->type != SUBTITLE_BITMAP || r->w <= 0 || r->h <= 0 || !r->data[0] || !r->data[1]) continue;
        const uint32_t* pal = reinterpret_cast<const uint32_t*>(r->data[1]);  // 0xAARRGGBB
        for (int y = 0; y < r->h; ++y)
            for (int x = 0; x < r->w; ++x) {
                const uint32_t c = pal[r->data[0][size_t(y) * r->linesize[0] + x]];
                const int a = int(c >> 24), red = int(c >> 16 & 255), g = int(c >> 8 & 255), b = int(c & 255);
                const int lum = (red * 299 + g * 587 + b * 114) / 1000;
                src[size_t(y + r->y - y0) * sw + (x + r->x - x0)] = uint8_t(255 - a * lum / 255);
            }
    }
    return true;
}

// The picture at `scale` (bilinear: smooth edges read better than blocks) with a white margin
// of `pad` around it. Recognition misses or misreads text that is too big for its picture or
// has too little room around it (measured on Korean and Japanese films: "응" read as "00").
void scaledPicture(const std::vector<uint8_t>& src, int sw, int sh, float scale, int pad, std::vector<uint8_t>& out,
                   int& w, int& h) {
    const int dw = std::max(1, int(sw * scale + 0.5f)), dh = std::max(1, int(sh * scale + 0.5f));
    w = dw + 2 * pad;
    h = dh + 2 * pad;
    out.assign(size_t(w) * h, 255);
    const float inv = 1.0f / scale;
    for (int y = 0; y < dh; ++y)
        for (int x = 0; x < dw; ++x) {
            float v;
            if (scale >= 1.0f) {
                const float fx = (x + 0.5f) * inv - 0.5f, fy = (y + 0.5f) * inv - 0.5f;
                const int ix = std::clamp(int(std::floor(fx)), 0, sw - 1), iy = std::clamp(int(std::floor(fy)), 0, sh - 1);
                const int jx = std::min(ix + 1, sw - 1), jy = std::min(iy + 1, sh - 1);
                const float ax = std::clamp(fx - ix, 0.0f, 1.0f), ay = std::clamp(fy - iy, 0.0f, 1.0f);
                const float top = src[size_t(iy) * sw + ix] * (1 - ax) + src[size_t(iy) * sw + jx] * ax;
                const float bot = src[size_t(jy) * sw + ix] * (1 - ax) + src[size_t(jy) * sw + jx] * ax;
                v = top * (1 - ay) + bot * ay;
            } else {
                // smaller: the average of the source pixels under this one
                const int sx0 = int(x * inv), sx1 = std::min(sw, std::max(sx0 + 1, int((x + 1) * inv)));
                const int sy0 = int(y * inv), sy1 = std::min(sh, std::max(sy0 + 1, int((y + 1) * inv)));
                int sum = 0, n = 0;
                for (int yy = sy0; yy < sy1; ++yy)
                    for (int xx = sx0; xx < sx1; ++xx) { sum += src[size_t(yy) * sw + xx]; ++n; }
                v = n ? float(sum) / n : 255.0f;
            }
            out[size_t(y + pad) * w + x + pad] = uint8_t(v + 0.5f);
        }
}

}  // namespace

namespace {

bool startsWith(const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; }

void replaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}

// How many plain upright bars the first word of this line is made of, when it is nothing
// else: 1 for a lone capital "I" (English), 2 for "Il" (French); 0 otherwise. Recognition
// often drops such a word or glues it to the next one ("I swerved" -> "swerved",
// "I ever" -> "lever", "Il y a" -> "y a"): bars alone look like stray lines.
// The line is rows fy0..fy1; it is looked at a little above and below too (band0..band1),
// as the recognised box can miss the top of the letters (a "T" seen without its bar is an I).
// `nextIsBar`: the next word also starts with a tall bar ("I lost": that "l" is real).
int leadingBars(const std::vector<uint8_t>& gray, int w, int h, float band0, float band1, bool& nextIsBar) {
    nextIsBar = false;
    const int y0 = std::clamp(int(band0), 0, h - 1), y1 = std::clamp(int(band1), 0, h - 1);
    if (y1 - y0 < 8) return 0;
    auto dark = [&](int x, int y) { return gray[size_t(y) * w + x] < 128; };
    int top = h, bottom = -1;
    for (int y = y0; y <= y1; ++y)
        for (int x = 0; x < w; ++x)
            if (dark(x, y)) { top = std::min(top, y); bottom = std::max(bottom, y); break; }
    if (bottom < 0) return 0;
    const int lineH = bottom - top + 1;
    auto inkColumn = [&](int x, int& ct, int& cb) {
        bool any = false;
        for (int y = top; y <= bottom; ++y)
            if (dark(x, y)) { if (!any) ct = y; cb = y; any = true; }
        return any;
    };
    struct Blob { int x0, x1, top, bottom; };
    int x = 0, ct = 0, cb = 0;
    auto nextBlob = [&](Blob& b, int& gapBefore) {
        const int from = x;
        while (x < w && !inkColumn(x, ct, cb)) ++x;
        gapBefore = x - from;
        if (x >= w) return false;
        b = {x, x, ct, cb};
        while (x < w && inkColumn(x, ct, cb)) { b.top = std::min(b.top, ct); b.bottom = std::max(b.bottom, cb); ++x; }
        b.x1 = x;
        return true;
    };
    // (measured on whole films: a word space is 0.29-0.5 of the line height, the space between
    // letters at most 0.19; an upright I is 0.1 wide, an italic one up to 0.35)
    auto isBar = [&](const Blob& b) { return b.x1 - b.x0 <= lineH * 0.36f && b.bottom - b.top + 1 >= lineH * 0.55f; };
    const float wordGap = lineH * 0.25f;
    Blob first, second, after;
    int gap0 = 0, gap1 = 0, gap2 = 0;
    if (!nextBlob(first, gap0) || !isBar(first) || !nextBlob(second, gap1)) return 0;
    int bars = 0;
    if (gap1 >= wordGap) {
        bars = 1;
        after = second;
    } else if (second.bottom - second.top + 1 <= lineH * 0.35f && second.bottom > first.top + lineH * 0.5f &&
               nextBlob(after, gap2) && gap2 >= wordGap) {
        bars = 1;  // "I, too": a comma right after it
    } else if (isBar(second) && nextBlob(after, gap2) && gap2 >= wordGap) {
        bars = 2;
    } else {
        return 0;
    }
    // the first letter of the next word: an "l" is as tall as the bar or taller, an "e" much lower
    // (letters can touch: only its first few columns count)
    int nTop = h, nBottom = -1;
    for (int c = after.x0; c < std::min(after.x1, after.x0 + std::max(2, first.x1 - first.x0)); ++c)
        if (inkColumn(c, ct, cb)) { nTop = std::min(nTop, ct); nBottom = std::max(nBottom, cb); }
    nextIsBar = nBottom >= 0 && nBottom - nTop + 1 >= (first.bottom - first.top + 1) * 0.95f;
    return bars;
}

// The words of a line as the picture shows them (rows band0..band1): runs of ink split where
// the space between them is a word space (measured on whole films: a word space is 0.29-0.5
// of the line height, the space between letters at most 0.19). `bar`: the word is a lone
// plain upright bar, i.e. a capital "I" (maybe with a comma after it: `comma`).
// `firstI`: what the word's first letter is when it is a thin stroke, for Turkish, where
// recognition mixes up I, İ, i and ı: 'I' tall, 'D' tall with a dot (İ), 'i' short with a
// dot, 'd' short (ı); 0 when it isn't a thin stroke.
// `smallIs`: the same for the word's other letters that are a short thin stroke ('i' / 'd'), in order.
struct InkWord { int x0, x1; bool bar, comma; char firstI = 0; std::string smallIs; };
std::vector<InkWord> inkWords(const std::vector<uint8_t>& gray, int w, int h, float band0, float band1) {
    std::vector<InkWord> words;
    const int y0 = std::clamp(int(band0), 0, h - 1), y1 = std::clamp(int(band1), 0, h - 1);
    if (y1 - y0 < 8) return words;
    auto dark = [&](int x, int y) { return gray[size_t(y) * w + x] < 128; };
    int top = h, bottom = -1;
    for (int y = y0; y <= y1; ++y)
        for (int x = 0; x < w; ++x)
            if (dark(x, y)) { top = std::min(top, y); bottom = std::max(bottom, y); break; }
    if (bottom < 0) return words;
    const float lineH = float(bottom - top + 1);
    struct Blob { int x0, x1, top, bottom; };
    std::vector<Blob> blobs;
    for (int x = 0; x < w; ++x) {
        int ct = -1, cb = -1;
        for (int y = top; y <= bottom; ++y)
            if (dark(x, y)) { if (ct < 0) ct = y; cb = y; }
        if (ct < 0) continue;
        if (!blobs.empty() && blobs.back().x1 == x - 1) {
            Blob& b = blobs.back();
            b.x1 = x; b.top = std::min(b.top, ct); b.bottom = std::max(b.bottom, cb);
        } else {
            blobs.push_back({x, x, ct, cb});
        }
    }
    // (a thin, unbroken stroke: not a "1" with its flag, not a "!" with its dot)
    auto isBar = [&](const Blob& b) {
        if (b.x1 - b.x0 + 1 > lineH * 0.22f || b.bottom - b.top + 1 < lineH * 0.55f) return false;
        const int mid = (b.x0 + b.x1) / 2;
        int inked = 0;
        for (int y = b.top; y <= b.bottom; ++y)
            if (dark(mid, y) || (mid > b.x0 && dark(mid - 1, y)) || (mid < b.x1 && dark(mid + 1, y))) ++inked;
        return inked >= (b.bottom - b.top + 1) * 0.92f;
    };
    auto isDot = [&](const Blob& b) { return b.bottom - b.top + 1 <= lineH * 0.35f && b.bottom > top + lineH * 0.5f; };
    // the longest unbroken vertical stroke of the line: the height of a capital or a tall
    // letter (l, k, d), to tell a capital I from a small i by
    int tallest = 0;
    for (int x = 0; x < w; ++x) {
        int run = 0;
        for (int y = top; y <= bottom; ++y) {
            run = dark(x, y) ? run + 1 : 0;
            tallest = std::max(tallest, run);
        }
    }
    size_t k = 0;
    while (k < blobs.size()) {
        size_t e = k;
        while (e + 1 < blobs.size() && blobs[e + 1].x0 - blobs[e].x1 - 1 < lineH * 0.25f) ++e;
        InkWord word{blobs[k].x0, blobs[e].x1, false, false};
        // a thin stroke, maybe with a dot above it (a gap in its middle column): 'I' tall, 'D' tall
        // with a dot (İ), 'i' short with a dot, 'd' short (ı); 0 for anything else
        auto strokeKind = [&](const Blob& f) -> char {
            if (f.x1 - f.x0 + 1 > lineH * 0.22f) return 0;
            const int mid = (f.x0 + f.x1) / 2;
            auto inkAt = [&](int y) { return dark(mid, y) || (mid > f.x0 && dark(mid - 1, y)) || (mid < f.x1 && dark(mid + 1, y)); };
            std::vector<std::pair<int, int>> runs;  // runs of ink down the middle column
            for (int y = f.top; y <= f.bottom; ++y)
                if (inkAt(y)) {
                    if (!runs.empty() && runs.back().second == y - 1) runs.back().second = y;
                    else runs.push_back({y, y});
                }
            if (runs.empty() || runs.size() > 2) return 0;
            const auto& stem = runs.back();
            const int stemH = stem.second - stem.first + 1;
            const bool dot = runs.size() == 2 && runs[0].second - runs[0].first + 1 < lineH * 0.2f;
            if (runs.size() == 2 && !dot) return 0;
            // (measured: a small i is about 0.73 of a capital, a capital I all of it)
            if (stemH >= tallest * 0.87f) return dot ? 'D' : 'I';
            if (stemH >= tallest * 0.6f) return dot ? 'i' : 'd';
            return 0;
        };
        if (e == k && isBar(blobs[k])) word.bar = true;
        if (e == k + 1 && isBar(blobs[k]) && isDot(blobs[e])) word.bar = word.comma = true;
        word.firstI = strokeKind(blobs[k]);
        for (size_t b = k + 1; b <= e; ++b) {
            const char kind = strokeKind(blobs[b]);
            if (kind == 'i' || kind == 'd') word.smallIs += kind;
        }
        words.push_back(word);
        k = e + 1;
    }
    return words;
}

bool latinLanguage(const std::string& lang) {
    static const char* other[] = {"rus", "ru", "ukr", "uk", "bul", "bg", "srp", "sr", "mac", "mkd", "mk", "bel", "be",
                                  "kaz", "kk", "gre", "ell", "el", "chi", "zho", "zh", "jpn", "ja", "kor", "ko",
                                  "ara", "ar", "heb", "he", "tha", "th", "hin", "hi"};
    for (const char* o : other)
        if (lang == o) return false;
    return true;
}

// Word by word fixes for one line
std::string fixLine(std::string t, const std::string& lang) {
    if (latinLanguage(lang)) {
        replaceAll(t, "|", "I");  // (elsewhere a bar is a bar: Thai "เด็ด / เด็ดมาก")
        // Cyrillic letters that look like Latin ones ("А long one")
        static const char* look[][2] = {{"А", "A"}, {"В", "B"}, {"Е", "E"}, {"К", "K"}, {"М", "M"}, {"Н", "H"},
                                        {"О", "O"}, {"Р", "P"}, {"С", "C"}, {"Т", "T"}, {"Х", "X"}, {"а", "a"},
                                        {"е", "e"}, {"о", "o"}, {"р", "p"}, {"с", "c"}, {"у", "y"}, {"х", "x"}};
        for (auto& l : look) replaceAll(t, l[0], l[1]);
        replaceAll(t, "н", "H");  // a small Cyrillic n is a small capital H ("нey")
        // the dotless i belongs to Turkish and Azerbaijani only ("Nidavellır")
        if (lang != "tur" && lang != "tr" && lang != "aze" && lang != "az") replaceAll(t, "ı", "i");
    }
    // word by word (keeping the punctuation around each word)
    std::string out;
    size_t i = 0;
    while (i < t.size()) {
        if (t[i] == ' ') { out += ' '; ++i; continue; }
        size_t j = t.find(' ', i);
        if (j == std::string::npos) j = t.size();
        std::string word = t.substr(i, j - i);
        const bool first = i == 0;
        const bool english = lang.empty() || lang == "eng" || lang == "en";
        const bool french = lang == "fre" || lang == "fra" || lang == "fr";
        const bool turkic = lang == "tur" || lang == "tr" || lang == "aze" || lang == "az";
        // an italic capital I read as a slash: "/ am", "As / was"
        if (english && word == "/") word = "I";
        // "ll" read as two capital I: "I'II", "AIl", "AII"
        replaceAll(word, "'II", "'ll");
        replaceAll(word, "'Il", "'ll");
        if (word == "AIl" || word == "AII" || word == "AIl." || word == "AII.") word.replace(1, 2, "ll");
        // French "Il" / "Ils" read as two capital I ("II y a"); in English "II" is a number
        if (french && (word == "II" || startsWith(word, "II ") || word == "IIs" || word == "IIS")) {
            word[1] = 'l';
            if (word.size() == 3) word[2] = 's';
        }
        // a capital I among small letters is a small one: "moI", "IcI" -> "moi", "Ici"
        {
            int lowers = 0, others = 0;
            for (size_t c = 1; c < word.size(); ++c) {
                const unsigned char ch = static_cast<unsigned char>(word[c]);
                if (std::islower(ch)) ++lowers;
                else if (std::isupper(ch) && ch != 'I') ++others;
            }
            bool fixed = false;
            if (lowers > 0 && others == 0 && std::isalpha(static_cast<unsigned char>(word[0])))
                for (size_t c = 1; c < word.size(); ++c)
                    if (word[c] == 'I' && (c + 1 >= word.size() || word[c + 1] != '\'')) {
                        // (Turkish and Azerbaijani: the small of I is the dotless ı)
                        if (turkic) word.replace(c, 1, "ı"); else word[c] = 'i';
                        fixed = true;
                    }
            // "IcI" in the middle of a sentence: the first one was small too
            size_t back = out.find_last_not_of(' ');
            if (fixed && word[0] == 'I' && back != std::string::npos && std::strchr(".!?-", out[back]) == nullptr) {
                if (turkic) word.replace(0, 1, "ı"); else word[0] = 'i';
            }
        }
        if (english) {
            // "'ll" read with one l ("they'l", "I'l": two same letters in a row can merge)
            {
                size_t e = word.size();
                while (e > 0 && std::strchr(".,!?;:\"", word[e - 1])) --e;
                if (e >= 2 && word.compare(e - 2, 2, "'l") == 0) word.insert(e, "l");
            }
            // "I'll" without its apostrophe at the start of a line or after a dash
            if ((first || out.empty() || out.back() == '-') && word == "Ill") word = "I'll";
            if (word.size() > 1 && word[0] == '-' && word.substr(1) == "Ill") word = "-I'll";
            // contractions without their apostrophe
            static const char* fix[][2] = {{"cant", "can't"}, {"dont", "don't"}, {"didnt", "didn't"},
                                           {"doesnt", "doesn't"}, {"isnt", "isn't"}, {"wasnt", "wasn't"},
                                           {"werent", "weren't"}, {"arent", "aren't"}, {"wouldnt", "wouldn't"},
                                           {"couldnt", "couldn't"}, {"shouldnt", "shouldn't"},
                                           {"havent", "haven't"}, {"hasnt", "hasn't"}, {"youre", "you're"},
                                           {"theyre", "they're"}, {"Dont", "Don't"}, {"Cant", "Can't"},
                                           {"Didnt", "Didn't"}, {"Youre", "You're"}, {"Theyre", "They're"}};
            size_t a = 0, b = word.size();
            while (a < b && !std::isalpha(static_cast<unsigned char>(word[a]))) ++a;
            while (b > a && !std::isalpha(static_cast<unsigned char>(word[b - 1]))) --b;
            const std::string core = word.substr(a, b - a);
            for (auto& f : fix)
                if (core == f[0]) { word = word.substr(0, a) + f[1] + word.substr(b); break; }
        }
        out += word;
        i = j;
    }
    return out;
}

// Reading runs below everything else: on a computer with few cores it would otherwise take
// the time the movie needs (the TV stalled while subtitles were being read on a two-core PC),
// and it still gets every moment the computer has to spare.
void lowerThisThread() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 15);  // (on Linux a thread has its own nice value)
#endif
}

// Writes `events` (in time order, each with its text) as an .srt, through a temporary file so
// a reader never sees half of it. Back to back repeats of the same text become one entry.
bool writeSrt(std::vector<Event> events, const std::string& path) {
    std::vector<Event> merged;
    for (Event& e : events) {
        if (e.end <= e.start) e.end = e.start + 2.0;
        if (!merged.empty() && merged.back().text == e.text && e.start - merged.back().end < 0.1)
            merged.back().end = e.end;
        else
            merged.push_back(std::move(e));
    }
    std::error_code ec;
    std::filesystem::create_directories(utf8Path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(utf8Path(tmp), std::ios::binary);
        for (size_t i = 0; i < merged.size(); ++i)
            out << (i + 1) << "\n" << srtTime(merged[i].start) << " --> " << srtTime(merged[i].end) << "\n"
                << merged[i].text << "\n\n";
        if (!out) return false;
    }
    std::filesystem::rename(utf8Path(tmp), utf8Path(path), ec);
    return !ec;
}

}  // namespace

std::string ocrAssemble(const std::vector<uint8_t>& gray, int width, int height, const std::string& lang,
                        std::vector<OcrPiece> pieces) {
    // lines: pieces that share most of their height are on one line (an italic part is a
    // piece of its own, a little higher or lower)
    std::sort(pieces.begin(), pieces.end(), [](const OcrPiece& a, const OcrPiece& b) { return a.y0 + a.y1 < b.y0 + b.y1; });
    struct Line { float y0, y1; std::vector<OcrPiece> pieces; };
    std::vector<Line> lines;
    for (OcrPiece& p : pieces) {
        Line* on = nullptr;
        for (Line& l : lines) {
            const float overlap = std::min(l.y1, p.y1) - std::max(l.y0, p.y0);
            if (overlap > 0.5f * std::min(l.y1 - l.y0, p.y1 - p.y0)) { on = &l; break; }
        }
        if (!on) { lines.push_back({p.y0, p.y1, {}}); on = &lines.back(); }
        on->y0 = std::min(on->y0, p.y0);
        on->y1 = std::max(on->y1, p.y1);
        on->pieces.push_back(std::move(p));
    }
    std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.y0 + a.y1 < b.y0 + b.y1; });
    const bool english = lang.empty() || lang == "eng" || lang == "en";
    const bool french = lang == "fre" || lang == "fra" || lang == "fr";
    std::string text;
    for (size_t li = 0; li < lines.size(); ++li) {
        Line& l = lines[li];
        std::sort(l.pieces.begin(), l.pieces.end(), [](const OcrPiece& a, const OcrPiece& b) { return a.x0 < b.x0; });
        const float extra = 0.3f * (l.y1 - l.y0);
        const float band0 = std::max(l.y0 - extra, li > 0 ? lines[li - 1].y1 : 0.0f);
        const float band1 = std::min(l.y1 + extra, li + 1 < lines.size() ? lines[li + 1].y0 : float(height));
        std::string t;
        for (const OcrPiece& p : l.pieces) {
            std::string piece = p.text;
            while (!piece.empty() && piece.back() == ' ') piece.pop_back();
            while (!piece.empty() && piece.front() == ' ') piece.erase(0, 1);
            if (piece.empty()) continue;
            if (!t.empty()) t += ' ';
            t += piece;
        }
        if (t.empty()) continue;
        if (english) {
            // A lone "I" left out ("Because I was" -> "Because was", "I, too" -> ", too"): the
            // picture has more words than the text, and the extra ones are bars. Put them back
            // where they are, only when that accounts for every missing word.
            const std::vector<InkWord> ink = inkWords(gray, width, height, band0, band1);
            std::vector<std::string> said;
            for (size_t a = 0; a < t.size();) {
                const size_t sp = t.find(' ', a);
                const size_t e = sp == std::string::npos ? t.size() : sp;
                if (e > a) said.push_back(t.substr(a, e - a));
                a = e + 1;
            }
            int missing = int(ink.size()) - int(said.size());
            if (missing > 0) {
                std::vector<std::string> fixed;
                size_t j = 0;
                for (size_t i = 0; i < ink.size(); ++i) {
                    const bool readAsI = j < said.size() && (said[j] == "I" || said[j] == "I," || said[j] == "I.");
                    if (ink[i].bar && missing > 0 && !readAsI) {
                        if (ink[i].comma && j < said.size() && said[j].size() > 1 && std::strchr(",.", said[j][0])) {
                            fixed.push_back("I" + said[j++]);  // ", too" -> "I, too"
                        } else if (ink[i].comma && j < said.size() && (said[j] == "," || said[j] == ".")) {
                            fixed.push_back("I" + said[j++]);
                        } else {
                            fixed.push_back(ink[i].comma ? "I," : "I");
                        }
                        --missing;
                    } else if (j < said.size()) {
                        fixed.push_back(said[j++]);
                    }
                }
                while (j < said.size()) fixed.push_back(said[j++]);
                if (missing == 0) {
                    t.clear();
                    for (const std::string& f : fixed) { if (!t.empty()) t += ' '; t += f; }
                }
            }
        }
        t = fixLine(t, lang);
        // Turkish: the first letter of each word as the picture shows it (İ/I, i/ı), when the
        // picture and the text have the same words
        if (lang == "tur" || lang == "tr" || lang == "aze" || lang == "az") {
            const std::vector<InkWord> ink = inkWords(gray, width, height, band0, band1);
            std::vector<size_t> starts;
            for (size_t a = 0; a < t.size(); ++a)
                if (t[a] != ' ' && (a == 0 || t[a - 1] == ' ')) starts.push_back(a);
            if (ink.size() == starts.size()) {
                // (from the right, so the earlier places stay where they are)
                for (size_t k = starts.size(); k-- > 0;) {
                    size_t a = starts[k];
                    while (a < t.size() && std::strchr("-\"'(", t[a])) ++a;  // "-İyi", "\"İnan"
                    if (a >= t.size() || !ink[k].firstI) continue;
                    size_t len = 0;
                    if (t[a] == 'I' || t[a] == 'i') len = 1;
                    else if (t.compare(a, 2, "İ") == 0 || t.compare(a, 2, "ı") == 0) len = 2;
                    if (!len) continue;
                    const char* letter = ink[k].firstI == 'I' ? "I" : ink[k].firstI == 'D' ? "İ"
                                       : ink[k].firstI == 'i' ? "i" : "ı";
                    t.replace(a, len, letter);
                }
                // the i and ı inside each word ("Hazir" -> "Hazır"), when the word has as many of
                // them as the picture shows short strokes
                for (size_t k = starts.size(); k-- > 0;) {
                    const size_t from = starts[k];
                    size_t end = t.find(' ', from);
                    if (end == std::string::npos) end = t.size();
                    std::vector<std::pair<size_t, size_t>> at;  // byte place and length of each i / ı
                    size_t a = from;
                    while (a < end && std::strchr("-\"'(", t[a])) ++a;
                    a += (a < end && (static_cast<unsigned char>(t[a]) & 0x80)) ? 2 : 1;  // after the first letter
                    for (; a < end; ++a) {
                        if (t[a] == 'i') at.push_back({a, 1});
                        else if (t.compare(a, 2, "ı") == 0) { at.push_back({a, 2}); ++a; }
                    }
                    if (at.empty() || at.size() != ink[k].smallIs.size()) continue;
                    for (size_t q = at.size(); q-- > 0;)
                        t.replace(at[q].first, at[q].second, ink[k].smallIs[q] == 'i' ? "i" : "ı");
                }
            }
        }
        // a word made of bars only, dropped or glued to the next one
        if (english || french) {
            bool nextIsBar = false;
            const int bars = leadingBars(gray, width, height, band0, band1, nextIsBar);
            const bool glued = t.size() > 1 && std::islower(static_cast<unsigned char>(t[1]));
            // something was read for the bars ("I", "il", "[I", "l"): only make it the right word
            const std::string firstWord = t.substr(0, t.find(' '));
            const bool readAsBars = !firstWord.empty() && firstWord.size() <= 3 &&
                                    firstWord.find_first_not_of("Il1|[]i!/") == std::string::npos;
            const bool startsWithI = t[0] == 'I' && (t.size() == 1 || !std::isalpha(static_cast<unsigned char>(t[1])));
            if (bars > 0 && readAsBars) {
                if (english && bars == 1 && firstWord != "I") t = "I" + t.substr(firstWord.size());
                if (french && bars == 2 && firstWord != "Il" && firstWord != "il") t = "Il" + t.substr(firstWord.size());
            } else if (english && bars == 1 && std::strchr(",.", t[0])) {
                t = "I" + t;  // ", too, sought" -> "I, too, sought"
            } else if (english && bars == 1 && !startsWithI && !startsWith(t, "1")) {
                if (glued && t[0] == 'I')
                    t = "I " + t.substr(1);  // "Ilost" -> "I lost"
                else if (glued && t[0] == 'l' && !nextIsBar)
                    t = "I " + t.substr(1);  // "lever met" -> "I ever met" (the I read as an l)
                else
                    t = "I " + t;            // "swerved" -> "I swerved", "lost an eye" -> "I lost an eye"
            } else if (french && bars == 2 && !startsWith(t, "Il ") && t != "Il" && !startsWith(t, "Il.") &&
                       !startsWith(t, "Il,")) {
                t = "Il " + t;  // "y a un vaisseau" -> "Il y a un vaisseau"
            }
        }
        if (!text.empty()) text += '\n';
        text += t;
    }
    // an opening quotation mark not seen: '"Oh, I'm gonna / go in my pants."' read without its first one
    if (!text.empty() && text.front() != '"' && text.back() == '"' &&
        std::count(text.begin(), text.end(), '"') % 2 == 1)
        text.insert(0, "\"");
    return text;
}

std::string SubtitleOcr::cachePath(const std::string& configDir, const std::string& video, int64_t ffIndex) {
    // the file's name, size and time: a changed or another file with the same name gets its own
    std::error_code ec;
    const auto size = std::filesystem::file_size(utf8Path(video), ec);
    const auto time = std::filesystem::last_write_time(utf8Path(video), ec).time_since_epoch().count();
    uint64_t h = 1469598103934665603ull;  // FNV-1a
    // (libc++ keeps file times in 128 bits, which std::to_string doesn't take)
    const std::string key = video + "|" + std::to_string((unsigned long long)(ec ? 0 : size)) + "|" +
                            std::to_string((long long)time) + "|" +
                            std::to_string(ffIndex);
    for (unsigned char c : key) { h ^= c; h *= 1099511628211ull; }
    char name[40];
    std::snprintf(name, sizeof name, "%016llx.srt", (unsigned long long)h);
    return configDir + "subtitle-text/" + name;
}

void SubtitleOcr::start(const std::string& video, int64_t trackId, int64_t ffIndex, const std::string& lang,
                        const std::string& output, double from) {
    cancel();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status = Status{};
        m_status.state = State::Running;
        m_status.video = video;
        m_status.trackId = trackId;
        m_status.output = output;
    }
    m_cancel = false;
    m_jumpTo = -1;
    m_position = -1;
    m_watched = -1;
    m_jumpSeen = -1;
    m_thread = std::thread(&SubtitleOcr::run, this, video, ffIndex, lang, output, from);
}

void SubtitleOcr::cancel() {
    m_cancel = true;
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_status.state == State::Running) m_status = Status{};
}

void SubtitleOcr::watch(double position) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_status.state != State::Running || position < 0) return;
    if (m_watched >= 0) {
        // playing moves it by the time gone by, paused not at all: anything else is a jump; it
        // counts once the movie has stayed there for two seconds (a TV that is starting over, a
        // seek on the way somewhere else)
        const double gone = std::chrono::duration<double>(now - m_watchedAt).count();
        if (std::fabs(position - m_watched) > 15.0 + 2.0 * gone) {
            m_jumpSeen = position;
            m_jumpSeenAt = now;
        } else if (m_jumpSeen >= 0 && std::chrono::duration<double>(now - m_jumpSeenAt).count() >= 1.0) {
            m_jumpTo = position;
            m_jumpSeen = -1;
            std::fprintf(stderr, "[ocr] the movie jumped to %.0f s\n", position);
        }
    }
    m_watched = position;
    m_watchedAt = now;
    m_position = position;
}

SubtitleOcr::Status SubtitleOcr::status() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void SubtitleOcr::acknowledge() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_status.state == State::Done || m_status.state == State::Failed) m_status = Status{};
}

void SubtitleOcr::run(std::string video, int64_t ffIndex, std::string lang, std::string output, double from) {
    auto finish = [&](bool ok, const char* why) {
        if (!ok) std::fprintf(stderr, "[ocr] %s\n", why);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_cancel) m_status.state = ok ? State::Done : State::Failed;
        if (m_wake) m_wake();
    };

    // the reading model for this language (downloaded the first time on Windows and Linux)
    std::string why;
    const bool ready = ocrPrepare(lang, [&](float p) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.downloading = true;
        m_status.progress = p;
        if (m_wake) m_wake();
    }, m_cancel, why);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.downloading = false;
        m_status.progress = 0;
        if (!ready) m_status.error = why;
    }
    if (m_cancel) return;
    if (!ready) return finish(false, why.empty() ? "no reading model" : why.c_str());

    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, video.c_str(), nullptr, nullptr) < 0) return finish(false, "can't open the video");
    struct Closer { AVFormatContext** f; ~Closer() { avformat_close_input(f); } } closeFmt{&fmt};
    if (ffIndex < 0 || ffIndex >= int64_t(fmt->nb_streams)) return finish(false, "no such stream");
    AVStream* st = fmt->streams[ffIndex];
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        fmt->streams[i]->discard = int64_t(i) == ffIndex ? AVDISCARD_DEFAULT : AVDISCARD_ALL;

    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return finish(false, "no decoder for the subtitles");
    AVCodecContext* dec = avcodec_alloc_context3(codec);
    struct DecCloser { AVCodecContext** c; ~DecCloser() { avcodec_free_context(c); } } closeDec{&dec};
    avcodec_parameters_to_context(dec, st->codecpar);
    dec->pkt_timebase = st->time_base;
    if (avcodec_open2(dec, codec, nullptr) < 0) return finish(false, "can't open the subtitle decoder");

    int videoHeight = 0;
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !videoHeight)
            videoHeight = fmt->streams[i]->codecpar->height;
    if (dec->height > 0) videoHeight = dec->height;  // the subtitle's own canvas (DVD: 480 / 576)

    const double tb = av_q2d(st->time_base);
    const double offset = fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time / double(AV_TIME_BASE) : 0.0;
    const int64_t fileSize = fmt->pb ? avio_size(fmt->pb) : -1;

    // The film is read in this order: from a little before where it is playing (`from`) for
    // the next minutes, then on to the end, then from the start up to `from`. The first part's
    // subtitles are written on their own as soon as they are read (status.partial): on a slow
    // computer the whole film takes minutes, and the TV shows them meanwhile.
    constexpr double kFirstPart = 180;   // seconds of film shown first
    constexpr double kStretch = 480;     // read at a time
    const double duration = fmt->duration > 0 ? fmt->duration / double(AV_TIME_BASE) : 0.0;

    // Every subtitle picture, by its start (ms), with its time; and the moments a subtitle is
    // taken off the screen (an empty one, as Blu-ray subtitles do). The pictures are read as
    // text by a few workers at once (recognition is what takes the time; on an older PC with
    // two cores that is the difference between minutes and many minutes), while this thread
    // reads the file.
    std::map<long long, Event> events;
    std::set<long long> clears;
    struct Job { long long key; std::vector<uint8_t> src; int sw, sh; float base; };
    std::deque<Job> queue;
    std::map<long long, std::string> texts;
    std::mutex qm;
    std::condition_variable hasJob, hasRoom;
    bool fed = false;
    const int nWorkers = std::max(1, ocrThreads());
    const size_t maxQueued = size_t(nWorkers) * 2;  // pictures waiting: a few, not the whole film in memory
    auto worker = [&]() {
        lowerThisThread();
        std::vector<uint8_t> gray;
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(qm);
                // (with a timeout: cancel() doesn't wake anyone)
                while (!hasJob.wait_for(lock, std::chrono::milliseconds(100),
                                        [&] { return !queue.empty() || fed || m_cancel; })) {}
                if (m_cancel || queue.empty()) return;
                job = std::move(queue.front());
                queue.pop_front();
            }
            hasRoom.notify_one();
            std::vector<OcrPiece> pieces;
            bool found = false;
            int w = 0, h = 0;
            // nothing read: once more smaller, then bigger ("Hi.", "응", "ソー")
            for (const float f : {1.0f, 0.66f, 1.5f}) {
                scaledPicture(job.src, job.sw, job.sh, job.base * f, 48, gray, w, h);
                if ((found = ocrRecognize(gray, w, h, lang, pieces))) break;
            }
            std::string text = found ? ocrAssemble(gray, w, h, lang, std::move(pieces)) : std::string();
            std::lock_guard<std::mutex> lock(qm);
            texts[job.key] = std::move(text);
        }
    };
    std::vector<std::thread> workers;
    for (int i = 0; i < nWorkers; ++i) workers.emplace_back(worker);
    struct Joiner {
        std::vector<std::thread>& t; std::mutex& m; std::condition_variable& cv; bool& fed;
        ~Joiner() { { std::lock_guard<std::mutex> lock(m); fed = true; } cv.notify_all(); for (auto& th : t) if (th.joinable()) th.join(); }
    } joinWorkers{workers, qm, hasJob, fed};
    const auto began = std::chrono::steady_clock::now();
    auto seconds = [](std::chrono::steady_clock::time_point since) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
    };

    // The events from..to (all of them: -1) with their texts, each ending where the next one
    // starts or the screen is cleared, if it doesn't say itself.
    auto collect = [&](double lo, double hi, std::vector<Event>& out) {
        out.clear();
        std::lock_guard<std::mutex> lock(qm);
        for (auto it = events.begin(); it != events.end(); ++it) {
            Event e = it->second;
            if (hi >= 0 && (e.start < lo || e.start > hi)) continue;
            auto next = std::next(it);
            double stop = next != events.end() ? next->second.start : e.start + 4.0;
            auto c = clears.upper_bound(it->first);
            if (c != clears.end()) stop = std::min(stop, *c / 1000.0);
            if (e.end < 0 || e.end > stop) e.end = stop;
            auto t = texts.find(it->first);
            if (t == texts.end() || t->second.empty()) continue;
            e.text = t->second;
            out.push_back(std::move(e));
        }
    };

    int read = 0;
    AVPacket* pkt = av_packet_alloc();
    struct PktFree { AVPacket** p; ~PktFree() { av_packet_free(p); } } freePkt{&pkt};
    std::vector<uint8_t> src;
    auto seekTo = [&](double t) {
        const int64_t ts = int64_t(t * AV_TIME_BASE) + (fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time : 0);
        if (av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD) < 0) return false;
        avcodec_flush_buffers(dec);
        return true;
    };
    // What has been read so far, as stretches of film time (merged, in order); the end of the
    // file counts as "forever" (the duration may be a little off)
    constexpr double kForever = 1e9;
    const double filmEnd = duration > 0 ? duration : kForever;
    std::vector<std::pair<double, double>> done;
    auto markRead = [&](double a, double b) {
        if (b <= a) return;
        done.push_back({a, b});
        std::sort(done.begin(), done.end());
        std::vector<std::pair<double, double>> merged;
        for (const auto& r : done) {
            if (!merged.empty() && r.first <= merged.back().second + 0.5)
                merged.back().second = std::max(merged.back().second, r.second);
            else
                merged.push_back(r);
        }
        done.swap(merged);
    };
    std::vector<std::pair<double, double>> shown;  // what was read when a part was last written
    auto isRead = [&](double lo, double hi, const std::vector<std::pair<double, double>>* in = nullptr) {
        hi = std::min(hi, filmEnd - 0.5);
        for (const auto& r : in ? *in : done)
            if (r.first <= lo + 0.5 && r.second >= hi) return true;
        return false;
    };
    // the first stretch not read yet from t on (then from the start); false: all of it is read
    auto nextGap = [&](double t, double& a, double& b) {
        for (int pass = 0; pass < 2; ++pass) {
            double cur = pass ? 0.0 : t;
            for (const auto& r : done) {
                if (r.second <= cur) continue;
                if (r.first > cur + 0.5) { a = cur; b = r.first; return true; }
                cur = std::max(cur, r.second);
            }
            if (cur < filmEnd - 0.5) { a = cur; b = filmEnd; return true; }
        }
        return false;
    };
    auto readSoFar = [&]() {
        double sum = 0;
        for (const auto& r : done) sum += std::min(r.second, filmEnd) - r.first;
        return sum;
    };

    // The part to show first: the next minutes from where the movie is (at the start, and again
    // after a jump to somewhere not read yet). Once it is read, everything read so far is written
    // on its own (status.partial), and the rest follows.
    bool allRead = false;
    double partLo = -1, partHi = -1;
    bool partShown = true, partReadKnown = false;
    std::chrono::steady_clock::time_point partReadAt{};
    int partsShown = 0;
    double firstSeconds = 0;
    auto setPart = [&](double at) {
        partLo = std::max(0.0, at - 10.0);
        partHi = at + kFirstPart;
        partShown = false;
        partReadKnown = false;
    };
    // all that is read written on its own (the part, and what came before it), for the TV meanwhile
    auto publish = [&](const char* what, double at) {
        std::vector<Event> part;
        collect(0, -1, part);
        if (part.empty()) return;
        // two names in turn: the one shown stays until the next has taken its place
        const std::string path = output + (partsShown % 2 ? ".part2.srt" : ".first.srt");
        if (!writeSrt(std::move(part), path)) return;
        ++partsShown;
        // what the TV has now: what is read, up to the first picture of each stretch not read as text yet
        shown = done;
        {
            std::lock_guard<std::mutex> lock(qm);
            for (auto& r : shown)
                for (auto it = events.lower_bound(std::llround(r.first * 1000.0));
                     it != events.end() && it->first / 1000.0 <= r.second; ++it)
                    if (!texts.count(it->first)) { r.second = it->first / 1000.0 - 0.1; break; }
        }
        std::fprintf(stderr, "[ocr] %s from %.0f s ready after %.0f s\n", what, at, seconds(began));
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.partial = path;
        ++m_status.partialSerial;
        if (m_wake) m_wake();
    };
    auto textsFor = [&](double lo, double hi) {
        std::lock_guard<std::mutex> lock(qm);
        const auto hiKey = std::llround(std::min(hi, kForever) * 1000.0);
        for (auto it = events.lower_bound(std::llround(lo * 1000.0)); it != events.end() && it->first <= hiKey; ++it)
            if (!texts.count(it->first)) return false;
        return true;
    };
    // The movie nearing the end of what the TV has (a slow computer): the next minutes read
    // since then go to the TV, before its subtitles run out.
    auto keepAhead = [&]() {
        const double pos = m_position.load();
        if (allRead || !partsShown || pos < 0) return;
        for (const auto& r : shown) {
            if (!(r.first <= pos + 0.5 && pos < r.second)) continue;
            if (r.second >= filmEnd - 1 || pos < r.second - 30) return;
            for (const auto& d : done)
                if (d.first <= pos + 0.5 && d.second >= std::min(r.second + 120, filmEnd - 1) &&
                    textsFor(r.second, std::min(d.second, r.second + kFirstPart))) {
                    publish("the next subtitles", r.second);
                    return;
                }
            return;
        }
    };
    auto partReady = [&]() {
        if (m_cancel) return;
        if (partShown) { keepAhead(); return; }
        if (!isRead(partLo, partHi)) return;
        if (!partReadKnown) {
            partReadKnown = true;
            partReadAt = std::chrono::steady_clock::now();
            if (!partsShown) firstSeconds = seconds(began);
        }
        if (!textsFor(partLo, partHi)) return;
        if (allRead) { partShown = true; return; }  // the whole film is moments away: no part first
        if (seconds(partReadAt) < 1.0) return;      // give a fast computer the chance to finish first
        partShown = true;
        publish("the next minutes", partLo);
    };
    // a jump asked for (by watch()): true if it changes what is read next
    auto takeJump = [&]() {
        const double j = m_jumpTo.exchange(-1);
        if (j < 0) return false;
        if (!partShown && j >= partLo && j + 60 <= partHi) {
            std::fprintf(stderr, "[ocr] %.0f s is in the part being read\n", j);
            return false;
        }
        if (isRead(std::max(0.0, j - 10.0), j + 60)) {
            // read already: shown, if the part on the TV doesn't have it
            const bool onTv = partsShown && isRead(std::max(0.0, j - 10.0), j + 60, &shown);
            std::fprintf(stderr, "[ocr] %.0f s is read already%s\n", j, onTv ? " and on the TV" : ": showing it");
            if (!onTv) setPart(j);
            return false;
        }
        std::fprintf(stderr, "[ocr] the movie jumped to %.0f s: reading from there first\n", j);
        setPart(j);
        return true;
    };

    // Reads on from where the file is until a subtitle starts after `stopAt`, the end of the
    // file, or a jump. Returns 1 past stopAt, 0 at the end, -1 for a jump (or cancel).
    double lastAt = -1, readFrom = 0;
    std::chrono::steady_clock::time_point lastLook{};
    auto readOn = [&](double stopAt) -> int {
        while (!m_cancel) {
            if (av_read_frame(fmt, pkt) < 0) return 0;
            bool past = false;
            if (pkt->stream_index == ffIndex && pkt->pts != AV_NOPTS_VALUE) {
                const double at = pkt->pts * tb - offset;
                lastAt = std::max(lastAt, at);
                AVSubtitle sub{};
                int got = 0;
                if (avcodec_decode_subtitle2(dec, &sub, &got, pkt) >= 0 && got) {
                    const double start = at + sub.start_display_time / 1000.0;
                    const long long key = std::llround(start * 1000.0);
                    past = start > stopAt;
                    int sw = 0, sh = 0;
                    if (sub.num_rects == 0) {
                        std::lock_guard<std::mutex> lock(qm);
                        clears.insert(key);
                    } else if (!past && !events.count(key) && subtitlePicture(sub, src, sw, sh)) {
                        ++read;
                        Event ev;
                        ev.start = start;
                        // the end, when the subtitle says it (else: the next one's start); "forever"
                        // and similar nonsense counts as unknown
                        constexpr double kLongest = 60.0;
                        if (sub.end_display_time > sub.start_display_time &&
                            (sub.end_display_time - sub.start_display_time) / 1000.0 < kLongest)
                            ev.end = at + sub.end_display_time / 1000.0;
                        else if (pkt->duration > 0 && pkt->duration * tb < kLongest)
                            ev.end = start + pkt->duration * tb;
                        // Letters about 50 pixels high read best: DVD subtitles (480 / 576 lines) three
                        // times bigger, Blu-ray ones as they are on a 1080 line picture (a 4K one: half)
                        const int canvas = dec->height > 0 ? dec->height : videoHeight;
                        const float base = canvas > 0 && canvas <= 600 ? 3.0f
                                           : canvas > 0 ? std::clamp(1080.0f / canvas, 0.4f, 2.0f) : 1.0f;
                        {
                            std::lock_guard<std::mutex> lock(qm);
                            events[key] = std::move(ev);
                        }
                        bool jumped = false;
                        {
                            std::unique_lock<std::mutex> lock(qm);
                            while (!hasRoom.wait_for(lock, std::chrono::milliseconds(100),
                                                     [&] { return queue.size() < maxQueued || m_cancel; })) {
                                lock.unlock();
                                // (the workers are the slow part: this thread mostly waits here)
                                partReady();
                                jumped = jumped || takeJump();
                                lock.lock();
                            }
                            if (m_cancel) { avsubtitle_free(&sub); av_packet_unref(pkt); return -1; }
                            queue.push_back(Job{key, src, sw, sh, base});
                        }
                        hasJob.notify_one();
                        if (jumped) { avsubtitle_free(&sub); av_packet_unref(pkt); return -1; }
                    }
                    avsubtitle_free(&sub);
                }
            }
            av_packet_unref(pkt);
            // When the workers keep up, this thread never waits above: look now and then here too
            const auto now = std::chrono::steady_clock::now();
            if (now - lastLook > std::chrono::milliseconds(250)) {
                lastLook = now;
                partReady();
                if (takeJump()) return -1;
                std::lock_guard<std::mutex> lock(m_mutex);
                const float p = duration > 0 ? float(std::min(1.0, (readSoFar() + std::max(0.0, lastAt - readFrom)) / duration))
                                             : 0.0f;
                if (std::fabs(p - m_status.progress) > 0.01f) {
                    m_status.progress = p;
                    if (m_wake) m_wake();
                }
            }
            if (past) return 1;
        }
        return -1;
    };

    // The film is read stretch by stretch: the part to show first, then on to the end, then from
    // the start; a jump moves the reading there (what is read already is not read again).
    const bool inParts = from > 1.0 || (duration > 0 && duration > 720);
    double cursor = 0;
    if (inParts) {
        setPart(from);
        cursor = partLo;
    }
    double gapFrom = 0, gapTo = 0;
    while (!m_cancel && nextGap(cursor, gapFrom, gapTo)) {
        // a stretch at a time (the part to show first is one), so what is read is known as it goes
        gapTo = std::min(gapTo, !partShown && gapFrom < partHi ? partHi : gapFrom + kStretch);
        if (gapFrom > 0.5 && !seekTo(gapFrom)) {
            if (gapFrom == cursor && cursor > 0) { cursor = 0; continue; }  // can't seek: from the start
            break;
        }
        if (gapFrom <= 0.5) seekTo(0);
        readFrom = gapFrom;
        lastAt = -1;
        const double stretchBegan = seconds(began);
        const int r = readOn(gapTo);
        std::fprintf(stderr, "[ocr] read %.0f..%.0f s in %.1f s%s\n", gapFrom, std::max(gapFrom, lastAt),
                     seconds(began) - stretchBegan, r < 0 ? " (a jump)" : "");
        if (r == 0) {
            markRead(gapFrom, kForever);  // the end of the file
            cursor = 0;
        } else if (r == 1) {
            markRead(gapFrom, gapTo);
            cursor = gapTo;
        } else {
            markRead(gapFrom, std::max(gapFrom, lastAt));
            if (!partShown) cursor = partLo;  // a jump: there now
        }
        readFrom = 0;
        lastAt = -1;
    }
    allRead = true;
    const double readSeconds = seconds(began);
    // the workers finish what is left; the part may still be the first thing ready
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(qm);
            if (m_cancel || (queue.empty() && texts.size() >= events.size())) break;
        }
        takeJump();
        partReady();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    {
        std::lock_guard<std::mutex> lock(qm);
        fed = true;
    }
    hasJob.notify_all();
    hasRoom.notify_all();
    for (std::thread& t : workers) t.join();
    if (m_cancel) return;
    std::vector<Event> all;
    collect(0, -1, all);
    std::fprintf(stderr, "[ocr] %d picture(s), %zu read as text, %d worker(s), %.0f s (the file read in %.0f s, "
                         "the first part in %.0f s)\n",
                 read, all.size(), nWorkers, seconds(began), readSeconds, firstSeconds);
    if (all.empty()) return finish(false, "no text found");
    if (!writeSrt(std::move(all), output)) return finish(false, "can't save the text subtitles");
    finish(true, nullptr);
}
