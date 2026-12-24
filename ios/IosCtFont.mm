#include "IosCtFont.h"

#include "imgui.h"
#include "imgui_internal.h"

#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// the font at size 1 (src->FontLoaderData); the font at each baked size is made from it
CTFontRef sourceFont(ImFontConfig* src) { return static_cast<CTFontRef>(src->FontLoaderData); }

// the character as UTF-16 (one unit, or a surrogate pair): its count
int utf16(unsigned int cp, UniChar out[2]) {
    if (cp < 0x10000) {
        out[0] = UniChar(cp);
        return 1;
    }
    cp -= 0x10000;
    out[0] = UniChar(0xD800 + (cp >> 10));
    out[1] = UniChar(0xDC00 + (cp & 0x3FF));
    return 2;
}

CGGlyph glyphOf(CTFontRef font, unsigned int cp) {
    UniChar ch[2];
    CGGlyph g[2] = {0, 0};
    const int n = utf16(cp, ch);
    if (!CTFontGetGlyphsForCharacters(font, ch, g, n)) return 0;
    return g[0];
}

// the size ImGui's layout uses, and how much finer the picture is drawn (the screen's scale)
float layoutScale(ImFontConfig* src, ImFontBaked* baked) {
    const float ref = baked->OwnerFont->Sources[0]->SizePixels;
    return (ref != 0.0f && src->SizePixels != 0.0f ? src->SizePixels / ref : 1.0f) * src->ExtraSizeScale;
}
float density(ImFontConfig* src, ImFontBaked* baked) { return src->RasterizerDensity * baked->RasterizerDensity; }

bool fontSrcInit(ImFontAtlas*, ImFontConfig* src) {
    CFStringRef name = CFStringCreateWithCString(nullptr, src->Name, kCFStringEncodingUTF8);
    CTFontRef font = name ? CTFontCreateWithName(name, 1.0, nullptr) : nullptr;
    if (name) CFRelease(name);
    if (!font) return false;
    src->FontLoaderData = const_cast<void*>(static_cast<const void*>(font));
    const float ref = src->DstFont->Sources[0]->SizePixels;
    if (src->MergeMode && src->SizePixels == 0.0f) src->SizePixels = ref;
    std::fprintf(stderr, "[ios] font %s: drawn by iOS (CoreText), letter by letter as they are needed\n", src->Name);
    return true;
}

void fontSrcDestroy(ImFontAtlas*, ImFontConfig* src) {
    if (src->FontLoaderData) CFRelease(sourceFont(src));
    src->FontLoaderData = nullptr;
}

bool fontSrcContainsGlyph(ImFontAtlas*, ImFontConfig* src, ImWchar cp) {
    return sourceFont(src) && glyphOf(sourceFont(src), cp) != 0;
}

// a baked size: the font at the size its letters are drawn at (stored in the baked data)
bool fontBakedInit(ImFontAtlas*, ImFontConfig* src, ImFontBaked* baked, void* data) {
    const CGFloat px = CGFloat(baked->Size * layoutScale(src, baked) * density(src, baked));
    CTFontRef sized = CTFontCreateCopyWithAttributes(sourceFont(src), px > 0 ? px : 1.0, nullptr, nullptr);
    std::memcpy(data, &sized, sizeof sized);
    if (!src->MergeMode && sized) {   // (merged here: the line's height is the main font's)
        const float d = density(src, baked);
        baked->Ascent = std::ceil(float(CTFontGetAscent(sized)) / d);
        baked->Descent = -std::ceil(float(CTFontGetDescent(sized)) / d);   // (ImGui's is below 0)
    }
    return sized != nullptr;
}

void fontBakedDestroy(ImFontAtlas*, ImFontConfig*, ImFontBaked*, void* data) {
    CTFontRef sized = nullptr;
    std::memcpy(&sized, data, sizeof sized);
    if (sized) CFRelease(sized);
}

