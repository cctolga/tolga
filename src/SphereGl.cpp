#include "SphereGl.h"
#include <SDL3/SDL.h>
#if defined(TOLGA_IOS)
#include <OpenGLES/ES3/gl.h>   // (the iPhone: OpenGL ES 3, "#version 300 es")
#else
#include <SDL3/SDL_opengl.h>
#endif
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef APIENTRY
#define APIENTRY
#endif

namespace {
constexpr int kParticles = 160000;  // the most drawn (a big window); fewer in a small one

// OpenGL 2+ functions: not in every system's OpenGL library (Windows has 1.1 there), so asked
// for by name
using GLsizeiptr_ = std::ptrdiff_t;
struct Gl {
    GLuint(APIENTRY* CreateShader)(GLenum);
    void(APIENTRY* ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    void(APIENTRY* CompileShader)(GLuint);
    void(APIENTRY* GetShaderiv)(GLuint, GLenum, GLint*);
    void(APIENTRY* GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void(APIENTRY* DeleteShader)(GLuint);
    GLuint(APIENTRY* CreateProgram)();
    void(APIENTRY* AttachShader)(GLuint, GLuint);
    void(APIENTRY* BindAttribLocation)(GLuint, GLuint, const char*);
    void(APIENTRY* LinkProgram)(GLuint);
    void(APIENTRY* GetProgramiv)(GLuint, GLenum, GLint*);
    void(APIENTRY* GetProgramInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    void(APIENTRY* DeleteProgram)(GLuint);
    void(APIENTRY* UseProgram)(GLuint);
    GLint(APIENTRY* GetUniformLocation)(GLuint, const char*);
    void(APIENTRY* Uniform1f)(GLint, GLfloat);
    void(APIENTRY* Uniform2f)(GLint, GLfloat, GLfloat);
    void(APIENTRY* Uniform3f)(GLint, GLfloat, GLfloat, GLfloat);
    void(APIENTRY* Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    void(APIENTRY* Uniform3fv)(GLint, GLsizei, const GLfloat*);
    void(APIENTRY* Uniform4fv)(GLint, GLsizei, const GLfloat*);
    void(APIENTRY* GenVertexArrays)(GLsizei, GLuint*);
    void(APIENTRY* BindVertexArray)(GLuint);
    void(APIENTRY* DeleteVertexArrays)(GLsizei, const GLuint*);
    void(APIENTRY* GenBuffers)(GLsizei, GLuint*);
    void(APIENTRY* BindBuffer)(GLenum, GLuint);
    void(APIENTRY* BufferData)(GLenum, GLsizeiptr_, const void*, GLenum);
    void(APIENTRY* DeleteBuffers)(GLsizei, const GLuint*);
    void(APIENTRY* EnableVertexAttribArray)(GLuint);
    void(APIENTRY* VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
} gl;
bool g_loaded = false;

template <class F>
bool load(F& fn, const char* name) {
    fn = reinterpret_cast<F>(SDL_GL_GetProcAddress(name));
    return fn != nullptr;
}

bool loadGl() {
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
    ok &= load(gl.BindAttribLocation, "glBindAttribLocation");
    ok &= load(gl.LinkProgram, "glLinkProgram");
    ok &= load(gl.GetProgramiv, "glGetProgramiv");
    ok &= load(gl.GetProgramInfoLog, "glGetProgramInfoLog");
    ok &= load(gl.DeleteProgram, "glDeleteProgram");
    ok &= load(gl.UseProgram, "glUseProgram");
    ok &= load(gl.GetUniformLocation, "glGetUniformLocation");
    ok &= load(gl.Uniform1f, "glUniform1f");
    ok &= load(gl.Uniform2f, "glUniform2f");
    ok &= load(gl.Uniform3f, "glUniform3f");
    ok &= load(gl.Uniform4f, "glUniform4f");
    ok &= load(gl.Uniform3fv, "glUniform3fv");
    ok &= load(gl.Uniform4fv, "glUniform4fv");
    ok &= load(gl.GenVertexArrays, "glGenVertexArrays");
    ok &= load(gl.BindVertexArray, "glBindVertexArray");
    ok &= load(gl.DeleteVertexArrays, "glDeleteVertexArrays");
    ok &= load(gl.GenBuffers, "glGenBuffers");
    ok &= load(gl.BindBuffer, "glBindBuffer");
    ok &= load(gl.BufferData, "glBufferData");
    ok &= load(gl.DeleteBuffers, "glDeleteBuffers");
    ok &= load(gl.EnableVertexAttribArray, "glEnableVertexAttribArray");
    ok &= load(gl.VertexAttribPointer, "glVertexAttribPointer");
    g_loaded = ok;
    return ok;
}

// The same folds as MusicSphere::render, per particle (keep the two alike)
const char* kVertex = R"(
in vec4 aBase;   // xyz: on the unit sphere, w: the membrane's thickness
in float aDust;  // dust: its distance from the middle (0: membrane)
out vec4 vColor;
uniform float uFlow, uRot, uLevel, uRadius, uPointSize, uAlpha, uDustAlpha;
uniform vec2 uCenter;
uniform vec4 uDisplay;  // ImGui's display: x, y, width, height (points)
uniform vec3 uColor;
uniform vec4 uWaveA[9]; // direction, frequency
uniform vec3 uWaveB[9]; // phase, speed, weight
void main() {
    vec3 p = aBase.xyz;
    float r;
    float t = uFlow;
    if (aDust > 0.0) {
        r = aDust;
        vColor = vec4(90.0 / 255.0, 100.0 / 255.0, 115.0 / 255.0, uDustAlpha);
    } else {
        // swirl along the surface (the particles bunch into lines), then crumple it
        float k = 0.30 * (1.0 + 0.2 * uLevel);
        vec3 w = vec3(sin(p.y * 3.1 + t * 0.21) + sin(p.z * 5.7 - t * 0.17) * 0.5,
                      sin(p.z * 2.9 - t * 0.19) + sin(p.x * 6.1 + t * 0.23) * 0.5,
                      sin(p.x * 3.3 + t * 0.20) + sin(p.y * 5.3 - t * 0.15) * 0.5);
        vec3 v = vec3(sin(p.y * 7.3 + p.z * 2.1 + t * 0.31),
                      sin(p.z * 6.7 + p.x * 1.7 - t * 0.27),
                      sin(p.x * 7.9 + p.y * 2.3 + t * 0.29));
        p = normalize(p + (w + v * 0.45) * k);
        float h = 0.0;
        for (int i = 0; i < 9; ++i)
            h += uWaveB[i].z * (0.5 - abs(sin(dot(uWaveA[i].xyz, p) * uWaveA[i].w + uWaveB[i].x + uWaveB[i].y * t)));
        r = 1.0 + 0.07 * (1.0 + 0.5 * uLevel) * h + aBase.w;
        vColor = vec4(uColor, uAlpha);
    }
    p *= r;
    float cr = cos(uRot), sr = sin(uRot);
    float x2 = p.x * cr + p.z * sr, z2 = -p.x * sr + p.z * cr;
    float y2 = p.y * 0.9393727 - z2 * 0.3428978;  // tilted 0.35 rad
    vec2 pt = uCenter + vec2(x2, y2) * uRadius;
    gl_Position = vec4((pt.x - uDisplay.x) / uDisplay.z * 2.0 - 1.0, 1.0 - (pt.y - uDisplay.y) / uDisplay.w * 2.0, 0.0, 1.0);
    gl_PointSize = aDust > 0.0 ? uPointSize * 0.75 : uPointSize;
}
)";
const char* kFragment = R"(
#ifdef GL_ES
precision mediump float;
#endif
in vec4 vColor;
out vec4 oColor;
void main() { oColor = vColor; }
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
        error = std::string(type == 0x8B31 ? "vertex" : "fragment") + " shader: " + log;
        gl.DeleteShader(s);
        return 0;
    }
    return s;
}
}  // namespace

bool SphereGl::init(const char* glslVersion, std::string& error) {
    // "#version 130" or newer: in/out, gl_PointSize and vertex arrays
    if (!glslVersion || std::strncmp(glslVersion, "#version ", 9) != 0 || std::atoi(glslVersion + 9) < 130) {
        error = "needs OpenGL 3";
        return false;
    }
    if (!loadGl()) {
        error = "OpenGL functions missing";
        return false;
    }
    m_es = std::strstr(glslVersion, " es") != nullptr;   // OpenGL ES: the point size is always the shader's
    const std::string head = std::string(glslVersion) + "\n";
    const GLuint vs = compile(0x8B31 /* GL_VERTEX_SHADER */, head + kVertex, error);
    if (!vs) return false;
    const GLuint fs = compile(0x8B30 /* GL_FRAGMENT_SHADER */, head + kFragment, error);
    if (!fs) {
        gl.DeleteShader(vs);
        return false;
    }
    m_prog = gl.CreateProgram();
    gl.AttachShader(m_prog, vs);
    gl.AttachShader(m_prog, fs);
    gl.BindAttribLocation(m_prog, 0, "aBase");
    gl.BindAttribLocation(m_prog, 1, "aDust");
    gl.LinkProgram(m_prog);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);
    GLint linked = 0;
    gl.GetProgramiv(m_prog, 0x8B82 /* GL_LINK_STATUS */, &linked);
    if (!linked) {
        char log[1024] = {};
        gl.GetProgramInfoLog(m_prog, sizeof log, nullptr, log);
        error = std::string("link: ") + log;
        gl.DeleteProgram(m_prog);
        m_prog = 0;
        return false;
    }
    m_uFlow = gl.GetUniformLocation(m_prog, "uFlow");
    m_uRot = gl.GetUniformLocation(m_prog, "uRot");
    m_uLevel = gl.GetUniformLocation(m_prog, "uLevel");
    m_uCenter = gl.GetUniformLocation(m_prog, "uCenter");
    m_uRadius = gl.GetUniformLocation(m_prog, "uRadius");
    m_uDisplay = gl.GetUniformLocation(m_prog, "uDisplay");
    m_uColor = gl.GetUniformLocation(m_prog, "uColor");
    m_uPointSize = gl.GetUniformLocation(m_prog, "uPointSize");
    m_uAlpha = gl.GetUniformLocation(m_prog, "uAlpha");
    m_uDustAlpha = gl.GetUniformLocation(m_prog, "uDustAlpha");
    m_uWaveA = gl.GetUniformLocation(m_prog, "uWaveA");
    m_uWaveB = gl.GetUniformLocation(m_prog, "uWaveB");

