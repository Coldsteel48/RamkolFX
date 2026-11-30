// RamkolFX
// Copyright (C) 2026 Roman Levin (Coldsteel48)
//
// This file is part of RamkolFX, dual-licensed under the GNU General
// Public License v3.0 (see LICENSE) or a separate commercial license
// (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
// terms of the Contributor License Agreement (see CLA.md).

// The Auto-detect worker (docs/content-detect-plan.md) against a fake
// classifier: lazy loading, silence skipping, track boundaries, the
// duty-cycle give-up, idle unload and accelerator fallback. Timings are
// shrunk to milliseconds; waits are generous so a busy machine doesn't
// fail them.

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "detect/content_detector.hpp"
#include "test_harness.hpp"

using namespace ramkolfx;

namespace
{
struct FakeState
{
    std::atomic<int> Loads{0};
    std::atomic<int> CpuLoads{0};
    std::atomic<int> Runs{0};
    std::atomic<bool> bClassifying{false};
    std::atomic<int64_t> SpinUs{0};       // CPU time each run burns
    std::atomic<bool> bAcceleratorFails{false};
    std::atomic<int64_t> TeardownMs{0};   // how long destroying a classifier takes
    std::atomic<bool> bTearingDown{false};
    AutoDetectAvailability LoadVerdict = AutoDetectAvailability::Ok;
    std::atomic<uint8_t> Installed{AutoDetectModelBit(AutoDetectModel::Fast)};
    std::atomic<int> LastModel{-1};       // the model last loaded
    // Models from this one up burn SlowSpinUs per run instead of SpinUs.
    std::atomic<int> SlowFromModel{99};
    std::atomic<int64_t> SlowSpinUs{0};
};

class FakeClassifier final : public ContentClassifier
{
public:
    FakeClassifier(FakeState& InState, bool bInCpu, AutoDetectModel InModel)
        : State(InState), bCpu(bInCpu), Model(InModel)
    {
    }
    ~FakeClassifier() override
    {
        State.bTearingDown = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(State.TeardownMs.load()));
        State.bTearingDown = false;
    }
    uint32_t SampleRate() const override
    {
        return 16000;
    }
    size_t InputSamples() const override
    {
        return 8000; // 0.5 s
    }
    const std::vector<std::string>& Labels() const override
    {
        return LabelNames;
    }
    bool Classify(std::span<const float> Waveform, std::vector<float>& OutScores, std::string& OutError) override
    {
        if (Waveform.size() != InputSamples())
        {
            OutError = "length";
            return false;
        }
        if (!bCpu && State.bAcceleratorFails)
        {
            OutError = "device lost";
            return false;
        }
        State.bClassifying = true;
        const bool bSlow = static_cast<int>(Model) >= State.SlowFromModel;
        const int64_t Until = ThreadCpuTimeUs() + (bSlow ? State.SlowSpinUs : State.SpinUs);
        while (ThreadCpuTimeUs() < Until)
        {
        }
        State.bClassifying = false;
        ++State.Runs;
        OutScores = {0.1f, 0.9f, 0.8f};
        return true;
    }
    std::string DeviceLabel() const override
    {
        return bCpu ? "CPU" : "NPU (fake)";
    }
    bool IsCpu() const override
    {
        return bCpu;
    }

private:
    FakeState& State;
    bool bCpu;
    AutoDetectModel Model;
    std::vector<std::string> LabelNames{"Speech", "Music", "Jazz"};
};

ClassifierBackend FakeBackend(FakeState& State, bool bAccelerator = false)
{
    ClassifierBackend Backend;
    Backend.Probe = [] { return AutoDetectAvailability::Ok; };
    Backend.InstalledModels = [&State] { return State.Installed.load(); };
    Backend.Load = [&State, bAccelerator](InferenceDevice Device, AutoDetectModel Model) {
        ClassifierLoadResult Result;
        ++State.Loads;
        if (State.LoadVerdict != AutoDetectAvailability::Ok)
        {
            Result.Availability = State.LoadVerdict;
            Result.Message = "fake failure";
            return Result;
        }
        const bool bCpu = !bAccelerator || Device == InferenceDevice::Cpu;
        State.CpuLoads += bCpu ? 1 : 0;
        State.LastModel = static_cast<int>(Model);
        Result.Classifier = std::make_unique<FakeClassifier>(State, bCpu, Model);
        Result.Message = "fake";
        return Result;
    };
    return Backend;
}

