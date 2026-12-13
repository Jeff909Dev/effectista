#include "BuildChain.h"

namespace dfx
{
void BuildMotion::prepare (double rate)
{
    started = down = armed = false;
    last = {};
    remaining = leaving = 0;
    previousAmount = 0;
    run = {};
    autoDown = false;
    automatic = 0;
    cancelling = 0;
    cancelLength = std::max (1, (int) std::round (rate * 0.050));
    fadeLength = std::max (1, (int) std::round (rate * 0.010));
    amount.prepare (rate, 0.020);
    for (auto& s : levers)
        s.prepare (rate, 0.020);
}

BuildFrame BuildMotion::next (const BuildControls& b, double ppq, bool playing)
{
    last.fireHit = last.clearTails = false;
    if (! b.on)
    {
        armed = down = autoDown = false;
        run = last.run = {};
        automatic = 0;
        cancelling = 0;
        if (++leaving > fadeLength)
        {
            started = false;
            last = {};
            remaining = 0;
        }
        return last;
    }
    leaving = 0;
    if (b.autoPressed && ! autoDown)
    {
        armed = false;
        if (run.running)
        {
            run.running = false;
            cancelFrom = automatic;
            cancelling = cancelLength;
        }
        else
        {
            last.dropped = false;
            cancelling = 0;
            const double start = playing ? (double) (stepUnder (ppq, 4) + 1) * 4 : ppq;
            run = { true, start, 4 << b.length };
        }
    }
    autoDown = b.autoPressed;
    if (run.running)
    {
        // The host and the chunk may reach the same beat a few ulps apart.
        // Keep the shifter asleep on the exact 75% sample in either case.
        const double elapsed = ppq - run.startPpq;
        const double beat = std::round (elapsed);
        const double position = std::abs (elapsed - beat) < 1e-9 ? beat : elapsed;
        automatic = std::clamp (position / (4 * run.bars), 0.0, 1.0);
    }
    else if (cancelling > 0)
        automatic = cancelFrom * --cancelling / cancelLength;

    if (! last.dropped && b.drop && ! down)
    {
        boundary = (double) (stepUnder (ppq, 4) + 1) * 4;
        armed = true;
    }
    down = b.drop;
    const bool finished = run.running && ppq + 1e-9 >= run.startPpq + 4 * run.bars;
    if (finished || (armed && (! playing || ppq + 1e-9 >= boundary)))
    {
        if (! started) last = contributions (b);
        armed = false;
        last.fireHit = true;
        last.dropped = ! run.running && b.amount >= 0.05;
        run.running = false;
        cancelling = 0;
        automatic = 0;
        remaining = fadeLength;
    }
    else if (last.dropped && previousAmount >= 0.05 && b.amount < 0.05)
        last.dropped = false;
    previousAmount = b.amount;

    // Fade the complete parallel path against dry, including both returns, but
    // never the hit. The last sample flushes all memory except the sampler.
    if (remaining > 0)
    {
        last.wet = (float) --remaining / (float) fadeLength;
        if (remaining == 0)
        {
            last.clearTails = true;
            amount.snap (0);
            for (auto& s : levers) s.snap (0);
            last.macro = {};
            last.gateDepth = 0;
            last.spiral = 0;
            last.spiralOn = false;
        }
    }
    else if (! last.dropped)
        last = contributions (b);
    last.run = run;
    return last;
}

BuildFrame BuildMotion::contributions (const BuildControls& b)
{
    enum Type { noise, filter, spiral, verb, roll, pitch };
    std::array<bool, 6> held {};
    for (size_t i = 0; i < b.leverOn.size(); ++i)
        if (b.leverOn[i])
            held[(size_t) b.leverType[i]] = true;
    const auto smooth = [this] (dsp::Smoothed& s, float target) {
        if (! started)
            s.snap (target);
        s.target = target;
        if (target == 0 && s.value < 1e-5f)
            s.snap (0);
        return s.next();
    };
    const float value = smooth (amount, (float) b.amount);
    // Compare settled controls in plain units so e.g. .7f never misses the .7 threshold.
    auto m = buildMacro (std::max (automatic, amount.resting() ? b.amount : (double) value));
    for (size_t i = 0; i < levers.size(); ++i)
        smooth (levers[i], held[i] ? 1.0f : 0.0f);
    started = true;
    m.noise = std::max (m.noise, (double) levers[noise].value);
    m.filter = std::max (m.filter, (double) levers[filter].value);
    m.verb = std::max (m.verb, 0.6 * levers[verb].value);
    const double rollPitch = m.pitch;
    m.pitch = std::max (m.pitch, 12.0 * levers[pitch].value);
    return { m, levers[spiral].value, held[spiral], levers[roll].value, rollPitch };
}

void BuildEcho::prepare (double rate)
{
    for (auto& channel : line)
        channel.resize ((size_t) std::ceil (4 * rate) + 1);
    tap.prepare (rate, kDelayXfadeMs);
    coefficient = (float) (1 - std::exp (-2 * dsp::kPi * kDelayDampHz / rate));
    reset();
}

void BuildEcho::reset()
{
    if (! empty)
        for (auto& channel : line)
            std::fill (channel.begin(), channel.end(), 0);
    tap.reset();
    empty = true;
    write = 0;
    damp = {};
}

Pair BuildEcho::process (Pair in, double bps, double beats, float send, float feedback)
{
    if (empty && send == 0)
        return {};
    const int delay = (int) std::clamp (std::round (beats / bps), 1.0, (double) line[0].size() - 1);
    const auto out = tap.read (line, write, delay, empty);
    for (size_t i = 0; i < 2; ++i)
    {
        damp[i] += coefficient * (out[i] - damp[i]);
        line[i][(size_t) write] = send * in[i] + feedback * damp[i];
    }
    empty = false;
    if (++write == (int) line[0].size())
        write = 0;
    return out;
}

void BuildChain::prepare (double sampleRate)
{
    rate = sampleRate;
    sampler.prepare (rate);
    gate.prepare (rate, 0.002);
    spiral.prepare (rate);
    juce::Reverb::Parameters p;
    p.roomSize = 0.85f;
    p.damping = 0.3f;
    p.dryLevel = 0;
    p.wetLevel = 1;
    reverb.setParameters (p);
    reverb.setSampleRate (rate);
    reset();
}

void BuildChain::reset()
{
    sampler.reset();
    clearEffects();
}

void BuildChain::clearEffects()
{
    hp = {};
    noise.reset();
    random = Mulberry32 (0x51a1u);
    gate.snap (0);
    reverb.reset();
    spiral.reset();
    spiralOn = false;
    spiralBeats = 0;
}

Pair BuildChain::process (Pair dry, Pair shifted, const BuildFrame& frame, double ppq, double bps, const Sampler::Output& samples)
{
    if (frame.clearTails)
        clearEffects();
    const auto& m = frame.macro;
    Pair x = m.pitch > 0 ? shifted : dry;
    for (size_t i = 0; i < 2; ++i)
        x[i] += samples.roll[i];
    const auto warp = [this] (double hz) { return (float) std::tan (dsp::kPi * std::min (hz / rate, 0.49)); };
    if (m.filter > 0)
    {
        const float g = warp (20 * std::pow (100, m.filter));
        for (size_t i = 0; i < 2; ++i)
        {
            float low;
            hp[i].process (x[i], g, 1, low, x[i]);
        }
    }
    else
        hp = {};

    gate.target = (stepUnder (ppq, 0.125) & 1) != 0 ? 1.0f : 0.0f;
    const float gain = 1 - frame.gateDepth * gate.next();
    float added = 0;
    if (m.noise > 0)
    {
        const float g = warp (400 * std::pow (20, m.noise));
        constexpr float k = 0.7f;
        const float white = (float) (2 * random.next() - 1);
        float low, high;
        noise.process (white, g, k, low, high);
        // TPT band-pass variance for uniform [-1,1] white noise. Keep level independent of rate.
        const float variance = g / (3 * k * (1 + g * (g + k)));
        added = (white - low - high) / (k * std::sqrt (variance)) * (float) (0.25 * m.noise * m.noise);
    }
    Pair send;
    for (size_t i = 0; i < 2; ++i)
    {
        x[i] = gain * x[i] + added;
        send[i] = x[i] * (float) m.verb + samples.space[i];
    }
    reverb.processStereo (&send[0], &send[1], 1);
    for (size_t i = 0; i < 2; ++i)
        x[i] += send[i];

    if (frame.spiralOn && ! spiralOn)
        spiralBeats = 0;
    spiralOn = frame.spiralOn;
    const double tap = 0.25 / (1 << (int) std::min (3.0, std::floor (spiralBeats + 1e-9)));
    const auto echo = spiral.process (x, bps, tap, frame.spiral, 0.8f);
    if (spiralOn)
        spiralBeats += bps;
    for (size_t i = 0; i < 2; ++i)
    {
        x[i] += echo[i];
        if (frame.wet < 1 && frame.wet > 0)
            x[i] = dry[i] + frame.wet * (x[i] - dry[i]);
    }
    return x;
}
} // namespace dfx
