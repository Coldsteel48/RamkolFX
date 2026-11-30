// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <vector>

namespace ramkolfx
{

// Single-producer, single-consumer lock-free ring buffer of samples. Used
// to bridge audio blocks between PipeWire stream process callbacks, whose
// block sizes on the capture and playback side aren't guaranteed to match.
//
// Push() belongs to the producer thread; Pop(), Discard() and the consumer
// view of AvailableToRead() to the consumer thread. Elements move in at
// most two contiguous copies per call.
template <typename T>
class RingBuffer
{
public:
    explicit RingBuffer(size_t Capacity) : Buffer(Capacity + 1)
    {
    }

    // Pushes up to `Count` elements; returns how many were actually written
    // (fewer than `Count` if the buffer filled up).
    size_t Push(const T* Data, size_t Count)
    {
        const size_t Capacity = Buffer.size();
        const size_t WriteIdx = WriteIndex.load(std::memory_order_relaxed);
        const size_t ReadIdx = ReadIndex.load(std::memory_order_acquire);
        const size_t Free = (ReadIdx + Capacity - WriteIdx - 1) % Capacity;
        const size_t ToWrite = std::min(Count, Free);
        const size_t FirstRun = std::min(ToWrite, Capacity - WriteIdx);
        std::copy_n(Data, FirstRun, Buffer.begin() + static_cast<std::ptrdiff_t>(WriteIdx));
        std::copy_n(Data + FirstRun, ToWrite - FirstRun, Buffer.begin());
        WriteIndex.store((WriteIdx + ToWrite) % Capacity, std::memory_order_release);
        return ToWrite;
    }

    // Pops up to `Count` elements into `Data`; returns how many were
    // actually read (fewer than `Count` if the buffer ran dry).
    size_t Pop(T* Data, size_t Count)
    {
        const size_t Capacity = Buffer.size();
        const size_t ReadIdx = ReadIndex.load(std::memory_order_relaxed);
        const size_t WriteIdx = WriteIndex.load(std::memory_order_acquire);
        const size_t Available = (WriteIdx + Capacity - ReadIdx) % Capacity;
        const size_t ToRead = std::min(Count, Available);
        const size_t FirstRun = std::min(ToRead, Capacity - ReadIdx);
        std::copy_n(Buffer.begin() + static_cast<std::ptrdiff_t>(ReadIdx), FirstRun, Data);
        std::copy_n(Buffer.begin(), ToRead - FirstRun, Data + FirstRun);
        ReadIndex.store((ReadIdx + ToRead) % Capacity, std::memory_order_release);
        return ToRead;
    }

    // Drops up to `Count` of the oldest elements without copying them;
    // returns how many were dropped. Consumer thread only, like Pop().
    size_t Discard(size_t Count)
    {
        const size_t Capacity = Buffer.size();
        const size_t ReadIdx = ReadIndex.load(std::memory_order_relaxed);
        const size_t WriteIdx = WriteIndex.load(std::memory_order_acquire);
        const size_t Available = (WriteIdx + Capacity - ReadIdx) % Capacity;
        const size_t ToDrop = std::min(Count, Available);
        ReadIndex.store((ReadIdx + ToDrop) % Capacity, std::memory_order_release);
        return ToDrop;
    }

    size_t AvailableToRead() const
    {
        const size_t WriteIdx = WriteIndex.load(std::memory_order_acquire);
        const size_t ReadIdx = ReadIndex.load(std::memory_order_acquire);
        return (WriteIdx + Buffer.size() - ReadIdx) % Buffer.size();
    }

private:
    std::vector<T> Buffer;
    // On separate cache lines so the producer and consumer don't fight over
    // one line on every call.
    alignas(64) std::atomic<size_t> WriteIndex{0};
    alignas(64) std::atomic<size_t> ReadIndex{0};
};

} // namespace ramkolfx
