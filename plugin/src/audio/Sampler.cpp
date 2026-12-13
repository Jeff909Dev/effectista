#include "BuildChain.h"

namespace dfx
{
namespace
{
    constexpr std::array<double, 11> rates { 0, 0.125, 0.25, 0.5, 1, 2, 1.0 / 6, 1.0 / 3, 2.0 / 3, 0.75, 4 };
    enum Color { filter, pitch, decay, swing, echoSend, spaceSend };
}

void Sampler::prepare (double sampleRate)
{
    rate = sampleRate;
    down = {};
    fade = std::max (1, (int) std::round (rate * 0.002));
    color.prepare (rate, 0.020);
    volume.prepare (rate, 0.020);
    echo.prepare (rate);
    reset();
}

void Sampler::reset()
{
    bank = lastPad = -1;
    started = false;
    roll = 0;
    voices = {};
    rollVoice = hitVoice = {};
    advancing = false;
    filters = {};
    echo.reset();
}

Pair Sampler::Head::read (const Sample& sample, double speed, double decayRate)
{
    if (! active || position >= (double) sample.frames.size())
    {
        active = false;
        return {};
    }
    const size_t index = (size_t) position;
    const auto& a = sample.frames[index];
    const auto& b = sample.frames[std::min (index + 1, sample.frames.size() - 1)];
    const float fraction = (float) (position - (double) index);
    const float gain = decayRate > 0 ? (float) std::exp (-age * decayRate) : 1;
    ++age;
    position += speed;
    return { gain * (a[0] + fraction * (b[0] - a[0])), gain * (a[1] + fraction * (b[1] - a[1])) };
}

void Sampler::Voice::trigger (int fadeSamples)
{
    previous = current;
    remaining = current.active ? fadeSamples : 0;
    current = { 0, 0, true };
}

Pair Sampler::Voice::read (const Sample& sample, double speed, double decayRate, int fadeSamples)
{
    auto x = current.read (sample, speed, decayRate);
    if (remaining > 0)
    {
        const auto old = previous.read (sample, speed, decayRate);
        const float weight = (float) remaining-- / (float) fadeSamples;
        for (size_t j = 0; j < 2; ++j)
            x[j] += weight * old[j];
    }
    return x;
}

Sampler::Output Sampler::process (const BuildControls& b, Banks::Selection selection, double ppq, double bps,
                                  bool playing, const BuildFrame& frame)
{
    Output out;
    const auto* sounds = selection.bank;
    const int index = sounds ? sounds->index : -1;
    if (bank != index)
    {
        bank = index;
        voices = {};
        filters = {};
        echo.reset();
        lastPad = -1;
    }
    color.target = (float) b.color;
    volume.target = (float) b.volume;
    if (! started)
    {
        color.snap (color.target);
        volume.snap (volume.target);
        started = true;
    }
    const double c = color.next();
    const float gain = (float) std::pow (10.0, volume.next() / 20.0);
    const auto trigger = [&] (size_t i) {
        if (! sounds) return;
        voices[i].trigger (fade);
        lastPad = (int) i;
    };
    bool pressed = false;
    for (size_t i = 0; i < down.size(); ++i)
        if (b.pads[i] && ! down[i])
        {
            trigger (i);
            pressed = true;
        }
    observe (b);

    const int wanted = playing ? b.roll : 0;
    if (wanted > 0)
    {
        const double r = rates[(size_t) wanted];
        if (wanted != roll || ppq < lastPpq || ppq > lastPpq + 2 * bps)
        {
            // Engagement is strictly after now. A locate onto the grid plays that grid line.
            const auto cell = stepUnder (ppq, r);
            const bool landed = wanted == roll && std::abs (ppq - (double) cell * r) < 1e-9;
            nextBeat = (double) (cell + (landed ? 0 : 1)) * r;
            swung = false;
        }
        const double offset = swung && b.colorType == swing && c > 0 ? c * r / 3 : 0;
        if (ppq + 1e-9 >= nextBeat + offset)
        {
            if (lastPad >= 0)
            {
                if (! pressed) trigger ((size_t) lastPad);
                swung = ! swung;
            }
            nextBeat += r;
        }
    }
    const auto speed = [=, this] (const Sample& sample) {
        return sample.bpm > 0 ? bps * rate * 60 / sample.bpm : 1.0;
    };
    const int hits = frame.macro.rate;
    if (rollChoice != b.rollSound || ! selection.roll || ! hits)
        rollVoice = {};
    rollChoice = b.rollSound;
    if (selection.roll && hits)
    {
        // Compare both positions on today's grid. A division change by itself is not a hit.
        const double period = 1.0 / hits;
        const auto cell = stepUnder (ppq, period);
        const bool continuous = advancing && ppq >= lastPpq && ppq <= lastPpq + 2 * bps;
        const bool crossed = continuous ? stepUnder (lastPpq, period) < cell
                                        : std::abs (ppq - (double) cell * period) < 1e-9;
        if (playing && crossed && frame.wet == 1) rollVoice.trigger (fade);
        if (rollVoice.current.active || rollVoice.remaining)
        {
            out.roll = rollVoice.read (*selection.roll, speed (*selection.roll) * std::exp2 (frame.rollPitch / 12), 0, fade);
            const float level = gain * (float) std::pow (10.0, frame.macro.rollDb / 20);
            for (auto& x : out.roll) x *= level;
        }
    }
    advancing = playing;
    lastPpq = ppq;
    roll = wanted;
    // A drop does not change the last manual pad or pass through COLOR.
    if (hitChoice != b.hitSound || ! selection.hit) hitVoice = {};
    hitChoice = b.hitSound;
    if (selection.hit)
    {
        if (frame.fireHit) hitVoice.trigger (fade);
        if (hitVoice.current.active || hitVoice.remaining)
        {
            out.bus = hitVoice.read (*selection.hit, speed (*selection.hit), 0, fade);
            for (auto& x : out.bus) x *= gain;
        }
    }
    if (! sounds) return out;

    const double transpose = b.colorType == pitch ? std::exp2 (c) : 1;
    const double decayRate = b.colorType == decay && c < 0 ? 1 / (rate * 2 * std::pow (0.02, -c)) : 0;
    Pair bus {};
    for (size_t i = 0; i < voices.size(); ++i)
    {
        auto& voice = voices[i];
        const auto& sample = sounds->pads[i];
        const auto x = voice.read (sample, transpose * speed (sample), decayRate, fade);
        for (size_t j = 0; j < 2; ++j)
            bus[j] += x[j];
    }
    if (b.colorType == filter && c != 0)
    {
        const double hz = c < 0 ? 20000 * std::pow (0.01, -c) : 20 * std::pow (1000, c);
        const float g = (float) std::tan (dsp::kPi * std::min (0.49, hz / rate));
        for (size_t i = 0; i < 2; ++i)
        {
            float low, high;
            filters[i].process (bus[i], g, 1.414f, low, high);
            bus[i] = c < 0 ? low : high;
        }
    }
    else
        filters = {};
    const float send = (float) std::abs (c);
    const auto returned = echo.process (bus, bps, 0.75, b.colorType == echoSend ? send : 0, 0.5f);
    for (size_t i = 0; i < 2; ++i)
    {
        bus[i] = (bus[i] + returned[i]) * gain;
        out.bus[i] += bus[i];
        out.space[i] = b.colorType == spaceSend ? bus[i] * send : 0;
    }
    return out;
}
} // namespace dfx