    // the particles, once: 5 floats each (x, y, z, thickness, dust)
    const MusicSphere model(kParticles);
    std::vector<float> data;
    data.reserve(model.particles().size() * 5);
    for (const MusicSphere::Particle& p : model.particles()) data.insert(data.end(), {p.x, p.y, p.z, p.th, p.dr});
    m_count = int(model.particles().size());
    for (int i = 0; i < MusicSphere::kWaves; ++i) {
        const MusicSphere::Wave& w = model.waves()[i];
        const float a[4] = {w.x, w.y, w.z, w.f}, b[3] = {w.p, w.w, w.a};
        std::copy(a, a + 4, m_waveA + i * 4);
        std::copy(b, b + 3, m_waveB + i * 3);
    }
    gl.GenVertexArrays(1, &m_vao);
    gl.BindVertexArray(m_vao);
    gl.GenBuffers(1, &m_vbo);
    gl.BindBuffer(0x8892 /* GL_ARRAY_BUFFER */, m_vbo);
    gl.BufferData(0x8892, GLsizeiptr_(data.size() * sizeof(float)), data.data(), 0x88E4 /* GL_STATIC_DRAW */);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 5 * sizeof(float), nullptr);
    gl.EnableVertexAttribArray(1);
    gl.VertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 5 * sizeof(float), reinterpret_cast<const void*>(4 * sizeof(float)));
    gl.BindVertexArray(0);
    gl.BindBuffer(0x8892, 0);
    while (glGetError() != GL_NO_ERROR) {}
    return true;
}

