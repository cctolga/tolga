#include "GlassGl.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cstdio>

#ifndef APIENTRY
#define APIENTRY
#endif

namespace {

// OpenGL 2+ functions (Windows' OpenGL library has 1.1 only), asked for by name
struct Gl {
    GLuint(APIENTRY* CreateShader)(GLenum);
    void(APIENTRY* ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    void(APIENTRY* CompileShader)(GLuint);
    void(APIENTRY* GetShaderiv)(GLuint, GLenum, GLint*);
    void(APIENTRY* GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void(APIENTRY* DeleteShader)(GLuint);
    GLuint(APIENTRY* CreateProgram)();
    void(APIENTRY* AttachShader)(GLuint, GLuint);
    void(APIENTRY* LinkProgram)(GLuint);
    void(APIENTRY* GetProgramiv)(GLuint, GLenum, GLint*);
    void(APIENTRY* GetProgramInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void(APIENTRY* DeleteProgram)(GLuint);
    void(APIENTRY* UseProgram)(GLuint);
    GLint(APIENTRY* GetUniformLocation)(GLuint, const char*);
    void(APIENTRY* Uniform1i)(GLint, GLint);
    void(APIENTRY* Uniform1f)(GLint, GLfloat);
    void(APIENTRY* Uniform2f)(GLint, GLfloat, GLfloat);
    void(APIENTRY* Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    void(APIENTRY* GenVertexArrays)(GLsizei, GLuint*);
    void(APIENTRY* BindVertexArray)(GLuint);
    void(APIENTRY* DeleteVertexArrays)(GLsizei, const GLuint*);
    void(APIENTRY* GenFramebuffers)(GLsizei, GLuint*);
    void(APIENTRY* BindFramebuffer)(GLenum, GLuint);
    void(APIENTRY* FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum(APIENTRY* CheckFramebufferStatus)(GLenum);
    void(APIENTRY* DeleteFramebuffers)(GLsizei, const GLuint*);
    void(APIENTRY* ActiveTexture)(GLenum);
    // OpenGL 2.1 (no gl_VertexID there: the triangle from a vertex buffer)
    void(APIENTRY* GenBuffers)(GLsizei, GLuint*);
    void(APIENTRY* BindBuffer)(GLenum, GLuint);
    void(APIENTRY* BufferData)(GLenum, ptrdiff_t, const void*, GLenum);
    void(APIENTRY* DeleteBuffers)(GLsizei, const GLuint*);
    void(APIENTRY* BindAttribLocation)(GLuint, GLuint, const char*);
    void(APIENTRY* VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    void(APIENTRY* EnableVertexAttribArray)(GLuint);
    void(APIENTRY* DisableVertexAttribArray)(GLuint);
} gl;
bool g_loaded = false;

template <class F>
bool load(F& fn, const char* name) {
    fn = reinterpret_cast<F>(SDL_GL_GetProcAddress(name));
    return fn != nullptr;
}

// a function by its core name, else as an extension has it (OpenGL 2.1: framebuffers from
// ARB_framebuffer_object, or EXT_framebuffer_object on older drivers)
template <class F>
bool loadAny(F& fn, const char* name, const char* ext) {
    return load(fn, name) || load(fn, ext);
}

bool loadGl(bool legacy) {
    if (g_loaded) return true;
    bool ok = true;
    ok &= load(gl.CreateShader, "glCreateShader");
    ok &= load(gl.ShaderSource, "glShaderSource");
    ok &= load(gl.CompileShader, "glCompileShader");
    ok &= load(gl.GetShaderiv, "glGetShaderiv");
    ok &= load(gl.GetShaderInfoLog, "glGetShaderInfoLog");
    ok &= load(gl.DeleteShader, "glDeleteShader");
    ok &= load(gl.CreateProgram, "glCreateProgram");
    ok &= load(gl.AttachShader, "glAttachShader");
    ok &= load(gl.LinkProgram, "glLinkProgram");
    ok &= load(gl.GetProgramiv, "glGetProgramiv");
    ok &= load(gl.GetProgramInfoLog, "glGetProgramInfoLog");
    ok &= load(gl.DeleteProgram, "glDeleteProgram");
    ok &= load(gl.UseProgram, "glUseProgram");
    ok &= load(gl.GetUniformLocation, "glGetUniformLocation");
    ok &= load(gl.Uniform1i, "glUniform1i");
    ok &= load(gl.Uniform1f, "glUniform1f");
    ok &= load(gl.Uniform2f, "glUniform2f");
    ok &= load(gl.Uniform4f, "glUniform4f");
    if (legacy) {
        ok &= load(gl.GenBuffers, "glGenBuffers");
        ok &= load(gl.BindBuffer, "glBindBuffer");
        ok &= load(gl.BufferData, "glBufferData");
        ok &= load(gl.DeleteBuffers, "glDeleteBuffers");
        ok &= load(gl.BindAttribLocation, "glBindAttribLocation");
        ok &= load(gl.VertexAttribPointer, "glVertexAttribPointer");
        ok &= load(gl.EnableVertexAttribArray, "glEnableVertexAttribArray");
        ok &= load(gl.DisableVertexAttribArray, "glDisableVertexAttribArray");
    } else {
        ok &= load(gl.GenVertexArrays, "glGenVertexArrays");
        ok &= load(gl.BindVertexArray, "glBindVertexArray");
        ok &= load(gl.DeleteVertexArrays, "glDeleteVertexArrays");
    }
    ok &= loadAny(gl.GenFramebuffers, "glGenFramebuffers", "glGenFramebuffersEXT");
    ok &= loadAny(gl.BindFramebuffer, "glBindFramebuffer", "glBindFramebufferEXT");
    ok &= loadAny(gl.FramebufferTexture2D, "glFramebufferTexture2D", "glFramebufferTexture2DEXT");
    ok &= loadAny(gl.CheckFramebufferStatus, "glCheckFramebufferStatus", "glCheckFramebufferStatusEXT");
    ok &= loadAny(gl.DeleteFramebuffers, "glDeleteFramebuffers", "glDeleteFramebuffersEXT");
    ok &= load(gl.ActiveTexture, "glActiveTexture");
    g_loaded = ok;
    return ok;
}

constexpr GLenum kFramebuffer = 0x8D40, kFramebufferBinding = 0x8CA6, kColor0 = 0x8CE0, kComplete = 0x8CD5,
                 kTexture0 = 0x84C0, kMirroredRepeat = 0x8370, kRgba8 = 0x8058, kArrayBuffer = 0x8892,
                 kStaticDraw = 0x88E4;

// one triangle over the whole target (no vertex buffer: from gl_VertexID)
const char* kVertex = R"(
out vec2 vUv;
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    vUv = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)";

// the same for OpenGL 2.1 (GLSL 1.20): the corners from a vertex buffer
const char* kVertexLegacy = R"(
attribute vec2 aPos;
varying vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";
constexpr GLuint kPosAttrib = 0;
bool g_legacy = false;  // OpenGL 2.1: GLSL 1.20, a vertex buffer, no vertex array object

// 9 taps of a gaussian in 5 linear samples, along uStep
const char* kBlur = R"(
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uTex;
uniform vec2 uStep;
void main() {
    vec3 c = texture(uTex, vUv).rgb * 0.2270270270;
    c += (texture(uTex, vUv + uStep * 1.3846153846).rgb + texture(uTex, vUv - uStep * 1.3846153846).rgb) * 0.3162162162;
    c += (texture(uTex, vUv + uStep * 3.2307692308).rgb + texture(uTex, vUv - uStep * 3.2307692308).rgb) * 0.0702702703;
    oColor = vec4(c, 1.0);
}
)";

// The glass itself (gl_FragCoord: framebuffer pixels, y up)
const char* kGlass = R"(
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uTex;    // blurred
uniform sampler2D uSharp;  // the same area, not blurred (the lens at the edge shows it bent)
uniform vec4 uRect;    // the bar: x0, y0, x1, y1 (pixels)
uniform vec4 uArea;    // where uTex's picture lies: x0, y0, x1, y1 (pixels)
uniform float uRadius; // corners (pixels)
uniform float uAlpha;  // fading with the controls
uniform float uLight;  // 1: Tolga's light look
uniform float uScale;  // pixels per point
uniform float uThick;  // 1: a denser tint (a panel with text in the look's colors)
float box(vec2 p, vec2 c, vec2 b, float r) {
    vec2 q = abs(p - c) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
void main() {
    vec2 p = gl_FragCoord.xy;
    vec2 c = (uRect.xy + uRect.zw) * 0.5, b = (uRect.zw - uRect.xy) * 0.5;
    float d = box(p, c, b, uRadius);            // < 0 inside
    float mask = clamp(0.5 - d, 0.0, 1.0);
    if (mask <= 0.0) discard;
    vec2 n = vec2(box(p + vec2(1.0, 0.0), c, b, uRadius) - box(p - vec2(1.0, 0.0), c, b, uRadius),
                  box(p + vec2(0.0, 1.0), c, b, uRadius) - box(p - vec2(0.0, 1.0), c, b, uRadius));
    n = dot(n, n) > 0.0 ? normalize(n) : vec2(0.0);
    // The lens, as Apple's Liquid Glass: near the edge the pane shows what lies a little beyond
    // it, drawn in, as a thick rounded rim of glass bends the light from outside towards the
    // middle; less blurred there, so lines behind are seen bending as they cross the edge (a
    // line rising to the right: to the left along the top, to the right along the bottom). Its
    // colors part a little, as light does through a prism.
    // (a wide band, as Apple's; at most most of the way to the middle on a small pane)
    float edge = min(38.0 * uScale, min(b.x, b.y) * 0.8);
    float t = clamp(1.0 + d / edge, 0.0, 1.0);  // 0 inside .. 1 at the edge
    // (outwards, the picture can't fold back on itself however strong: it is squeezed
    // towards the edge, never stretched; drawn in from at most 38 points out, inside the
    // 56-point margin copied)
    vec2 shift = n * (t * t) * edge;
    vec2 sp = p + shift;
    vec2 size = uArea.zw - uArea.xy;
    vec3 blurred = texture(uTex, (sp - uArea.xy) / size).rgb;
    vec2 cab = n * t * t * 0.8 * uScale;  // (red outwards, blue inwards)
    vec3 sharp = vec3(texture(uSharp, (sp + cab - uArea.xy) / size).r,
                      texture(uSharp, (sp - uArea.xy) / size).g,
                      texture(uSharp, (sp - cab - uArea.xy) / size).b);
    // The picture shows through nearly sharp, as through Apple's glass, so that lines are seen
    // bending at the edge (a frosted pane hid the bending); sharper towards the edge. The panels
    // a little softer inside than the bar: their text is over it.
    float sharpness = mix(uThick > 0.5 ? 0.30 : 0.40, 0.85, smoothstep(0.0, 0.9, t));
    vec3 col = mix(blurred, sharp, sharpness);
    // a little more color, then the look's tint
    float g = dot(col, vec3(0.299, 0.587, 0.114));
    col = mix(vec3(g), col, 1.25);
    // the tint, lighter at the very edge (the pane is clearest where it bends the light)
    float tint = 1.0 - 0.45 * smoothstep(0.5, 1.0, t);
    // A panel's tint follows what lies behind it, so its text stays readable while as much of the
    // picture shows as can: light look (dark text) - more white over a dark picture, little over a
    // bright one; dark look (light text) - little over a dark picture, more over a bright one.
    // (from the blurred picture alone: smooth, the lens and grain don't make it flicker)
    float behind = smoothstep(0.08, 0.55, dot(blurred, vec3(0.299, 0.587, 0.114)));
    float amount = uThick > 0.5 ? (uLight > 0.5 ? mix(0.30, 0.12, behind) : mix(0.22, 0.64, behind))
                                : (uLight > 0.5 ? 0.36 : 0.30);
    col = uLight > 0.5 ? mix(col, vec3(0.96, 0.96, 0.97), amount * tint) : mix(col, vec3(0.05, 0.05, 0.07), amount * tint) + 0.045;
    // light from above: the upper part a touch brighter
    float y = (p.y - uRect.y) / max(1.0, uRect.w - uRect.y);
    col += (uLight > 0.5 ? 0.03 : 0.05) * smoothstep(0.35, 1.0, y);
    // the rim: a thin bright line, strongest where the edge faces the light (up, a little left),
    // fainter on the opposite edge
    // (one point wide and faint: a bright two-point line made the bar look framed)
    float rim = clamp(1.0 - abs(d + 0.6 * uScale) / (0.7 * uScale), 0.0, 1.0);
    float facing = 0.25 + 0.75 * max(dot(n, normalize(vec2(-0.45, 0.9))), 0.0)
                 + 0.30 * max(dot(n, normalize(vec2(0.45, -0.9))), 0.0);
    col += rim * facing * (uLight > 0.5 ? 0.22 : 0.38);
    // the sheen inside the upper edge: a soft band of light that fades in a few points, brightest
    // towards the upper left
    float sheen = (1.0 - smoothstep(0.0, 7.0 * uScale, -d)) * pow(max(dot(n, normalize(vec2(-0.35, 0.94))), 0.0), 1.5);
    col += sheen * (uLight > 0.5 ? 0.16 : 0.22);
    oColor = vec4(clamp(col, 0.0, 1.0), mask * uAlpha);
}
)";

GLuint compile(GLenum type, const std::string& src, std::string& error) {
    const GLuint s = gl.CreateShader(type);
    const char* text = src.c_str();
    gl.ShaderSource(s, 1, &text, nullptr);
    gl.CompileShader(s);
    GLint ok = 0;
    gl.GetShaderiv(s, 0x8B81 /* GL_COMPILE_STATUS */, &ok);
    if (!ok) {
        char log[1024] = {};
        gl.GetShaderInfoLog(s, sizeof log, nullptr, log);
        error = std::string("glass shader: ") + log;
        gl.DeleteShader(s);
        return 0;
    }
    return s;
}

// The fragment shaders are written in GLSL 1.30; for 1.20 the few words that differ are put
// right: varying for in, gl_FragColor for the output, texture2D for texture.
std::string legacyFragment(const char* src) {
    std::string s = src;
    auto replace = [&](const std::string& from, const std::string& to) {
        for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size()))
            s.replace(at, from.size(), to);
    };
    replace("in vec2 vUv;", "varying vec2 vUv;");
    replace("out vec4 oColor;", "");
    return "#define texture texture2D\n#define oColor gl_FragColor\n" + s;
}

GLuint program(const std::string& head, const char* fragment, std::string& error) {
    const GLuint vs = compile(0x8B31 /* GL_VERTEX_SHADER */, head + (g_legacy ? kVertexLegacy : kVertex), error);
    if (!vs) return 0;
    const GLuint fs = compile(0x8B30 /* GL_FRAGMENT_SHADER */,
                              head + (g_legacy ? legacyFragment(fragment) : std::string(fragment)), error);
    if (!fs) {
        gl.DeleteShader(vs);
        return 0;
    }
    const GLuint p = gl.CreateProgram();
    gl.AttachShader(p, vs);
    gl.AttachShader(p, fs);
    if (g_legacy) gl.BindAttribLocation(p, kPosAttrib, "aPos");
    gl.LinkProgram(p);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);
    GLint linked = 0;
    gl.GetProgramiv(p, 0x8B82 /* GL_LINK_STATUS */, &linked);
    if (!linked) {
        char log[1024] = {};
        gl.GetProgramInfoLog(p, sizeof log, nullptr, log);
        error = std::string("glass link: ") + log;
        gl.DeleteProgram(p);
        return 0;
    }
    return p;
}

void setLinear(GLuint tex) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    // mirrored past its sides: the lens draws from up to 38 points beyond the pane, and where
    // that is past the window's edge (the bar sits 22 points above it) it shows the picture
    // reflected there, as glass would, not its last row smeared
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kMirroredRepeat);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kMirroredRepeat);
}

}  // namespace