ContentDetectorTuning FastTuning()
{
    ContentDetectorTuning Tuning;
    Tuning.PollIntervalMs = 10;
    Tuning.IdleUnloadMs = 150;
    Tuning.bLowPriority = false;
    Tuning.bWatchBattery = false;
    Tuning.Scheduler.FastIntervalMs = 30;
    Tuning.Scheduler.SlowIntervalMs = 60;
    Tuning.Scheduler.MaxIntervalMs = 200;
    return Tuning;
}

bool WaitFor(const std::function<bool()>& Condition, int TimeoutMs = 5000)
{
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(TimeoutMs);
    while (std::chrono::steady_clock::now() < Deadline)
    {
        if (Condition())
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return Condition();
}

// Ms of 7.1 input: a 440 Hz tone on the fronts, or silence.
void TapAudio(ContentDetector& Detector, int Ms, bool bSilent = false)
{
    constexpr uint32 Block = 480;
    std::vector<float> Frames(Block * 8);
    static uint64_t Phase = 0;
    for (int Done = 0; Done < Ms * 48; Done += Block)
    {
        for (uint32 i = 0; i < Block; ++i)
        {
            const float S = bSilent ? 0.0f : 0.3f * std::sin(2.0f * 3.14159265f * 440.0f * (Phase + i) / 48000.0f);
            Frames[i * 8 + 0] = S;
            Frames[i * 8 + 1] = S;
        }
        Phase += Block;
        Detector.Tap(Frames.data(), Block);
    }
}

bool Loaded(const ContentDetector& Detector)
{
    return Detector.Stats().bLoaded;
}

int CountScores(const std::vector<DetectionEvent>& Events)
{
    int Count = 0;
    for (const DetectionEvent& E : Events)
    {
        Count += E.bTrackBoundary ? 0 : 1;
    }
    return Count;
}
} // namespace

TEST(NothingHappensUntilActivated)
{
    FakeState State;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    TapAudio(Detector, 1000); // tap off: dropped on the floor
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(State.Loads == 0);
    CHECK(Detector.TakeEvents().empty());
    CHECK(Detector.Availability() == AutoDetectAvailability::Ok);
    CHECK(!Loaded(Detector));
}

TEST(ActiveDetectorClassifiesSound)
{
    FakeState State;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    CHECK(Detector.Stats().DeviceLabel == "CPU");

    TapAudio(Detector, 1000);
    std::vector<DetectionEvent> Events;
    REQUIRE(WaitFor([&] {
        auto New = Detector.TakeEvents();
        Events.insert(Events.end(), New.begin(), New.end());
        return CountScores(Events) > 0;
    }));
    const DetectionEvent& First = Events.back();
    CHECK(!First.bTrackBoundary);
    CHECK(ScoreOf(First.Scores, DetectedClass::Jazz) == 0.8f);
    CHECK(ScoreOf(First.Scores, DetectedClass::Music) == 0.9f);
    CHECK(Detector.Stats().Runs >= 1);
    CHECK(State.Loads == 1);
}

TEST(SilenceIsSkippedAndAGapIsATrackBoundary)
{
    FakeState State;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));

    TapAudio(Detector, 1000, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(State.Runs == 0); // nothing to classify

    // Not enough sound for a whole window yet either.
    TapAudio(Detector, 300);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(State.Runs == 0);
    Detector.TakeEvents();

    // A 2 s gap, then the next song.
    TapAudio(Detector, 2000, true);
    TapAudio(Detector, 1000);
    std::vector<DetectionEvent> Events;
    REQUIRE(WaitFor([&] {
        auto New = Detector.TakeEvents();
        Events.insert(Events.end(), New.begin(), New.end());
        return CountScores(Events) > 0;
    }));
    REQUIRE(!Events.empty());
    CHECK(Events.front().bTrackBoundary);
}

