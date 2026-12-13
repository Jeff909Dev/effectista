#pragma once

#include "../domain/Build.h"
#include "../domain/Command.h"
#include "Banks.h"
#include "Dsp.h"

namespace dfx
{
using Pair = std::array<float, 2>;

/** Computed once at Signalsmith's analysis centre, heard at the output latency. */
struct BuildFrame
{
    BuildMacro macro {};
    float spiral = 0;
    bool spiralOn = false;
    float gateDepth = 0;
    double rollPitch = 0;
    bool fireHit = false, dropped = false, clearTails = false;
    float wet = 1;
    AutoRun run {};
};

class BuildMotion
{
public:
    void prepare (double rate);
    BuildFrame next (const BuildControls&, double ppq, bool playing);
    bool active() const { return started; }

private:
    BuildFrame contributions (const BuildControls&);
    BuildFrame last;
    int fadeLength = 0, remaining = 0, leaving = 0;
    bool started = false, down = false, armed = false;
    double boundary = 0, previousAmount = 0;
    AutoRun run;
    bool autoDown = false;
    double automatic = 0, cancelFrom = 0;
    int cancelLength = 0, cancelling = 0;
    dsp::Smoothed amount;
    std::array<dsp::Smoothed, 6> levers;
};

class BuildEcho
{
public:
    void prepare (double rate);
    void reset();
    Pair process (Pair in, double beatsPerSample, double beats, float send, float feedback);

private:
    std::array<std::vector<float>, 2> line;
    dsp::DelayTap tap;
    Pair damp {};
    float coefficient = 0;
    int write = 0;
    bool empty = true;
};

class Sampler
{
public:
    void prepare (double sampleRate);
    void reset();
    void observe (const BuildControls& b) { down = b.pads; }
    struct Output { Pair bus {}, space {}, roll {}; };
    Output process (const BuildControls&, Banks::Selection, double ppq, double bps, bool playing, const BuildFrame&);

private:
    struct Head
    {
        double position = 0;
        int age = 0;
        bool active = false;
        Pair read (const Sample&, double speed, double decay);
    };
    struct Voice
    {
        Head current, previous;
        int remaining = 0;
        void trigger (int fadeSamples);
        Pair read (const Sample&, double speed, double decayRate, int fadeSamples);
    };
    Voice rollVoice, hitVoice;
    SoundChoice rollChoice, hitChoice;
    bool advancing = false;
    double rate = 0, lastPpq = 0, nextBeat = 0;
    int fade = 0, lastPad = -1, roll = 0, bank = -1;
    bool started = false, swung = false;
    std::array<Voice, 4> voices {};
    std::array<bool, 4> down {};
    std::array<dsp::TptSvf, 2> filters;
    dsp::Smoothed color, volume;
    BuildEcho echo;
};

class BuildChain
{
public:
    void prepare (double rate);
    void reset();
    Pair process (Pair dry, Pair shifted, const BuildFrame&, double ppq, double beatsPerSample, const Sampler::Output&);
    Sampler sampler;

private:
    void clearEffects();
    double rate = 0, spiralBeats = 0;
    bool spiralOn = false;
    BuildEcho spiral;
    std::array<dsp::TptSvf, 2> hp;
    dsp::Smoothed gate;
    Mulberry32 random { 0 };
    dsp::TptSvf noise;
    juce::Reverb reverb;
};
} // namespace dfx