bool GlassGl::init(const char* glslVersion, std::string& error) {
    // "#version 130" or newer: in/out and gl_VertexID; "#version 120" (OpenGL 2.1, older Intel
    // graphics): the same shaders in GLSL 1.20, the triangle from a vertex buffer
    const int version = glslVersion && std::strncmp(glslVersion, "#version ", 9) == 0 ? std::atoi(glslVersion + 9) : 0;
    if (version < 120) {
        error = "needs OpenGL 2.1";
        return false;
    }
    g_legacy = version < 130;
#ifdef _WIN32
    {
        const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        m_fragileResize = vendor && std::strstr(vendor, "Intel");
        // Older Intel drivers that only give OpenGL 2.1 (ig4icd64.dll 8.15.x) crash inside the
        // driver when the window goes full screen with the glass on, so those get no glass.
        // TOLGA_GLASS_FORCE=1 turns it on anyway, for testing.
        const char* force = std::getenv("TOLGA_GLASS_FORCE");
        if (m_fragileResize && g_legacy && !(force && std::strcmp(force, "1") == 0)) {
            error = "Intel graphics with OpenGL 2.1 on Windows: its driver crashes going full screen";
            return false;
        }
        if (m_fragileResize) std::fprintf(stderr, "[glass] Intel graphics on Windows: waits out size changes\n");
    }
#endif
    if (!loadGl(g_legacy)) {
        error = "OpenGL functions missing";
        return false;
    }
    const std::string head = std::string(glslVersion) + "\n";
    m_blur = program(head, kBlur, error);
    if (!m_blur) return false;
    m_glass = program(head, kGlass, error);
    if (!m_glass) {
        free();
        return false;
    }
    m_uBlurTex = gl.GetUniformLocation(m_blur, "uTex");
    m_uBlurStep = gl.GetUniformLocation(m_blur, "uStep");
    m_uTex = gl.GetUniformLocation(m_glass, "uTex");
    m_uSharp = gl.GetUniformLocation(m_glass, "uSharp");
    m_uRect = gl.GetUniformLocation(m_glass, "uRect");
    m_uArea = gl.GetUniformLocation(m_glass, "uArea");
    m_uRadius = gl.GetUniformLocation(m_glass, "uRadius");
    m_uAlpha = gl.GetUniformLocation(m_glass, "uAlpha");
    m_uLight = gl.GetUniformLocation(m_glass, "uLight");
    m_uScale = gl.GetUniformLocation(m_glass, "uScale");
    m_uThick = gl.GetUniformLocation(m_glass, "uThick");
    if (g_legacy) {
        const float corners[] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
        gl.GenBuffers(1, &m_vbo);
        gl.BindBuffer(kArrayBuffer, m_vbo);
        gl.BufferData(kArrayBuffer, sizeof corners, corners, kStaticDraw);
        gl.BindBuffer(kArrayBuffer, 0);
    } else {
        gl.GenVertexArrays(1, &m_vao);
    }
    return true;
}