TEST(SpeechPausesDontHoldBackAWindow)
{
    // Speech-like input: 300 ms of sound, then a 100 ms pause, over and
    // over. The fake's window is 500 ms, so it never holds unbroken sound.
    // Tapped faster than real time, the worker may drain it all at once
    // and look only at the end - so it ends on 300 ms of sound.
    auto Speak = [](ContentDetector& Detector) {
        for (int i = 0; i < 6; ++i)
        {
            TapAudio(Detector, 300);
            TapAudio(Detector, 100, true);
        }
        TapAudio(Detector, 300);
    };

    // Only the window's last 200 ms need be sound: it's classified.
    FakeState State;
    ContentDetectorTuning Tuning = FastTuning();
    Tuning.MinAudibleMs = 200;
    ContentDetector Detector(FakeBackend(State), Tuning);
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    Speak(Detector);
    CHECK(WaitFor([&] { return State.Runs > 0; }));

    // The whole window must be sound: never.
    FakeState Strict;
    Tuning.MinAudibleMs = 1000; // more than the window: the window's length counts
    ContentDetector StrictDetector(FakeBackend(Strict), Tuning);
    StrictDetector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(StrictDetector); }));
    Speak(StrictDetector);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(Strict.Runs == 0);
}

namespace
{
// Waits for a track boundary event; the others are dropped.
std::optional<DetectionEvent> WaitForBoundary(ContentDetector& Detector)
{
    std::optional<DetectionEvent> Found;
    WaitFor([&] {
        for (const DetectionEvent& E : Detector.TakeEvents())
        {
            if (E.bTrackBoundary && !Found)
            {
                Found = E;
            }
        }
        return Found.has_value();
    });
    return Found;
}
} // namespace

TEST(PausedDetectorOnlyListensForTheNextSong)
{
    FakeState State;
    ContentDetectorTuning Tuning = FastTuning();
    Tuning.IdleUnloadMs = 1000;
    ContentDetector Detector(FakeBackend(State), Tuning);
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    Detector.SetPaused(true);

    // A gap, then a full window of sound - which unpaused gets classified
    // (ActiveDetectorClassifiesSound). The boundary event shows the worker
    // has been through it; a few more polls, and still no run.
    TapAudio(Detector, 2000, true);
    TapAudio(Detector, 1000);
    REQUIRE(WaitForBoundary(Detector));
    std::this_thread::sleep_for(std::chrono::milliseconds(100)); // 10 polls
    CHECK(Loaded(Detector));
    CHECK(State.Runs == 0);

    // Paused past IdleUnloadMs: the classifier goes, the gaps still count.
    REQUIRE(WaitFor([&] { return !Loaded(Detector); }));
    TapAudio(Detector, 2000, true);
    TapAudio(Detector, 200);
    CHECK(WaitForBoundary(Detector));

    // Resumed: reloaded, and inference runs again.
    Detector.SetPaused(false);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    TapAudio(Detector, 1000);
    REQUIRE(WaitFor([&] { return State.Runs > 0; }));
    CHECK(State.Loads == 2);
}

