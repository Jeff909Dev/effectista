#pragma once

// Everything the plugin keeps: the host parameters (APVTS), the step grid, the preset and the internal
// clock. The bridge's commands land here (apply) and the EngineState is drawn from here (view).
// It saves and restores the plugin's state. The audio thread reads only atomics: the APVTS's raw
// values (params), the grid (grid) and the transport (transport).

#include "../audio/Banks.h"
#include "Command.h"
#include "Presets.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <set>

namespace dfx
{

/** The transport as the audio thread last played it, and the internal clock's controls. Any thread. */
struct TransportState
{
    std::atomic<double> ppq { 0 }, bpm { kInternalBpmDefault };
    std::atomic<bool> playing { false }, fromHost { false };
    std::atomic<double> internalBpm { kInternalBpmDefault };
    std::atomic<bool> internalPlaying { false };
};

/** The grid for the audio thread: one atomic per field.
    A grid that changes between two loads plays half old for one block, never torn inside
    a sample. The rows' on, amount and option are parameters (ParamAtomics). */
struct SharedGrid
{
    std::atomic<int> steps { 16 };
    std::atomic<int> rate { (int) StepRate::sixteenth };
    std::array<std::atomic<std::uint32_t>, kStepKinds> mask {};

    /** Message thread. */
    void set (const StepFx& fx);
    /** Audio thread: steps, rate and each row's steps; the rows' parameters at their defaults. */
    StepFx read() const;
};

/** The APVTS's raw values by meaning, for the audio thread. A bool is 0 or 1, a choice its index. */
struct ParamAtomics
{
    std::atomic<float>* mode = nullptr;
    std::atomic<float>* mix = nullptr;
    std::atomic<float>* output = nullptr;
    std::atomic<float>* bypass = nullptr;
    std::atomic<float> *buildOn {}, *amount {}, *length {}, *drop {}, *bank {}, *roll {}, *color {}, *colorType {}, *volume {};
    std::atomic<float> *autoPressed {}, *rollBank {}, *rollPad {}, *hitBank {}, *hitPad {};
    std::array<std::atomic<float>*, 3> leverOn {}, leverType {};
    std::array<std::atomic<float>*, 4> pads {};
    BuildControls build() const;
    /** SINGLE: on, amount, a, b of each kind. */
    std::array<std::array<std::atomic<float>*, 4>, kSingleKinds> single {};
    /** STEP: each row's on, amount and option; nullptr where the row has none. */
    std::array<std::atomic<float>*, kStepKinds> stepOn {}, stepAmount {}, stepOption {};
};

class PluginState final : private juce::AudioProcessorValueTreeState::Listener
{
public:
    PluginState (juce::AudioProcessor& processor, bool standalone, const juce::File& catalog = {});
    ~PluginState() override;

    juce::AudioProcessorValueTreeState apvts;
    TransportState transport;
    SharedGrid grid;
    ParamAtomics params;
    const bool standalone;
    Banks banks;
    void reportBuild (bool value, AutoRun run)
    {
        if (run != reported)
        {
            reported = run;
            startPpq.store (run.startPpq);
            bars.store (run.bars);
            running.store (run.running);
            ++changes;
        }
        if (dropped.load() != value)
        {
            dropped.store (value);
            ++changes;
        }
    }

    /** Message thread. The reason it was rejected, or nothing. */
    std::optional<std::string> apply (const Command& command);

    /** Message thread. EngineState. */
    EngineView view() const;
    SingleFx single() const;
    /** The grid with each row's on, amount and option from its parameters. */
    StepFx stepFx() const;

    /** Rises with every change the UI should see: a parameter from any thread (the host's
        automation and bypass included), the grid, the preset or the internal clock. */
    std::uint64_t serial() const { return changes.load (std::memory_order_relaxed) + banks.changes.load(); }

    /** Any thread: the APVTS state with the grid, the preset and the internal tempo. */
    juce::MemoryBlock save();
    /** Message thread. False when the data is not this plugin's state; nothing changes then. */
    bool restore (const void* data, int size);

private:
    void parameterChanged (const juce::String&, float) override;
    void setParam (const std::string& id, double value);
    /** True when the step count, rate or painted cells changed. */
    bool setGrid (const StepFx& fx);

    AutoRun reported; // audio thread only
    std::atomic<bool> dropped { false }, running { false };
    std::atomic<double> startPpq { 0 };
    std::atomic<int> bars { 8 };
    mutable std::mutex lock;   // gridState, presetName: the message thread and a host's save
    StepFx gridState;
    std::string presetName = kDefaultPreset;
    std::set<std::string> gestures;   // message thread: the parameters inside a param.gesture
    std::atomic<std::uint64_t> changes { 0 };
};

} // namespace dfx
