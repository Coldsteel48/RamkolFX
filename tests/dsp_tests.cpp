// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

// RingBuffer, ConvolverBank, Biquad and KeyValueFile edge cases: the
// numerical and robustness behaviour the audio path relies on.

#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

#include "dsp/biquad.hpp"
#include "dsp/partitioned_convolver.hpp"
#include "ramkolfx/key_value_file.hpp"
#include "ramkolfx/ring_buffer.hpp"
#include "test_harness.hpp"

using namespace ramkolfx;

namespace
{

std::vector<float> RandomSignal(size_t Count, unsigned Seed)
{
    std::mt19937 Rng(Seed);
    std::uniform_real_distribution<float> Dist(-1.0f, 1.0f);
    std::vector<float> Out(Count);
    for (float& Sample : Out)
    {
        Sample = Dist(Rng);
    }
    return Out;
}

std::vector<float> DirectConvolve(const std::vector<float>& X, const std::vector<float>& H)
{
    std::vector<float> Y(X.size(), 0.0f);
    for (size_t n = 0; n < X.size(); ++n)
    {
        double Acc = 0.0;
        for (size_t k = 0; k < H.size() && k <= n; ++k)
        {
            Acc += static_cast<double>(H[k]) * X[n - k];
        }
        Y[n] = static_cast<float>(Acc);
    }
    return Y;
}

// Runs a bank over Input in chunks of ChunkFrames; returns per-ear output.
void RunBank(ConvolverBank& Bank, const std::vector<std::vector<float>>& Inputs, size_t ChunkFrames,
             std::vector<float>& OutLeft, std::vector<float>& OutRight, size_t From = 0)
{
    const size_t Total = Inputs[0].size();
    OutLeft.assign(Total - From, 0.0f);
    OutRight.assign(Total - From, 0.0f);
    for (size_t Pos = From; Pos < Total; Pos += ChunkFrames)
    {
        const uint32 Frames = static_cast<uint32>(std::min(ChunkFrames, Total - Pos));
        std::vector<const float*> Ptrs;
        for (const auto& Input : Inputs)
        {
            Ptrs.push_back(Input.data() + Pos);
        }
        Bank.ProcessAccumulate(Ptrs.data(), OutLeft.data() + (Pos - From), OutRight.data() + (Pos - From), Frames);
    }
}

float MaxAbsError(const std::vector<float>& A, const std::vector<float>& B, size_t From = 0)
{
    float Worst = 0.0f;
    for (size_t i = From; i < std::min(A.size(), B.size()); ++i)
    {
        Worst = std::max(Worst, std::fabs(A[i] - B[i]));
    }
    return Worst;
}

} // namespace

TEST(RingBuffer_WrapsAndKeepsOrder)
{
    RingBuffer<float> Ring(10);
    std::vector<float> Out(10);
    float Next = 0.0f;
    float Expected = 0.0f;
    for (int Round = 0; Round < 50; ++Round)
    {
        float In[7];
        for (float& V : In)
        {
            V = Next++;
        }
        REQUIRE(Ring.Push(In, 7) == 7);
        REQUIRE(Ring.Pop(Out.data(), 7) == 7);
        for (int i = 0; i < 7; ++i)
        {
            CHECK(Out[i] == Expected++);
        }
    }
}

