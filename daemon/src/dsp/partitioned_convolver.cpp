// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#include "partitioned_convolver.hpp"

#include <algorithm>

namespace ramkolfx
{

namespace
{
kiss_fft_cpx ComplexMul(const kiss_fft_cpx& A, const kiss_fft_cpx& B)
{
    return kiss_fft_cpx{A.r * B.r - A.i * B.i, A.r * B.i + A.i * B.r};
}
} // namespace

PartitionedConvolver::PartitionedConvolver() = default;

PartitionedConvolver::~PartitionedConvolver()
{
    kiss_fftr_free(ForwardPlan);
    kiss_fftr_free(InversePlan);
}

void PartitionedConvolver::Load(const float* Taps, uint32 TapCount)
{
    // FftSize must cover the filter length plus one block of new samples
    // (N >= M + L - 1) for overlap-save's valid output region to fully
    // cover the L newest samples each step; kiss_fftr_next_fast_size_real
    // rounds up to a size KissFFT's real-FFT can factor efficiently.
    FftSize = static_cast<uint32>(
        kiss_fftr_next_fast_size_real(static_cast<int>(TapCount + BlockSamples - 1)));

    kiss_fftr_free(ForwardPlan);
    kiss_fftr_free(InversePlan);
    ForwardPlan = kiss_fftr_alloc(static_cast<int>(FftSize), 0, nullptr, nullptr);
    InversePlan = kiss_fftr_alloc(static_cast<int>(FftSize), 1, nullptr, nullptr);

    const uint32 FreqBins = FftSize / 2 + 1;
    FilterFreq.assign(FreqBins, kiss_fft_cpx{0.0f, 0.0f});
    FreqScratch.assign(FreqBins, kiss_fft_cpx{0.0f, 0.0f});
    TimeScratch.assign(FftSize, 0.0f);
    Window.assign(FftSize, 0.0f);
    PendingInput.assign(BlockSamples, 0.0f);
    PendingOutput.assign(BlockSamples, 0.0f);
    PendingInputCount = 0;
    PendingOutputStart = 0;
    PendingOutputCount = BlockSamples; // primed with silence: the fixed one-block latency

    // Filter taps go at the start of a zero-padded, length-FftSize buffer
    // - standard overlap-save layout. Taps beyond FftSize are dropped
    // (can't happen given how FftSize was sized above, but guards against
    // a caller passing something unexpected).
    std::vector<float> PaddedFilter(FftSize, 0.0f);
    const uint32 CopyCount = std::min(TapCount, FftSize);
    std::copy(Taps, Taps + CopyCount, PaddedFilter.begin());
    kiss_fftr(ForwardPlan, PaddedFilter.data(), FilterFreq.data());
}

void PartitionedConvolver::RunOneBlock()
{
    // Slide the analysis window: drop the oldest BlockSamples, append the
    // BlockSamples samples just accumulated in PendingInput.
    std::copy(Window.begin() + BlockSamples, Window.end(), Window.begin());
    std::copy(PendingInput.begin(), PendingInput.begin() + BlockSamples,
               Window.begin() + (FftSize - BlockSamples));

    kiss_fftr(ForwardPlan, Window.data(), FreqScratch.data());
    for (size_t Bin = 0; Bin < FreqScratch.size(); ++Bin)
    {
        FreqScratch[Bin] = ComplexMul(FreqScratch[Bin], FilterFreq[Bin]);
    }
    kiss_fftri(InversePlan, FreqScratch.data(), TimeScratch.data());

    // KissFFT's inverse transform is unnormalized (scales output by
    // FftSize); the valid overlap-save region is the last BlockSamples
    // samples of the circular result.
    const float Normalization = 1.0f / static_cast<float>(FftSize);
    for (uint32 i = 0; i < BlockSamples; ++i)
    {
        PendingOutput[i] = TimeScratch[FftSize - BlockSamples + i] * Normalization;
    }
    PendingOutputStart = 0;
    PendingOutputCount = BlockSamples;
    PendingInputCount = 0;
}

void PartitionedConvolver::ProcessAccumulate(const float* Input, float* Output, uint32 Frames)
{
    // Fixed latency of exactly BlockSamples: input and output advance in
    // lockstep through the current block (the output being read is the
    // previous block's result), so any call size - not just multiples of
    // BlockSamples - yields Frames output samples with no gaps.
    uint32 Done = 0;
    while (Done < Frames)
    {
        const uint32 Take = std::min(BlockSamples - PendingInputCount, Frames - Done);
        std::copy_n(Input + Done, Take, PendingInput.begin() + PendingInputCount);
        for (uint32 i = 0; i < Take; ++i)
        {
            Output[Done + i] += PendingOutput[PendingOutputStart + i];
        }
        PendingInputCount += Take;
        PendingOutputStart += Take;
        PendingOutputCount -= Take;
        Done += Take;
        if (PendingInputCount == BlockSamples)
        {
            RunOneBlock();
        }
    }
}

ConvolverBank::ConvolverBank() = default;

ConvolverBank::~ConvolverBank()
{
    kiss_fftr_free(ForwardPlan);
    kiss_fftr_free(InversePlan);
}

void ConvolverBank::Load(const std::vector<std::vector<float>>& LeftFilters,
                         const std::vector<std::vector<float>>& RightFilters)
{
    constexpr uint32 BlockSamples = PartitionedConvolver::BlockSamples;

    InputCount = static_cast<uint32>(LeftFilters.size());
    size_t LongestFilter = 1;
    for (const auto& Taps : LeftFilters)
    {
        LongestFilter = std::max(LongestFilter, Taps.size());
    }
    for (const auto& Taps : RightFilters)
    {
        LongestFilter = std::max(LongestFilter, Taps.size());
    }

    // Same sizing rule as PartitionedConvolver::Load, for the longest filter.
    FftSize = static_cast<uint32>(
        kiss_fftr_next_fast_size_real(static_cast<int>(LongestFilter + BlockSamples - 1)));
    FreqBins = FftSize / 2 + 1;

    kiss_fftr_free(ForwardPlan);
    kiss_fftr_free(InversePlan);
    ForwardPlan = kiss_fftr_alloc(static_cast<int>(FftSize), 0, nullptr, nullptr);
    InversePlan = kiss_fftr_alloc(static_cast<int>(FftSize), 1, nullptr, nullptr);

    const kiss_fft_cpx Zero{0.0f, 0.0f};
    FilterFreqLeft.assign(static_cast<size_t>(InputCount) * FreqBins, Zero);
    FilterFreqRight.assign(static_cast<size_t>(InputCount) * FreqBins, Zero);
    Windows.assign(static_cast<size_t>(InputCount) * FftSize, 0.0f);
    PendingInput.assign(static_cast<size_t>(InputCount) * BlockSamples, 0.0f);
    InputFreq.assign(FreqBins, Zero);
    SumLeft.assign(FreqBins, Zero);
    SumRight.assign(FreqBins, Zero);
    TimeScratch.assign(FftSize, 0.0f);
    PendingOutputLeft.assign(BlockSamples, 0.0f);
    PendingOutputRight.assign(BlockSamples, 0.0f);
    PendingInputCount = 0;
    PendingOutputStart = 0;
    PendingOutputCount = BlockSamples; // primed with silence: the fixed one-block latency

    std::vector<float> Padded(FftSize);
    const auto Transform = [&](const std::vector<float>& Taps, kiss_fft_cpx* Out)
    {
        std::fill(Padded.begin(), Padded.end(), 0.0f);
        std::copy_n(Taps.begin(), std::min<size_t>(Taps.size(), FftSize), Padded.begin());
        kiss_fftr(ForwardPlan, Padded.data(), Out);
    };
    for (uint32 Input = 0; Input < InputCount; ++Input)
    {
        Transform(LeftFilters[Input], FilterFreqLeft.data() + static_cast<size_t>(Input) * FreqBins);
        Transform(RightFilters[Input], FilterFreqRight.data() + static_cast<size_t>(Input) * FreqBins);
    }
}

void ConvolverBank::InheritInputStream(const ConvolverBank& Previous)
{
    if (InputCount == 0 || InputCount != Previous.InputCount || FftSize == 0 || Previous.FftSize == 0)
    {
        return;
    }
    constexpr uint32 BlockSamples = PartitionedConvolver::BlockSamples;

    // Windows hold the newest sample last; align on that end. Whatever the
    // shorter window can't cover stays zero (this bank's, from Load()).
    const uint32 Shared = std::min(FftSize, Previous.FftSize);
    for (uint32 Input = 0; Input < InputCount; ++Input)
    {
        const float* From = Previous.Windows.data() + static_cast<size_t>(Input) * Previous.FftSize +
                            (Previous.FftSize - Shared);
        float* To = Windows.data() + static_cast<size_t>(Input) * FftSize + (FftSize - Shared);
        std::copy_n(From, Shared, To);
    }
    std::copy(Previous.PendingInput.begin(), Previous.PendingInput.end(), PendingInput.begin());
    std::copy(Previous.PendingOutputLeft.begin(), Previous.PendingOutputLeft.end(), PendingOutputLeft.begin());
    std::copy(Previous.PendingOutputRight.begin(), Previous.PendingOutputRight.end(), PendingOutputRight.begin());
    PendingInputCount = Previous.PendingInputCount;
    PendingOutputStart = Previous.PendingOutputStart;
    PendingOutputCount = Previous.PendingOutputCount;
    (void)BlockSamples;
}

void ConvolverBank::RunOneBlock()
{
    constexpr uint32 BlockSamples = PartitionedConvolver::BlockSamples;

    std::fill(SumLeft.begin(), SumLeft.end(), kiss_fft_cpx{0.0f, 0.0f});
    std::fill(SumRight.begin(), SumRight.end(), kiss_fft_cpx{0.0f, 0.0f});

    for (uint32 Input = 0; Input < InputCount; ++Input)
    {
        float* Window = Windows.data() + static_cast<size_t>(Input) * FftSize;
        const float* Pending = PendingInput.data() + static_cast<size_t>(Input) * BlockSamples;

        // Slide the analysis window: drop the oldest BlockSamples, append
        // the block just collected.
        std::copy(Window + BlockSamples, Window + FftSize, Window);
        std::copy(Pending, Pending + BlockSamples, Window + (FftSize - BlockSamples));

        kiss_fftr(ForwardPlan, Window, InputFreq.data());

        const kiss_fft_cpx* FilterLeft = FilterFreqLeft.data() + static_cast<size_t>(Input) * FreqBins;
        const kiss_fft_cpx* FilterRight = FilterFreqRight.data() + static_cast<size_t>(Input) * FreqBins;
        for (uint32 Bin = 0; Bin < FreqBins; ++Bin)
        {
            const kiss_fft_cpx X = InputFreq[Bin];
            const kiss_fft_cpx ProductLeft = ComplexMul(X, FilterLeft[Bin]);
            const kiss_fft_cpx ProductRight = ComplexMul(X, FilterRight[Bin]);
            SumLeft[Bin].r += ProductLeft.r;
            SumLeft[Bin].i += ProductLeft.i;
            SumRight[Bin].r += ProductRight.r;
            SumRight[Bin].i += ProductRight.i;
        }
    }

    // KissFFT's inverse is unnormalized (scales by FftSize); the valid
    // overlap-save region is the last BlockSamples samples of the circular
    // result.
    const float Normalization = 1.0f / static_cast<float>(FftSize);
    kiss_fftri(InversePlan, SumLeft.data(), TimeScratch.data());
    for (uint32 i = 0; i < BlockSamples; ++i)
    {
        PendingOutputLeft[i] = TimeScratch[FftSize - BlockSamples + i] * Normalization;
    }
    kiss_fftri(InversePlan, SumRight.data(), TimeScratch.data());
    for (uint32 i = 0; i < BlockSamples; ++i)
    {
        PendingOutputRight[i] = TimeScratch[FftSize - BlockSamples + i] * Normalization;
    }

    PendingOutputStart = 0;
    PendingOutputCount = BlockSamples;
    PendingInputCount = 0;
}

void ConvolverBank::ProcessAccumulate(const float* const* Inputs, float* OutLeft, float* OutRight, uint32 Frames)
{
    constexpr uint32 BlockSamples = PartitionedConvolver::BlockSamples;

    // Same lockstep scheme as PartitionedConvolver::ProcessAccumulate, with
    // every input advancing together (they all see the same Frames).
    uint32 Done = 0;
    while (Done < Frames)
    {
        const uint32 Take = std::min(BlockSamples - PendingInputCount, Frames - Done);
        for (uint32 Input = 0; Input < InputCount; ++Input)
        {
            std::copy_n(Inputs[Input] + Done, Take,
                        PendingInput.data() + static_cast<size_t>(Input) * BlockSamples + PendingInputCount);
        }
        for (uint32 i = 0; i < Take; ++i)
        {
            OutLeft[Done + i] += PendingOutputLeft[PendingOutputStart + i];
            OutRight[Done + i] += PendingOutputRight[PendingOutputStart + i];
        }
        PendingInputCount += Take;
        PendingOutputStart += Take;
        PendingOutputCount -= Take;
        Done += Take;
        if (PendingInputCount == BlockSamples)
        {
            RunOneBlock();
        }
    }
}

} // namespace ramkolfx
