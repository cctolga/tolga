#pragma once
// Letters drawn by iOS itself (CoreText), for ImGui: a font source with no font file, its glyphs
// made as they are needed. For a system font ImGui's reader (stb_truetype) can't read: iOS 27's
// PingFang, the Chinese font, keeps its outlines in Apple's newer "hvgl" form.

struct ImFontLoader;

// The loader for ImFontConfig::FontLoader; the config's Name is the font's PostScript name
// ("PingFangSC-Regular"). Merged into a font, as a source of its own.
const ImFontLoader* iosCoreTextFontLoader();
// Whether CoreText has that font on this device, under that very name
bool iosCoreTextFontExists(const char* postScriptName);