void GlassGl::free() {
    if (!g_loaded) return;
    if (m_blur) gl.DeleteProgram(m_blur);
    if (m_glass) gl.DeleteProgram(m_glass);
    m_blur = m_glass = 0;
    if (m_vao) gl.DeleteVertexArrays(1, &m_vao);
    if (m_vbo) gl.DeleteBuffers(1, &m_vbo);
    m_vao = m_vbo = 0;
    for (Slot& s : m_slots) freeSlot(s);
}

void GlassGl::freeSlot(Slot& s) {
    if (s.fbo[0]) gl.DeleteFramebuffers(2, s.fbo);
    for (unsigned& t : s.tex)
        if (t) {
            GLuint id = t;
            glDeleteTextures(1, &id);
            t = 0;
        }
    if (s.copy) {
        GLuint id = s.copy;
        glDeleteTextures(1, &id);
    }
    s = Slot{};
}

bool GlassGl::targets(Slot& s, int w, int h) {
    if (w == s.w && h == s.h && s.fbo[0]) return true;
    if (!s.fbo[0]) {
        GLuint f[2] = {}, t[2] = {};
        gl.GenFramebuffers(2, f);
        glGenTextures(2, t);
        for (int i = 0; i < 2; ++i) {
            s.fbo[i] = f[i];
            s.tex[i] = t[i];
        }
    }
    for (int i = 0; i < 2; ++i) {
        setLinear(s.tex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, kRgba8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl.BindFramebuffer(kFramebuffer, s.fbo[i]);
        gl.FramebufferTexture2D(kFramebuffer, kColor0, GL_TEXTURE_2D, s.tex[i], 0);
        if (gl.CheckFramebufferStatus(kFramebuffer) != kComplete) return false;
    }
    s.w = w;
    s.h = h;
    return true;
}

bool GlassGl::settling() const { return m_fragileResize && SDL_GetTicks() < m_settleUntil.load() + 100; }

void GlassGl::draw(ImVec4 rect, float radius, float alpha, bool light, bool thick, bool measure, int slot,
                   ImVec2 displayPos, ImVec2 fbScale, int fbW, int fbH) {
    if (!ready() || alpha <= 0.0f || fbW <= 0 || fbH <= 0 || slot < 0 || slot >= kSlots) return;
    if (m_fragileResize) {
        if (fbW != m_lastFbW || fbH != m_lastFbH) {
            m_lastFbW = fbW;
            m_lastFbH = fbH;
            m_settleUntil = SDL_GetTicks() + 400;
        }
        if (SDL_GetTicks() < m_settleUntil) return;  // (the window is still changing size)
    }
    Slot& s = m_slots[slot];
    if (!s.copy) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        s.copy = tex;
    }
    GLint target = 0, vp[4] = {};
    glGetIntegerv(kFramebufferBinding, &target);
    glGetIntegerv(GL_VIEWPORT, vp);

    // the bar in framebuffer pixels (y up), and the area copied around it: a margin for the
    // blur and the lens to draw from
    const float sx = fbScale.x, sy = fbScale.y;
    const float x0 = (rect.x - displayPos.x) * sx, x1 = (rect.z - displayPos.x) * sx;
    const float y0 = float(fbH) - (rect.w - displayPos.y) * sy, y1 = float(fbH) - (rect.y - displayPos.y) * sy;
    const int margin = int(56.0f * sx);
    const int ax0 = std::max(0, int(std::floor(x0)) - margin), ay0 = std::max(0, int(std::floor(y0)) - margin);
    const int ax1 = std::min(fbW, int(std::ceil(x1)) + margin), ay1 = std::min(fbH, int(std::ceil(y1)) + margin);
    const int cw = ax1 - ax0, ch = ay1 - ay0;
    if (cw < 8 || ch < 8) return;

    // the video under it (already drawn into this framebuffer)
    gl.ActiveTexture(kTexture0);
    if (cw != s.copyW || ch != s.copyH) {
        setLinear(s.copy);
        glTexImage2D(GL_TEXTURE_2D, 0, kRgba8, cw, ch, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        s.copyW = cw;
        s.copyH = ch;
    }
    glBindTexture(GL_TEXTURE_2D, s.copy);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ax0, ay0, cw, ch);

    // blurred at an eighth of the size: a wide pass from the copy, then five more (a quarter
    // and four passes left bright lines behind the bar readable, IINA's are a soft wash)
    const int w = std::max(2, cw / 8), h = std::max(2, ch / 8);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    if (!targets(s, w, h)) {
        gl.BindFramebuffer(kFramebuffer, GLuint(target));
        glViewport(vp[0], vp[1], vp[2], vp[3]);
        return;
    }
    if (g_legacy) {
        // (ImGui's ResetRenderState after the glass sets its own buffer and attributes again)
        gl.BindBuffer(kArrayBuffer, m_vbo);
        gl.VertexAttribPointer(kPosAttrib, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        gl.EnableVertexAttribArray(kPosAttrib);
    } else {
        gl.BindVertexArray(m_vao);
    }
    gl.UseProgram(m_blur);
    gl.Uniform1i(m_uBlurTex, 0);
    glViewport(0, 0, w, h);
    auto pass = [&](GLuint from, int to, float stepX, float stepY) {
        gl.BindFramebuffer(kFramebuffer, s.fbo[to]);
        glBindTexture(GL_TEXTURE_2D, from);
        gl.Uniform2f(m_uBlurStep, stepX, stepY);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    pass(s.copy, 0, 5.0f / float(cw), 0.0f);
    pass(s.tex[0], 1, 0.0f, 1.0f / float(h));
    pass(s.tex[1], 0, 1.5f / float(w), 0.0f);
    pass(s.tex[0], 1, 0.0f, 1.5f / float(h));
    pass(s.tex[1], 0, 2.0f / float(w), 0.0f);
    pass(s.tex[0], 1, 0.0f, 2.0f / float(h));

    // how bright it is under the bar (its middle, without the margin): read every 8th frame,
    // a few hundred bytes
    if (measure && m_drawn++ % 8 == 0) {
        m_pixels.resize(size_t(w) * size_t(h) * 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, m_pixels.data());
        const int mx = std::min(w / 2, margin / 8), my = std::min(h / 2, margin / 8);
        double sum = 0.0;
        int n = 0;
        for (int y = my; y < h - my; ++y)
            for (int x = mx; x < w - mx; ++x) {
                const unsigned char* p = &m_pixels[(size_t(y) * size_t(w) + size_t(x)) * 4];
                sum += 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
                ++n;
            }
        if (n > 0) m_luma = float(sum / n / 255.0);
    }

    // the glass, over the bar only
    gl.BindFramebuffer(kFramebuffer, GLuint(target));
    glViewport(0, 0, fbW, fbH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(int(std::floor(x0)), int(std::floor(y0)), int(std::ceil(x1 - x0)) + 1, int(std::ceil(y1 - y0)) + 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl.UseProgram(m_glass);
    gl.ActiveTexture(kTexture0 + 1);
    glBindTexture(GL_TEXTURE_2D, s.copy);  // (the copy: not blurred)
    gl.ActiveTexture(kTexture0);
    glBindTexture(GL_TEXTURE_2D, s.tex[1]);
    gl.Uniform1i(m_uTex, 0);
    gl.Uniform1i(m_uSharp, 1);
    // A side that lies on the window's edge (the panels) gets no lens, rim or sheen: the shape
    // goes on past the window there, so only the side facing the video bends the picture (at
    // the window's edge the lens drew from outside what was copied and showed as a band).
    const float past = 200.0f * sx;
    gl.Uniform4f(m_uRect, x0 <= 1.0f ? x0 - past : x0, y0 <= 1.0f ? y0 - past : y0,
                 x1 >= float(fbW) - 1.0f ? x1 + past : x1, y1 >= float(fbH) - 1.0f ? y1 + past : y1);
    gl.Uniform4f(m_uArea, float(ax0), float(ay0), float(ax1), float(ay1));
    gl.Uniform1f(m_uRadius, radius * sx);
    gl.Uniform1f(m_uAlpha, alpha);
    gl.Uniform1f(m_uLight, light ? 1.0f : 0.0f);
    gl.Uniform1f(m_uScale, sx);
    gl.Uniform1f(m_uThick, thick ? 1.0f : 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (g_legacy) {
        gl.DisableVertexAttribArray(kPosAttrib);
        gl.BindBuffer(kArrayBuffer, 0);
    }

    glViewport(vp[0], vp[1], vp[2], vp[3]);  // (ImGui's own state: its ResetRenderState after this)
}
