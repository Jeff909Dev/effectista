#pragma once

// The audio engine (shared/contract.ts § Modes, § Global): SINGLE, STEP, BUILD UPS, the 10 ms mode
// crossfade, MIX, OUTPUT and BYPASS, at PITCH's constant latency.
//
// Two timelines. The live one is what arrives: it goes into the capture (the input's last 20 s)
// and into PITCH's shifter. Rings keep transport and controls by input sample. The shifter reads
// transposition at its analysis centre. Everything else reads audio, transport and controls
// `latency()` samples later. The shifter's output lands on that delayed timeline by itself, so
// every path (each dry, a kind that is off, STEP, BYPASS) is the input delayed by the same amount
// and the host's delay compensation lines it all up.
//
// The work is cut into chunks of kChunk samples aligned on the count of samples received, whatever
// the host's block, so what plays never depends on the block size. Parameters are read once a
// chunk. prepare() allocates; process() never allocates, locks or logs.

#include "../domain/PluginState.h"
#include "BuildChain.h"
#include "Capture.h"
#include "Dsp.h"
#include "SingleChain.h"
#include "StepEngine.h"

#include <signalsmith-stretch/signalsmith-stretch.h>

#include <vector>

namespace dfx
{

class Analyser;

/** The transport at a block's first sample, as the processor resolved it. */
struct Transport
{
    double ppq = 0, beatsPerSample = 0;
    bool playing = false;
};

class Engine
{
public:
    Engine (const ParamAtomics& params, const SharedGrid& grid, Banks& banks);

    /** Allocates the capture, the timeline, the shifter and the reverbs; the smoothers snap to the
        parameters. Not on the audio thread. */
    void prepare (double sampleRate);
    /** PITCH's latency at the prepared rate, in samples: inputLatency() + outputLatency() of the
        shifter (presetDefault). What the plugin reports, and the delay of every path. */
    int latency() const { return delay; }

    /** Plays n samples in place. The spectrogram's taps hear the delayed input (`inputTap`) and
        the output (`outputTap`, with each sample's ppq), on the same timeline. Audio thread. */
    void process (float* left, float* right, int n, const Transport& transport, Analyser* inputTap, Analyser* outputTap);

    /** What plays at the last block's first sample: the delayed timeline's transport, which is
        what the host's delay compensation lets the user hear then (shared/contract.ts § Transport). */
    Transport heard() const { return heardAtBlock; }

    AutoRun autoRun() const { return heardRun; }
    bool dropped() const { return heardDrop; }

    static constexpr int kChunk = SingleChain::kMaxChunk;
    static_assert (kChunk == StepEngine::kMaxChunk);

private:
    /** One sample's transport, on the timeline ring. */
    struct Moment
    {
        double ppq = 0, beatsPerSample = 0;
        bool playing = false;
        BuildFrame build;
    };

    /** What the audio thread reads of the parameters, once a chunk. */
    struct Controls
    {
        bool stepMode = false, bypass = false;
        float mix = 1, gain = 1;
        BuildControls build;
        SingleControls single {};
        float shift = 0;   // PITCH's semitones and cents
        StepControls steps;
        friend bool operator== (const Controls&, const Controls&) = default;
    };
    Controls read() const;

    struct Snapshot
    {
        Controls controls;
        std::int64_t until = INT64_MAX;   // first input sample of the next snapshot
    };
    void recordControls (std::int64_t first);
    /** Advance one reader and shorten n if a change falls inside the chunk. */
    const Controls& controlsAt (std::int64_t first, size_t& reader, int& n) const;

    void chunk (float* left, float* right, int n, const Transport& transport, const Controls& c, Analyser* inputTap, Analyser* outputTap);
    void analyseBuild (std::int64_t first, int n);
    void shift (std::int64_t first, float* left, float* right, float* outL, float* outR, int n);
    /** The shifter, back from a rest: it plays the capture's last `catchUp` samples before `first`. */
    void catchUpShifter (std::int64_t first);
    const Moment& momentAt (std::int64_t i) const;

    const ParamAtomics& params;
    const SharedGrid& grid;
    Banks& banks;

    double rate = 48000;
    int delay = 0;
    Capture capture;
    std::vector<Moment> timeline;
    std::int64_t timelineMask = 0;
    Moment before;   // the delayed timeline before the plugin started
    Transport heardAtBlock;
    std::vector<Snapshot> automation;
    size_t latest = 0, delayedReader = 0, pitchReader = 0;

    signalsmith::stretch::SignalsmithStretch<float> stretch { 0x1d1ce };
    float stretchShift = 0;
    bool shifterLive = true;   // it played the last chunk, so its output is the input `delay` before
    int catchUp = 0;

    BuildMotion motion;
    BuildChain buildChain;
    bool buildRan = false, heardDrop = false;
    AutoRun heardRun;
    size_t buildReader = 0;
    std::int64_t pitchFloor = 0;
    SingleChain single;
    bool singleRan = true;
    StepEngine step;
    bool stepRan = true;

    dsp::Smoothed lfo;   // FX_LFO's sine on the delayed timeline, 5 ms against transport jumps
    dsp::Ramp modeMix, buildMix, bypassMix;
    dsp::Smoothed mix, gain;
};

} // namespace dfx
