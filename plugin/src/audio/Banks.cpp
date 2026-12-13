#include "Banks.h"
#include "../domain/PluginState.h"
#include "Dsp.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace dfx
{
namespace
{
    Bank factoryBank (const char* name, const char* kind, const std::array<const char*, 4>& labels)
    {
        Bank bank { name, kind, "factory", {} };
        for (size_t i = 0; i < labels.size(); ++i)
            bank.pads[i].name = labels[i];
        return bank;
    }

    void describe (Bank& bank, const Sounds& sounds, double rate)
    {
        for (size_t i = 0; i < bank.pads.size(); ++i)
        {
            bank.pads[i].loaded = ! sounds.pads[i].frames.empty();
            bank.pads[i].seconds = (double) sounds.pads[i].frames.size() / rate;
        }
    }

    // Read a bounded window even for a very long file. One extra input frame
    // straddles the boundary for linear interpolation.
    void decode (Sample& sample, const juce::File& file, juce::AudioFormatManager& formats, double rate)
    {
        if (! file.existsAsFile()) return;
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (! reader || reader->lengthInSamples <= 0 || ! (reader->sampleRate > 0) || reader->numChannels == 0)
            return;
        const double ratio = reader->sampleRate / rate;
        const auto count = (size_t) std::round (std::min (120 * rate, (double) reader->lengthInSamples / ratio));
        constexpr int window = 8192;
        juce::AudioBuffer<float> input (2, window + 1);
        sample.frames.resize (count);
        juce::int64 start = -window;
        for (size_t i = 0; i < count; ++i)
        {
            const double pos = std::min ((double) i * ratio, (double) (reader->lengthInSamples - 1));
            const auto frame = (juce::int64) pos;
            if (frame >= start + window)
            {
                start = frame;
                const int n = (int) std::min<juce::int64> (window + 1, reader->lengthInSamples - start);
                if (! reader->read (&input, 0, n, start, true, true))
                {
                    sample.frames.clear();
                    return;
                }
            }
            const auto offset = (int) (frame - start);
            for (size_t channel = 0; channel < 2; ++channel)
            {
                const auto* data = input.getReadPointer (reader->numChannels == 1 ? 0 : (int) channel);
                const float a = data[offset], b = frame + 1 < reader->lengthInSamples ? data[offset + 1] : a;
                sample.frames[i][channel] = a + (float) (pos - (double) frame) * (b - a);
            }
        }
    }
}

Banks::Banks (const juce::File& file) : Thread ("Sampler")
{
    const auto json = file.existsAsFile() ? juce::JSON::parse (file) : juce::var {};
    if ((int) json["version"] == 1 && json["banks"].isArray())
        for (const auto& item : *json["banks"].getArray())
        {
            if (paths.size() == 62) break;
            Bank bank { item["name"].toString().toStdString(), item["kind"].toString().toStdString(), "user", {} };
            if (item["pads"].size() != 4 || (bank.kind != "classic" && bank.kind != "basic" && bank.kind != "complex"))
                continue;
            auto& files = paths.emplace_back();
            for (size_t i = 0; i < files.size(); ++i)
            {
                const auto& pad = item["pads"][(int) i];
                bank.pads[i].name = pad["name"].toString().toStdString();
                const double bpm = (double) pad["bpm"];
                if (bpm > 0 && std::isfinite (bpm)) bank.pads[i].bpm = bpm;
                const auto path = pad["path"].toString();
                if (path.startsWithChar ('/')) files[i] = juce::File (path);
            }
            catalog.push_back (std::move (bank));
        }
    catalog.push_back (factoryBank ("909 FACTORY", "classic", { "CLAP", "SNARE", "OPEN HAT", "CRASH" }));
    catalog.push_back (factoryBank ("BUILD FACTORY", "basic", { "NOISE RISER", "SWEEP DOWN", "SUB BOOM", "REVERSE CRASH" }));
}

Banks::~Banks()
{
    stopTimer();
    stopThread (-1);
}

void Banks::prepare (double sampleRate, const ParamAtomics& params)
{
    if (rate == sampleRate) return;
    stopThread (-1);
    {
        const std::scoped_lock guard (ownership);
        const auto init = [] (Slot& slot, const std::atomic<float>* bank, const std::atomic<float>* pad) {
            slot.pinned = slot.published = nullptr;
            slot.current.reset();
            slot.retired.clear();
            slot.bank = bank;
            slot.pad = pad;
            slot.last = { -1, -1 };
        };
        init (browse, params.bank, nullptr);
        init (roll, params.rollBank, params.rollPad);
        init (hit, params.hitBank, params.hitPad);
        rate = sampleRate;
        synthesize();
        ++changes;
    }
    if (! paths.empty())
    {
        startTimerHz (10);
        startThread();
    }
}

void Banks::describeView (EngineView& v) const
{
    const std::scoped_lock guard (ownership);
    v.banks = catalog;
    if (browse.current && browse.current->index == clamp (v.build.bank))
        describe (v.banks[(size_t) browse.current->index], *browse.current, rate);
    const auto sound = [this] (const Slot& slot, SoundChoice choice) {
        const auto bank = (size_t) clamp (choice.bank), pad = (size_t) choice.pad;
        auto info = catalog[bank].pads[pad];
        if (bank < paths.size())
            info.loaded = slot.current && slot.last == choice && ! slot.current->pads[pad].frames.empty();
        return info;
    };
    v.rollSound = sound (roll, v.build.rollSound);
    v.hitSound = sound (hit, v.build.hitSound);
}

void Banks::run()
{
    juce::AudioFormatManager formats;
    formats.registerFormat (new juce::WavAudioFormat(), true);
    formats.registerFormat (new juce::AiffAudioFormat(), false);
    while (! threadShouldExit())
    {
        for (auto* slot : { &browse, &roll, &hit })
        {
            const auto selection = [this, slot] {
                return SoundChoice { clamp ((int) slot->bank->load()), slot->pad ? (int) slot->pad->load() : -1 };
            };
            const auto wanted = selection();
            if (wanted == slot->last) continue;
            const size_t bank = (size_t) wanted.bank;
            std::unique_ptr<Sounds> next;
            if (bank < paths.size())
            {
                next = std::make_unique<Sounds>();
                next->index = wanted.bank;
                next->pad = wanted.pad;
                for (size_t i = 0; i < 4; ++i)
                {
                    if (threadShouldExit()) return;
                    if (wanted != selection()) { next.reset(); break; }
                    if (wanted.pad >= 0 && wanted.pad != (int) i) continue;
                    next->pads[i].bpm = catalog[bank].pads[i].bpm;
                    decode (next->pads[i], paths[bank][i], formats, rate);
                }
            }
            if ((bank < paths.size() && ! next) || threadShouldExit() || wanted != selection()) continue;
            const std::scoped_lock guard (ownership);
            if (slot->current) slot->retired.push_back (std::move (slot->current));
            slot->current = std::move (next);
            slot->published.store (slot->current.get());
            slot->last = wanted;
            ++changes;
        }
        wait (10);
    }
}

Banks::Selection Banks::acquire (const BuildControls& b)
{
    const auto sound = [this] (Slot& slot, SoundChoice choice) -> const Sample* {
        const auto* bank = acquire (slot, choice);
        return bank ? &bank->pads[(size_t) choice.pad] : nullptr;
    };
    return { acquire (browse, { b.bank, -1 }), sound (roll, b.rollSound), sound (hit, b.hitSound) };
}

const Sounds* Banks::acquire (Slot& slot, SoundChoice choice)
{
    const int index = clamp (choice.bank);
    if (index >= (int) paths.size())
    {
        slot.pinned.store (nullptr);
        return &factory[(size_t) index - paths.size()];
    }
    const auto matches = [=] (const Sounds* s) { return s && s->index == index && s->pad == choice.pad; };
    const auto* previous = slot.pinned.load();
    if (matches (previous)) return previous;
    const auto* bank = slot.published.load();
    slot.pinned.store (bank);
    // A replacement between load and pin may already have been reclaimed.
    // Validate before dereferencing. A miss costs at most this chunk.
    if (bank == slot.published.load() && matches (bank)) return bank;
    slot.pinned.store (nullptr);
    return nullptr;
}

void Banks::timerCallback()
{
    const std::scoped_lock guard (ownership);
    for (auto* slot : { &browse, &roll, &hit })
    {
        const auto* held = slot->pinned.load();
        std::erase_if (slot->retired, [held] (const auto& old) { return old.get() != held; });
    }
}

void Banks::synthesize()
{
    Mulberry32 rng (909);
    const auto white = [&] { return 2 * rng.next() - 1; };
    for (size_t j = 0; j < factory.size(); ++j)
        factory[j].index = (int) (paths.size() + j);
    const auto render = [this] (Sample& pad, double seconds, auto generator) {
        pad.frames.resize ((size_t) std::round (seconds * rate));
        for (size_t i = 0; i < pad.frames.size(); ++i)
        {
            const double t = (double) i / rate;
            const float x = (float) std::clamp (generator (t), -1.0, 1.0);
            pad.frames[i] = { x, x };
        }
    };
    constexpr double turn = 2 * dsp::kPi;
    auto& drums = factory[0].pads;
    render (drums[0], 0.48, [&] (double t) {
        const double burst = t < 0.036 ? std::exp (-std::fmod (t, 0.012) * 220) : 0.6 * std::exp (-(t - 0.036) * 16);
        return (white() + 0.16 * std::sin (turn * 1060 * t)) * burst;
    });
    render (drums[1], 0.4, [&] (double t) {
        return 0.55 * std::cos (turn * (184 * t - 0.8 * std::exp (-t * 110))) * std::exp (-t * 24)
             + 0.55 * white() * std::exp (-t * 18);
    });
    for (size_t i : { 2u, 3u })
    {
        const bool hat = i == 2;
        double previous = 0;
        render (drums[i], hat ? 0.5 : 2, [&] (double t) {
            double cluster = 0.45 * white();
            for (double hz : { 431.0, 623.0, 887.0, 1223.0, 1567.0, 2039.0 })
                cluster += std::fmod (t * hz * (hat ? 3 : 1), 1.0) < 0.5 ? 0.09 : -0.09;
            const double high = cluster - previous;
            previous = cluster;
            return high * std::exp (-t * (hat ? 13 : 3.5));
        });
    }
    auto& builds = factory[1].pads;
    for (size_t i : { 0u, 1u })
    {
        dsp::TptSvf filter;
        render (builds[i], i == 0 ? 4 : 2, [&] (double t) {
            const double n = i == 0 ? t / 4 : 1 - t / 2;
            const float g = (float) std::tan (dsp::kPi * std::min (0.49, 400 * std::pow (20, n) / rate));
            float low, high;
            const float x = (float) white();
            filter.process (x, g, 0.7f, low, high);
            return (x - low - high) * (0.25 + 0.75 * n);
        });
    }
    render (builds[2], 1.5, [] (double t) {
        return 0.9 * std::cos (turn * (50 * t - 5 * t * t)) * std::exp (-4.2 * t);
    });
    builds[3].frames.assign (drums[3].frames.rbegin(), drums[3].frames.rend());
    for (const auto& bank : factory)
        describe (catalog[(size_t) bank.index], bank, rate);
}
} // namespace dfx
