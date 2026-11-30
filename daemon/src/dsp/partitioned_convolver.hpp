// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#pragma once

#include <vector>

#include <kiss_fftr.h>

#include "ramkolfx/types.hpp"

namespace ramkolfx
{

// Single-partition overlap-save FFT convolver (KissFFT-backed). Used by
// BinauralStage to convolve each virtual loudspeaker feed against an HRIR.
// Measured HRTF filters are a few hundred taps - short enough that one FFT
// block per BlockSamples of new input is plenty, without the added
// bookkeeping of a full multi-partition frequency-domain delay line.
//
// Processes a fixed BlockSamples new input samples per internal FFT step
// (chosen small to keep added latency low, ~2-3 ms at 48 kHz) regardless
// of the caller's block size: ProcessAccumulate() queues input/output
// across calls via pre-allocated ring buffers, so it's safe to call from
// the realtime thread with any Frames count once Load() has run.
class PartitionedConvolver
{
public:
    PartitionedConvolver();
    ~PartitionedConvolver();

    PartitionedConvolver(const PartitionedConvolver&) = delete;
    PartitionedConvolver& operator=(const PartitionedConvolver&) = delete;

    // One-time setup: sizes the FFT from the filter length, transforms the
    // (zero-padded) filter into the frequency domain, and allocates every
    // buffer ProcessAccumulate() touches. Not realtime-safe - call once,
    // before the stage owning this convolver starts processing audio.
    void Load(const float* Taps, uint32 TapCount);

    // Realtime-safe once Load() has run: convolves Frames of mono Input
    // against the loaded filter and ADDS the result into Output (so
    // callers can sum several convolvers' contributions without a
    // separate mix pass - Output is not cleared first). No allocation.
    void ProcessAccumulate(const float* Input, float* Output, uint32 Frames);

    // New input samples consumed per internal FFT block. Fixed rather
    // than derived from the filter length: keeps added latency small and
    // predictable regardless of which SOFA file is loaded.
    static constexpr uint32 BlockSamples = 128;

private:
    void RunOneBlock();

    uint32 FftSize = 0;

    kiss_fftr_cfg ForwardPlan = nullptr;
    kiss_fftr_cfg InversePlan = nullptr;

    std::vector<kiss_fft_cpx> FilterFreq; // FftSize/2+1

    // Sliding time-domain analysis window: the last FftSize input samples.
    std::vector<float> Window;

    std::vector<kiss_fft_cpx> FreqScratch; // FftSize/2+1
    std::vector<float> TimeScratch;        // FftSize

    // Input accumulated since the last full block; drained by RunOneBlock.
    std::vector<float> PendingInput;
    uint32 PendingInputCount = 0;

    // Valid convolution output produced by RunOneBlock, not yet handed to
    // a caller.
    std::vector<float> PendingOutput;
    uint32 PendingOutputStart = 0;
    uint32 PendingOutputCount = 0;
};

// Several mono inputs convolved against their own left and right filters,
// summed into one left and one right output - what BinauralStage needs for
// its virtual speakers (and BinauralVoice for its single source), done with
// far fewer FFTs than one PartitionedConvolver per input and ear:
//
//   - each input is transformed forward once per block, and that spectrum is
//     used for both ears (instead of once per ear);
//   - the per-ear products are summed in the frequency domain, so only one
//     inverse transform per ear is needed, not one per input and ear.
//
// For N inputs that's N + 2 FFTs per block instead of 4N. Convolution is
// linear, so the result equals the sum of N separate PartitionedConvolver
// outputs (up to float rounding), with the same block framing and latency.
//
// Same overlap-save scheme and the same BlockSamples as PartitionedConvolver;
// one FFT size, big enough for the longest filter, serves every input.
class ConvolverBank
{
public:
    ConvolverBank();
    ~ConvolverBank();

    ConvolverBank(const ConvolverBank&) = delete;
    ConvolverBank& operator=(const ConvolverBank&) = delete;

    // One-time setup, not realtime-safe. LeftFilters[i] and RightFilters[i]
    // are input i's taps for each ear; both lists must have the same,
    // non-zero length (the input count), and no filter may be empty.
    void Load(const std::vector<std::vector<float>>& LeftFilters,
              const std::vector<std::vector<float>>& RightFilters);

    // Realtime-safe once Load() has run. Inputs[i] points at Frames mono
    // samples for input i. ADDS the convolved sums into OutLeft/OutRight
    // (not cleared first), like PartitionedConvolver::ProcessAccumulate.
    void ProcessAccumulate(const float* const* Inputs, float* OutLeft, float* OutRight, uint32 Frames);

    // Continues Previous's input stream: copies its recent input history and
    // block framing so this bank (loaded with different filters) doesn't
    // start from silence when swapped in - the first output blocks convolve
    // the real preceding audio instead of zeros, and the block boundaries
    // stay where the outgoing bank had them. Previous's already-computed
    // pending output (made with its own filters) is carried over too, so the
    // swap adds no latency gap. Both banks must have the same input count
    // and be loaded; otherwise this does nothing. Realtime-safe (no
    // allocation); not thread-safe against either bank's ProcessAccumulate.
    void InheritInputStream(const ConvolverBank& Previous);

private:
    void RunOneBlock();

    uint32 InputCount = 0;
    uint32 FftSize = 0;
    uint32 FreqBins = 0;

    kiss_fftr_cfg ForwardPlan = nullptr;
    kiss_fftr_cfg InversePlan = nullptr;

    // InputCount * FreqBins each, input-major.
    std::vector<kiss_fft_cpx> FilterFreqLeft;
    std::vector<kiss_fft_cpx> FilterFreqRight;

    // InputCount * FftSize: each input's sliding analysis window.
    std::vector<float> Windows;
    // InputCount * BlockSamples: input collected for the next block.
    std::vector<float> PendingInput;

    std::vector<kiss_fft_cpx> InputFreq;  // FreqBins
    std::vector<kiss_fft_cpx> SumLeft;    // FreqBins
    std::vector<kiss_fft_cpx> SumRight;   // FreqBins
    std::vector<float> TimeScratch;       // FftSize

    std::vector<float> PendingOutputLeft;  // BlockSamples
    std::vector<float> PendingOutputRight; // BlockSamples
    uint32 PendingInputCount = 0;
    uint32 PendingOutputStart = 0;
    uint32 PendingOutputCount = 0;
};

} // namespace ramkolfx
