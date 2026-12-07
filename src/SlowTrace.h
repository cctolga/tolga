#pragma once
// TOLGA_TRACE=1: a step that took 40 ms or more is written to the trace ("slow: <what> N ms"),
// to find what holds up a frame (one start-up frame on an old Windows laptop took 31 s).
#include <SDL3/SDL_timer.h>

namespace appint { void trace(const char* fmt, ...); }

struct SlowTrace {
    explicit SlowTrace(const char* what) : m_what(what), m_t0(SDL_GetTicksNS()) {}
    ~SlowTrace() {
        const double ms = (SDL_GetTicksNS() - m_t0) / 1e6;
        if (ms >= 40) appint::trace("slow: %s %.0f ms", m_what, ms);
    }
    SlowTrace(const SlowTrace&) = delete;
    SlowTrace& operator=(const SlowTrace&) = delete;
private:
    const char* m_what;
    Uint64 m_t0;
};