bool fontBakedLoadGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* data, ImWchar cp,
                        ImFontGlyph* out, float* outAdvance) {
    CTFontRef font = nullptr;
    std::memcpy(&font, data, sizeof font);
    if (!font) return false;
    const CGGlyph g = glyphOf(font, cp);
    if (!g) return false;
    const float d = density(src, baked);
    CGSize adv{};
    CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &g, &adv, 1);
    const float advance = float(adv.width) / d;
    if (outAdvance) {   // (its width only)
        *outAdvance = advance;
        return true;
    }
    out->Codepoint = cp;
    out->AdvanceX = advance;

    // its box in pixels (CoreText's y goes up from the baseline), a pixel more around it for the
    // edge's softening
    const CGRect box = CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, &g, nullptr, 1);
    if (CGRectIsEmpty(box)) return true;   // (a space: nothing to draw)
    const int x0 = int(std::floor(box.origin.x)) - 1, y0 = int(std::floor(box.origin.y)) - 1;
    const int x1 = int(std::ceil(box.origin.x + box.size.width)) + 1, y1 = int(std::ceil(box.origin.y + box.size.height)) + 1;
    const int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return true;

    const ImFontAtlasRectId pack = ImFontAtlasPackAddRect(atlas, w, h);
    if (pack == ImFontAtlasRectId_Invalid) return false;
    ImTextureRect* r = ImFontAtlasPackGetRect(atlas, pack);

    // drawn into a coverage-only picture (its first row is the top), the glyph moved so its box
    // starts at the picture's corner
    std::vector<unsigned char> pixels(size_t(w) * size_t(h), 0);
    CGContextRef ctx = CGBitmapContextCreate(pixels.data(), size_t(w), size_t(h), 8, size_t(w), nullptr, kCGImageAlphaOnly);
    if (!ctx) return false;
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetAllowsFontSmoothing(ctx, false);
    CGContextSetShouldSmoothFonts(ctx, false);
    const CGPoint at = CGPointMake(CGFloat(-x0), CGFloat(-y0));
    CTFontDrawGlyphs(font, &g, &at, 1, ctx);
    CGContextRelease(ctx);

    // where it goes from the text's position: x right of it; y down from the line's top, its
    // baseline at the main font's ascent
    const float ascent = std::round(baked->Ascent);
    out->X0 = float(x0) / d;
    out->Y0 = ascent - float(y1) / d;
    out->X1 = out->X0 + float(w) / d;
    out->Y1 = out->Y0 + float(h) / d;
    out->Visible = true;
    out->PackId = pack;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out, r, pixels.data(), ImTextureFormat_Alpha8, w);
    return true;
}

}  // namespace

const ImFontLoader* iosCoreTextFontLoader() {
    static ImFontLoader loader = [] {
        ImFontLoader l;
        l.Name = "CoreText";
        l.FontSrcInit = fontSrcInit;
        l.FontSrcDestroy = fontSrcDestroy;
        l.FontSrcContainsGlyph = fontSrcContainsGlyph;
        l.FontBakedInit = fontBakedInit;
        l.FontBakedDestroy = fontBakedDestroy;
        l.FontBakedLoadGlyph = fontBakedLoadGlyph;
        l.FontBakedSrcLoaderDataSize = sizeof(CTFontRef);
        return l;
    }();
    return &loader;
}

bool iosCoreTextFontExists(const char* postScriptName) {
    CFStringRef name = CFStringCreateWithCString(nullptr, postScriptName, kCFStringEncodingUTF8);
    if (!name) return false;
    CTFontRef font = CTFontCreateWithName(name, 12.0, nullptr);
    bool same = false;
    if (font) {
        CFStringRef real = CTFontCopyPostScriptName(font);
        same = real && CFStringCompare(real, name, 0) == kCFCompareEqualTo;
        if (real) CFRelease(real);
        CFRelease(font);
    }
    CFRelease(name);
    return same;
}
