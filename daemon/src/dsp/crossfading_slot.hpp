// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "ramkolfx/types.hpp"
#include "dsp_stage.hpp"

namespace ramkolfx
{

// Generic "swap this live object for a new one without clicking or
// blocking the realtime thread" utility. First written for HrtfDeck (HRTF
// catalog switching), pulled out here so BinauralVoice's per-speaker
// azimuth/distance rebuilds could reuse the exact same, already-verified
// concurrency logic rather than re-deriving it.
//
// Thread model: Publish()/CollectGarbage() are not realtime-safe (they
// build/free T instances) and are meant to be called from a control
// thread. Process() is realtime-safe: no allocation, no blocking, no
// deallocation in the normal case - it only touches the slot pointers
// through lock-free atomics on plain pointers (std::atomic<shared_ptr> is
// not lock-free in libstdc++ or libc++, so it isn't used here).
//
// Ownership: the slot owns every T it holds as a raw pointer. Live and
// FadingOut belong to the audio thread, Pending to whoever published it
// until the audio thread takes it, and Trash to the audio thread until a
// control thread moves an entry to the Graveyard.
//
// Overlapping Publish() calls don't need to be rejected: if a second one
// lands before Process() has consumed the first, the second simply wins
// (last store before Process() reads it); the first T is dropped on
// whichever control thread called Publish() the second time, never on the
// audio thread.
//
// If T has `void InheritState(const T& Previous)`, Process() calls it on
// the incoming instance at the moment of the swap (audio thread, before
// the new instance becomes visible), so filters with feedback state keep
// their history instead of starting cold. It must be realtime-safe.
template <typename T>
class CrossfadingSlot
{
public:
    CrossfadingSlot(std::unique_ptr<T> Initial, uint32 InCrossfadeFrames, uint32 InChannelsPerFrame)
        : Live(Initial.release()), CrossfadeFrames(InCrossfadeFrames), ChannelsPerFrame(InChannelsPerFrame)
    {
        ScratchOld.assign(static_cast<size_t>(MaxProcessFrames) * ChannelsPerFrame, 0.0f);
        ScratchNew.assign(static_cast<size_t>(MaxProcessFrames) * ChannelsPerFrame, 0.0f);
    }

    ~CrossfadingSlot()
    {
        // No other thread can be using the slot any more.
        delete Live.load(std::memory_order_relaxed);
        delete FadingOut;
        delete Pending.load(std::memory_order_relaxed);
        for (std::atomic<T*>& Slot : Trash)
        {
            delete Slot.load(std::memory_order_relaxed);
        }
    }

    CrossfadingSlot(const CrossfadingSlot&) = delete;
    CrossfadingSlot& operator=(const CrossfadingSlot&) = delete;

    // Not realtime-safe. Publishes a newly-built T for Process() to
    // crossfade into on its next call.
    void Publish(std::unique_ptr<T> NewValue)
    {
        // A value Process() hasn't taken yet is replaced; dropping it here
        // (control thread) is what keeps the audio thread free of frees.
        std::unique_ptr<T> Replaced(Pending.exchange(NewValue.release(), std::memory_order_acq_rel));
    }

    // Not realtime-safe (may deallocate). Drops whatever completed
    // crossfades faded out of. Safe to call frequently, from any control
    // thread; a no-op when there's nothing to collect or another thread is
    // already collecting.
    void CollectGarbage()
    {
        std::unique_lock<std::mutex> Lock(GraveyardMutex, std::try_to_lock);
        if (!Lock.owns_lock())
        {
            return;
        }
        // First take the entries out of the audio thread's reach...
        for (std::atomic<T*>& Slot : Trash)
        {
            if (T* Retired = Slot.exchange(nullptr, std::memory_order_acq_rel))
            {
                Graveyard.emplace_back(Retired);
            }
        }
        // ...and only then check for readers. A ForwardToLive() call that
        // could still hold a retired instance had to start (Readers > 0)
        // before the instance was swapped out, hence before the check; one
        // that starts later only ever sees the newer Live. While one is
        // running, the entries just wait for the next call.
        if (Readers.load(std::memory_order_seq_cst) == 0)
        {
            Graveyard.clear();
        }
    }