TEST(RingBuffer_PushBeyondCapacityIsClipped)
{
    RingBuffer<float> Ring(4);
    const float In[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(Ring.Push(In, 8) == 4);
    float Out[8] = {};
    CHECK(Ring.Pop(Out, 8) == 4);
    CHECK(Out[0] == 1.0f && Out[3] == 4.0f);
    CHECK(Ring.Pop(Out, 1) == 0);
}

TEST(RingBuffer_DiscardDropsOldest)
{
    RingBuffer<float> Ring(8);
    const float In[6] = {1, 2, 3, 4, 5, 6};
    Ring.Push(In, 6);
    CHECK(Ring.Discard(4) == 4);
    float Out[4] = {};
    CHECK(Ring.Pop(Out, 4) == 2);
    CHECK(Out[0] == 5.0f && Out[1] == 6.0f);
    CHECK(Ring.Discard(3) == 0);
}

TEST(ConvolverBank_MatchesDirectConvolution)
{
    const std::vector<float> X0 = RandomSignal(4000, 1);
    const std::vector<float> X1 = RandomSignal(4000, 2);
    const std::vector<float> L0 = RandomSignal(200, 3), R0 = RandomSignal(150, 4);
    const std::vector<float> L1 = RandomSignal(64, 5), R1 = RandomSignal(300, 6);

    ConvolverBank Bank;
    Bank.Load({L0, L1}, {R0, R1});
    std::vector<float> OutL, OutR;
    RunBank(Bank, {X0, X1}, 100, OutL, OutR); // chunk size deliberately not a multiple of the block

    std::vector<float> RefL = DirectConvolve(X0, L0), RefR = DirectConvolve(X0, R0);
    const std::vector<float> RefL1 = DirectConvolve(X1, L1), RefR1 = DirectConvolve(X1, R1);
    for (size_t i = 0; i < RefL.size(); ++i)
    {
        RefL[i] += RefL1[i];
        RefR[i] += RefR1[i];
    }

    // Fixed latency of exactly one block, whatever the call size.
    constexpr size_t Delay = PartitionedConvolver::BlockSamples;
    float ErrL = 0.0f, ErrR = 0.0f;
    for (size_t i = Delay; i < 3000; ++i)
    {
        ErrL = std::max(ErrL, std::fabs(OutL[i] - RefL[i - Delay]));
        ErrR = std::max(ErrR, std::fabs(OutR[i] - RefR[i - Delay]));
    }
    CHECK(ErrL < 1e-3f);
    CHECK(ErrR < 1e-3f);
}

TEST(ConvolverBank_OutputIndependentOfCallSize)
{
    const std::vector<float> X = RandomSignal(3000, 11);
    const std::vector<float> H = RandomSignal(220, 12);
    std::vector<float> Reference, Ignored;
    {
        ConvolverBank Bank;
        Bank.Load({H}, {H});
        RunBank(Bank, {X}, 3000, Reference, Ignored);
    }
    for (size_t Chunk : {1u, 7u, 32u, 64u, 100u, 128u, 129u, 480u, 1024u})
    {
        ConvolverBank Bank;
        Bank.Load({H}, {H});
        std::vector<float> Out;
        RunBank(Bank, {X}, Chunk, Out, Ignored);
        CHECK(MaxAbsError(Out, Reference) < 1e-4f);
    }
}

TEST(PartitionedConvolver_OutputIndependentOfCallSize)
{
    const std::vector<float> X = RandomSignal(3000, 13);
    const std::vector<float> H = RandomSignal(220, 14);
    std::vector<float> Reference(X.size(), 0.0f);
    {
        PartitionedConvolver Conv;
        Conv.Load(H.data(), static_cast<uint32>(H.size()));
        Conv.ProcessAccumulate(X.data(), Reference.data(), static_cast<uint32>(X.size()));
    }
    for (size_t Chunk : {1u, 37u, 64u, 128u, 500u})
    {
        PartitionedConvolver Conv;
        Conv.Load(H.data(), static_cast<uint32>(H.size()));
        std::vector<float> Out(X.size(), 0.0f);
        for (size_t Pos = 0; Pos < X.size(); Pos += Chunk)
        {
            Conv.ProcessAccumulate(X.data() + Pos, Out.data() + Pos,
                                   static_cast<uint32>(std::min(Chunk, X.size() - Pos)));
        }
        CHECK(MaxAbsError(Out, Reference) < 1e-4f);
    }
}

TEST(ConvolverBank_InheritedHistoryMatchesUninterruptedStream)
{
    // Bank A runs the first half of a stream; Bank B (different filter)
    // takes over via InheritInputStream and must produce exactly what a
    // bank with B's filter that saw the whole stream would from there on.
    const size_t Total = 4096, Split = 1536; // Split is a multiple of 128
    const std::vector<float> X = RandomSignal(Total, 7);
    const std::vector<float> FilterA = RandomSignal(180, 8);
    const std::vector<float> FilterB = RandomSignal(250, 9);

    ConvolverBank A;
    A.Load({FilterA}, {FilterA});
    std::vector<float> Ignored, IgnoredR;
    {
        std::vector<float> Head(X.begin(), X.begin() + Split);
        RunBank(A, {Head}, 128, Ignored, IgnoredR);
    }

    ConvolverBank B;
    B.Load({FilterB}, {FilterB});
    B.InheritInputStream(A);
    std::vector<float> TailL, TailR;
    RunBank(B, {X}, 128, TailL, TailR, Split);

    ConvolverBank Reference;
    Reference.Load({FilterB}, {FilterB});
    std::vector<float> RefL, RefR;
    RunBank(Reference, {X}, 128, RefL, RefR);

    // B starts with A's pending output (A's filter) for one block, then must
    // agree with the reference sample for sample.
    const size_t SkipBlocks = PartitionedConvolver::BlockSamples;
    CHECK(MaxAbsError(TailL, std::vector<float>(RefL.begin() + Split, RefL.end()), SkipBlocks) < 1e-4f);

    // Without inheriting, the same swap is audibly wrong (cold history).
    ConvolverBank Cold;
    Cold.Load({FilterB}, {FilterB});
    std::vector<float> ColdL, ColdR;
    RunBank(Cold, {X}, 128, ColdL, ColdR, Split);
    CHECK(MaxAbsError(ColdL, std::vector<float>(RefL.begin() + Split, RefL.end()), SkipBlocks) > 1e-2f);
}

TEST(Biquad_NonFiniteParametersStayFinite)
{
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float Inf = std::numeric_limits<float>::infinity();
    const float Bad[] = {NaN, Inf, -Inf};
    for (float Value : Bad)
    {
        Biquad Filter;
        Filter.SetCoefficients(EqFilterType::Peaking, Value, Value, Value, 48000.0f);
        float Out = 0.0f;
        for (int i = 0; i < 1000; ++i)
        {
            Out = Filter.ProcessSample(i == 0 ? 1.0f : 0.0f);
        }
        CHECK(std::isfinite(Out));
    }
}

TEST(Biquad_CopyStateIgnoresNonFiniteState)
{
    Biquad Poisoned;
    Poisoned.SetCoefficients(EqFilterType::Peaking, 1000.0f, 6.0f, 1.0f, 48000.0f);
    Poisoned.ProcessSample(std::numeric_limits<float>::quiet_NaN());

    Biquad Fresh;
    Fresh.SetCoefficients(EqFilterType::Peaking, 1000.0f, 6.0f, 1.0f, 48000.0f);
    Fresh.CopyStateFrom(Poisoned);
    CHECK(std::isfinite(Fresh.ProcessSample(0.5f)));
    CHECK(std::isfinite(Fresh.ProcessSample(0.0f)));
}

TEST(KeyValueFile_RejectsNonFiniteFloatsAndStripsCrlf)
{
    test::TempPath Path;
    {
        std::FILE* File = std::fopen(Path.Get().c_str(), "wb");
        REQUIRE(File != nullptr);
        std::fputs("a=nan\r\nb=inf\r\nc=1.5\r\nname=hello\r\n", File);
        std::fclose(File);
    }
    const auto Loaded = KeyValueFile::Load(Path.Get());
    REQUIRE(Loaded.has_value());
    CHECK(Loaded->GetFloat("a", 7.0f) == 7.0f);
    CHECK(Loaded->GetFloat("b", 7.0f) == 7.0f);
    CHECK(Loaded->GetFloat("c", 7.0f) == 1.5f);
    CHECK(Loaded->GetString("name", "") == "hello");
}

RAMKOLFX_TEST_MAIN()
