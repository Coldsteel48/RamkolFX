// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#pragma once

#include <cstdint>

#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace ramkolfx
{

// Makes the calling thread flush denormal floats to zero. The EQ and bass
// biquads and the convolvers keep feedback state that decays into the
// denormal range in silence, where x86 arithmetic can be 10-100x slower and
// shows up as CPU spikes in the realtime callback.
//
// The setting is per thread and sticks, so it's applied once per thread on
// the first call - cheap enough to call at the top of every process
// callback, which is how the daemon uses it: PipeWire owns the data thread
// and doesn't say which one will run a stream's callback.
inline void EnableFlushDenormalsOnThisThread()
{
    thread_local bool bDone = false;
    if (bDone)
    {
        return;
    }
    bDone = true;

#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64)
    // FTZ (bit 15) flushes denormal results, DAZ (bit 6) treats denormal
    // inputs as zero.
    _mm_setcsr(_mm_getcsr() | 0x8040u);
#elif defined(__aarch64__)
    // FPCR.FZ (bit 24).
    std::uint64_t Fpcr = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(Fpcr));
    Fpcr |= (std::uint64_t{1} << 24);
    __asm__ __volatile__("msr fpcr, %0" : : "r"(Fpcr));
#endif
}

} // namespace ramkolfx