    // Realtime-safe. RunOne(T&, float* Output, uint32 Frames) must
    // render exactly one T instance's output (ChannelsPerFrame channels)
    // into Output; called once or twice per Process() call depending on
    // whether a crossfade is in flight. Interleaved output written to
    // Output (ChannelsPerFrame * Frames floats).
    template <typename RunOneFn>
    void Process(RunOneFn&& RunOne, float* Output, uint32 Frames)
    {
        if (Frames > MaxProcessFrames)
        {
            Frames = MaxProcessFrames; // defensive; callers already clamp to this bound
        }

        // A swap is only started while a Trash slot is free to take the
        // outgoing instance afterwards: only this thread fills Trash, so a
        // slot that's free now is still free when the swap finishes, and
        // Retire() never has to free anything itself. If control threads
        // stopped collecting, the swap just waits - the old instance keeps
        // playing - rather than freeing on the audio thread, which would
        // also race a running ForwardToLive().
        if (FadeFramesRemaining == 0 && HasFreeTrashSlot())
        {
            if (T* NewValue = Pending.exchange(nullptr, std::memory_order_acq_rel))
            {
                // Relaxed: Live is only ever written from this thread (the
                // audio thread) - no cross-thread synchronization is
                // needed for this thread to see its own prior writes.
                T* Old = Live.load(std::memory_order_relaxed);
                if constexpr (requires(T& Incoming, const T& Outgoing) { Incoming.InheritState(Outgoing); })
                {
                    NewValue->InheritState(*Old);
                }
                // Seq-cst: pairs with ForwardToLive's seq-cst load (see
                // CollectGarbage for the argument).
                Live.store(NewValue, std::memory_order_seq_cst);
                if (CrossfadeFrames == 0)
                {
                    Retire(Old);
                }
                else
                {
                    FadingOut = Old;
                    FadeFramesRemaining = CrossfadeFrames;
                }
            }
        }

        T& LiveRef = *Live.load(std::memory_order_relaxed);

        if (FadeFramesRemaining == 0)
        {
            // Common case: no crossfade in flight, single render, no
            // scratch mixing overhead.
            RunOne(LiveRef, Output, Frames);
            return;
        }

        RunOne(LiveRef, ScratchNew.data(), Frames);
        RunOne(*FadingOut, ScratchOld.data(), Frames);

        for (uint32 FrameIndex = 0; FrameIndex < Frames; ++FrameIndex)
        {
            const float NewGain =
                1.0f - static_cast<float>(FadeFramesRemaining) / static_cast<float>(CrossfadeFrames);
            const float OldGain = 1.0f - NewGain;

            float* OutFrame = Output + FrameIndex * ChannelsPerFrame;
            const float* OldFrame = ScratchOld.data() + FrameIndex * ChannelsPerFrame;
            const float* NewFrame = ScratchNew.data() + FrameIndex * ChannelsPerFrame;
            for (uint32 Channel = 0; Channel < ChannelsPerFrame; ++Channel)
            {
                OutFrame[Channel] = OldFrame[Channel] * OldGain + NewFrame[Channel] * NewGain;
            }

            if (FadeFramesRemaining > 0)
            {
                --FadeFramesRemaining;
            }
        }

        if (FadeFramesRemaining == 0)
        {
            Retire(FadingOut);
            FadingOut = nullptr;
        }
    }

    // Forwards Fn(T&) to the current live instance, callable from any
    // thread, concurrently with Process() running on the audio thread.
    // Fn must only perform further atomic-based operations that are
    // themselves safe to run concurrently with Process() (e.g. another
    // nested CrossfadingSlot::Publish() inside T) - never plain field
    // mutation. Used for pass-through control operations, e.g. HrtfDeck
    // forwarding "rebuild one voice" into whichever BinauralStage is
    // currently live without exposing Live directly. The instance stays
    // alive for Fn's duration even if Process() swaps Live to something
    // new concurrently: CollectGarbage() won't free anything while a
    // forward is running.
    template <typename Fn>
    void ForwardToLive(Fn&& RunFn)
    {
        struct ReaderGuard
        {
            explicit ReaderGuard(std::atomic<uint32>& InReaders) : Readers(InReaders)
            {
                Readers.fetch_add(1, std::memory_order_seq_cst);
            }
            ~ReaderGuard()
            {
                Readers.fetch_sub(1, std::memory_order_seq_cst);
            }
            std::atomic<uint32>& Readers;
        } Guard(Readers);

        T* LiveInstance = Live.load(std::memory_order_seq_cst);
        RunFn(*LiveInstance);
    }

private:
    bool HasFreeTrashSlot() const
    {
        for (const std::atomic<T*>& Slot : Trash)
        {
            if (Slot.load(std::memory_order_acquire) == nullptr)
            {
                return true;
            }
        }
        return false;
    }

    // Hands an instance the audio thread is done with to a control thread
    // (see CollectGarbage). Several slots rather than one so that a few
    // crossfades completing between two collections still land in empty
    // slots. Process() only starts a swap while HasFreeTrashSlot(), so a
    // slot is always found here.
    void Retire(T* Old)
    {
        for (size_t Offset = 0; Offset < Trash.size(); ++Offset)
        {
            const size_t Index = (TrashSlot + Offset) % Trash.size();
            T* Expected = nullptr;
            if (Trash[Index].compare_exchange_strong(Expected, Old, std::memory_order_acq_rel))
            {
                TrashSlot = (Index + 1) % Trash.size();
                return;
            }
        }
        // Unreachable (see above). Leaking is the safe failure: freeing here
        // could race a ForwardToLive() still using the instance.
    }

    static constexpr size_t TrashSlotCount = 8;

    std::atomic<T*> Live;
    T* FadingOut = nullptr; // RT-thread-owned
    uint32 FadeFramesRemaining = 0;
    size_t TrashSlot = 0;
    const uint32 CrossfadeFrames;
    const uint32 ChannelsPerFrame;

    std::atomic<T*> Pending{nullptr};
    std::array<std::atomic<T*>, TrashSlotCount> Trash{};

    // Control-thread side: instances taken out of Trash that may still be
    // seen by a running ForwardToLive().
    std::mutex GraveyardMutex;
    std::vector<std::unique_ptr<T>> Graveyard;
    std::atomic<uint32> Readers{0};

    std::vector<float> ScratchOld;
    std::vector<float> ScratchNew;
};

} // namespace ramkolfx