void SphereGl::free() {
    if (!g_loaded) return;
    if (m_vbo) gl.DeleteBuffers(1, &m_vbo);
    if (m_vao) gl.DeleteVertexArrays(1, &m_vao);
    if (m_prog) gl.DeleteProgram(m_prog);
    m_vbo = m_vao = m_prog = 0;
}

void SphereGl::draw(const SphereParams& p, ImVec2 displayPos, ImVec2 displaySize, ImVec2 fbScale) {
    if (!m_prog || displaySize.x <= 0 || displaySize.y <= 0) return;
    // As many particles as keep the same grain at this size (30000 at a radius of 175 points:
    // the preview it was tuned on), each a translucent dot of about 1.2 points
    const float s = p.radius / 175.0f;
    // (TOLGA_SPHERE_POINTS: a fixed count instead, to compare)
    static const int fixedCount = [] { const char* v = std::getenv("TOLGA_SPHERE_POINTS"); return v ? std::atoi(v) : 0; }();
    const int count = fixedCount > 0 ? std::min(fixedCount, m_count) : std::clamp(int(30000.0f * s * s), 20000, m_count);
    glDisable(GL_SCISSOR_TEST);
    if (!m_es) glEnable(0x8642 /* GL_PROGRAM_POINT_SIZE: the size from the vertex shader */);
    gl.UseProgram(m_prog);
    gl.Uniform1f(m_uFlow, p.flow);
    gl.Uniform1f(m_uRot, p.rot);
    gl.Uniform1f(m_uLevel, p.level);
    gl.Uniform2f(m_uCenter, p.cx, p.cy);
    gl.Uniform1f(m_uRadius, p.radius);
    gl.Uniform4f(m_uDisplay, displayPos.x, displayPos.y, displaySize.x, displaySize.y);
    gl.Uniform3f(m_uColor, p.r, p.g, p.b);
    gl.Uniform1f(m_uPointSize, std::max(1.0f, 1.2f * fbScale.x));
    gl.Uniform1f(m_uAlpha, p.alpha);
    gl.Uniform1f(m_uDustAlpha, 0.35f);
    gl.Uniform4fv(m_uWaveA, MusicSphere::kWaves, m_waveA);
    gl.Uniform3fv(m_uWaveB, MusicSphere::kWaves, m_waveB);
    gl.BindVertexArray(m_vao);
    glDrawArrays(GL_POINTS, 0, count);
    gl.BindVertexArray(0);
    // (ImGui's state comes back with the ResetRenderState callback after this one)
}