TEST(RunFinishingAfterANewSpellIsDropped)
{
    // Inference on the old spell's audio still running when another
    // binding takes over: its scores must not reach the new session.
    FakeState State;
    State.SpinUs = 200000;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    TapAudio(Detector, 1000);
    REQUIRE(WaitFor([&] { return State.bClassifying.load(); }));
    Detector.TakeEvents();
    Detector.SetActive(true, 2);
    REQUIRE(WaitFor([&] { return State.Runs > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // a few polls: nothing new tapped, no new run
    CHECK(State.Runs == 1);
    CHECK(CountScores(Detector.TakeEvents()) == 0);
}

TEST(PausedUnloadMissesNoAudio)
{
    // A big session can take a while to tear down: a gap ending meanwhile
    // still counts.
    FakeState State;
    State.TeardownMs = 400;
    ContentDetectorTuning Tuning = FastTuning();
    Tuning.IdleUnloadMs = 100;
    ContentDetector Detector(FakeBackend(State), Tuning);
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    Detector.SetPaused(true);

    REQUIRE(WaitFor([&] { return State.bTearingDown.load(); }));
    TapAudio(Detector, 2000, true);
    TapAudio(Detector, 200);
    CHECK(State.bTearingDown); // all of it tapped mid-teardown
    CHECK(WaitForBoundary(Detector));
}

TEST(PausedDetectorKeepsListeningAfterADeviceChange)
{
    FakeState State;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    Detector.SetPaused(true);
    Detector.SetDevice(InferenceDevice::Cpu); // unloads; paused, no reload
    REQUIRE(WaitFor([&] { return !Loaded(Detector); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // tap back on, if it is

    TapAudio(Detector, 2000, true);
    TapAudio(Detector, 200);
    CHECK(WaitForBoundary(Detector));
}

TEST(TrackBoundaryIsStampedWhenItWasHeard)
{
    FakeState State;
    ContentDetectorTuning Tuning = FastTuning();
    Tuning.PollIntervalMs = 300; // drained up to 300 ms after it's heard
    ContentDetector Detector(FakeBackend(State), Tuning);
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    Detector.SetPaused(true);

    // The gap, then sound tapped in real time (paced to the clock, so a
    // slow test thread catches up rather than drifting).
    TapAudio(Detector, 2000, true);
    const auto SoundStart = std::chrono::steady_clock::now();
    const int64_t SoundStartMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(SoundStart.time_since_epoch()).count();
    for (int Tapped = 0; Tapped < 800;)
    {
        // TapAudio works in 10 ms blocks.
        const auto Elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - SoundStart)
                                 .count();
        const int Due = static_cast<int>(Elapsed / 10 + 1) * 10;
        if (Due > Tapped)
        {
            TapAudio(Detector, Due - Tapped);
            Tapped = Due;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // Within a chunk (100 ms) and some scheduling slack of when the sound
    // started - not whenever the worker happened to drain it.
    const std::optional<DetectionEvent> Boundary = WaitForBoundary(Detector);
    REQUIRE(Boundary);
    CHECK(Boundary->AtMs >= SoundStartMs - 50);
    CHECK(Boundary->AtMs <= SoundStartMs + 150);
}

TEST(LoadFailureMakesItUnavailableUntilTheDeviceChanges)
{
    FakeState State;
    State.LoadVerdict = AutoDetectAvailability::NoRuntime;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Detector.Availability() == AutoDetectAvailability::NoRuntime; }));

    // Re-probing doesn't override what a real load found.
    Detector.RefreshAvailability();
    CHECK(Detector.Availability() == AutoDetectAvailability::NoRuntime);
    CHECK(State.Loads == 1);

    State.LoadVerdict = AutoDetectAvailability::Ok;
    Detector.SetDevice(InferenceDevice::Cpu);
    CHECK(Detector.Availability() == AutoDetectAvailability::Ok);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    CHECK(State.Loads == 2);
}

TEST(TooSlowGivesUp)
{
    FakeState State;
    State.SpinUs = 4000; // 4 ms at 1% needs 400 ms between runs; the max is 200
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    TapAudio(Detector, 2000);
    REQUIRE(WaitFor([&] { return Detector.Availability() == AutoDetectAvailability::TooSlow; }));
    CHECK(State.Runs == 3);
    REQUIRE(WaitFor([&] { return !Loaded(Detector); }));
}

TEST(RaisingTheCpuLimitRetriesAfterTooSlow)
{
    FakeState State;
    State.SpinUs = 4000; // too slow at 1% (see TooSlowGivesUp)
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    TapAudio(Detector, 2000);
    REQUIRE(WaitFor([&] { return Detector.Availability() == AutoDetectAvailability::TooSlow; }));

    SchedulerTuning Cadence = FastTuning().Scheduler;
    Cadence.MaxDutyCycle = 0.05f; // 4 ms at 5%: 80 ms, inside the 200 ms max
    Detector.SetCadence(Cadence);
    CHECK(Detector.Availability() == AutoDetectAvailability::Ok);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    const int RunsBefore = State.Runs;
    TapAudio(Detector, 2000);
    REQUIRE(WaitFor([&] { return State.Runs >= RunsBefore + 4; }));
    CHECK(Detector.Availability() == AutoDetectAvailability::Ok);
}

TEST(ChosenModelLoadsOrTheNextSmallerInstalledOne)
{
    FakeState State;
    State.Installed = AutoDetectModelBit(AutoDetectModel::Fast) | AutoDetectModelBit(AutoDetectModel::Balanced);
    ContentDetector Detector(FakeBackend(State), FastTuning());
    CHECK(Detector.Stats().InstalledModels == State.Installed);
    Detector.SetModel(AutoDetectModel::Accurate); // not installed
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    CHECK(State.LastModel == static_cast<int>(AutoDetectModel::Balanced));
    CHECK(Detector.Stats().Model == AutoDetectModel::Balanced);

    // A new choice reloads, and so does re-picking the same one (a
    // replaced file is read).
    Detector.SetModel(AutoDetectModel::Fast);
    REQUIRE(WaitFor([&] { return State.Loads == 2 && Loaded(Detector); }));
    CHECK(Detector.Stats().Model == AutoDetectModel::Fast);
    Detector.SetModel(AutoDetectModel::Fast);
    REQUIRE(WaitFor([&] { return State.Loads == 3 && Loaded(Detector); }));
}

TEST(TooSlowModelStepsDownToASmallerOne)
{
    FakeState State;
    State.Installed = 0b111;
    State.SlowFromModel = static_cast<int>(AutoDetectModel::Balanced);
    State.SlowSpinUs = 4000; // too slow at 1% (see TooSlowGivesUp)
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetModel(AutoDetectModel::Accurate);
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    CHECK(State.LastModel == static_cast<int>(AutoDetectModel::Accurate));
    // Accurate, then Balanced, are too slow; Fast fits and keeps running.
    // Each reload starts the window afresh, so keep the audio coming.
    REQUIRE(WaitFor([&] {
        TapAudio(Detector, 50);
        return State.LastModel == static_cast<int>(AutoDetectModel::Fast) && Loaded(Detector);
    }));
    CHECK(State.Loads == 3);
    const int RunsBefore = State.Runs;
    TapAudio(Detector, 2000);
    REQUIRE(WaitFor([&] { return State.Runs >= RunsBefore + 4; }));
    CHECK(Detector.Availability() == AutoDetectAvailability::Ok);
    CHECK(Detector.Stats().Model == AutoDetectModel::Fast);

    // A bigger budget tries the chosen model again.
    SchedulerTuning Cadence = FastTuning().Scheduler;
    Cadence.MaxDutyCycle = 0.05f;
    Detector.SetCadence(Cadence);
    REQUIRE(WaitFor([&] { return State.LastModel == static_cast<int>(AutoDetectModel::Accurate) && Loaded(Detector); }));
}

TEST(SmallestModelTooSlowStillGivesUp)
{
    FakeState State;
    State.Installed = AutoDetectModelBit(AutoDetectModel::Fast) | AutoDetectModelBit(AutoDetectModel::Balanced);
    State.SpinUs = 4000; // every model too slow
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetModel(AutoDetectModel::Balanced);
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    REQUIRE(WaitFor([&] {
        TapAudio(Detector, 50);
        return Detector.Availability() == AutoDetectAvailability::TooSlow;
    }));
    CHECK(State.LastModel == static_cast<int>(AutoDetectModel::Fast));
    CHECK(State.Loads == 2);
}

TEST(IdleUnloadAndReload)
{
    FakeState State;
    ContentDetector Detector(FakeBackend(State), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    Detector.SetActive(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(Loaded(Detector)); // not straight away: bindings flicker
    REQUIRE(WaitFor([&] { return !Loaded(Detector); }));

    Detector.SetActive(true, 2);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    CHECK(State.Loads == 2);
}

TEST(FailingAcceleratorFallsBackToTheCpu)
{
    FakeState State;
    State.bAcceleratorFails = true;
    ContentDetector Detector(FakeBackend(State, true), FastTuning());
    Detector.SetActive(true, 1);
    REQUIRE(WaitFor([&] { return Loaded(Detector); }));
    CHECK(Detector.Stats().DeviceLabel == "NPU (fake)");
    TapAudio(Detector, 1000);
    REQUIRE(WaitFor([&] { return Detector.Stats().DeviceLabel == "CPU"; }));
    CHECK(Detector.Availability() == AutoDetectAvailability::Ok);
    CHECK(State.CpuLoads == 1);
}

RAMKOLFX_TEST_MAIN()
