// The audio thread's rules, on the real processor: what plays never depends on the host's block
// size (a tempo change, a loop jump, the mode switch and BYPASS included), processBlock never
// allocates, and what a 512-sample block costs at 48 kHz.

#include "Allocations.h"
#include "Audio.h"
#include "Test.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

using namespace dfxtest;
using dfx::StepKind;

namespace
{
    constexpr double kRate = 48000;

    /** Every SINGLE kind on, away from its defaults, PITCH shifting. */
    const std::map<std::string, double>& everySingleKind()
    {
        static const std::map<std::string, double> params {
            { "pitch.amount", 7 },    { "pitch.a", 13 },   { "pitch.b", 0.8 },  { "drive.amount", 0.6 },  { "drive.a", 0.4 },
            { "drive.b", 0.9 },       { "crush.amount", 0.4 }, { "crush.a", 0.3 }, { "crush.b", 0.7 },     { "filter.amount", -0.5 },
            { "filter.a", 0.4 },      { "filter.b", 0.6 }, { "punch.amount", 0.5 }, { "punch.a", 0.3 },    { "punch.b", 0.4 },
            { "pan.amount", 0.3 },    { "pan.a", 1.4 },    { "pan.b", 0.5 },    { "delay.amount", 0.5 },  { "delay.a", 2 },
            { "delay.b", 0.6 },       { "verb.amount", 0.4 }, { "verb.a", 0.8 }, { "verb.b", 0.3 },     { "mix", 0.9 },
            { "output", -3 },
        };
        return params;
    }

    /** Every STEP row with steps, the processing rows on the moving ones too. */
    dfx::StepFx everyStepRow()
    {
        dfx::StepFx fx;
        const auto steps = [] (std::initializer_list<int> list) { std::uint32_t m = 0; for (const int s : list) m |= 1u << s; return m; };
        fx.row (StepKind::repeat).steps = steps ({ 0, 1 });
        fx.row (StepKind::reverse).steps = steps ({ 2, 3 });
        fx.row (StepKind::tape).steps = steps ({ 4, 5 });
        fx.row (StepKind::gate).steps = steps ({ 6, 14 });
        fx.row (StepKind::filter).steps = steps ({ 0, 7, 8, 9 });
        fx.row (StepKind::crush).steps = steps ({ 3, 10, 11 });
        fx.row (StepKind::echo).steps = steps ({ 12 });
        fx.row (StepKind::verb).steps = steps ({ 5, 13, 15 });
        return fx;
    }

    Plugin busy (bool step, int block)
    {
        Plugin p;
        for (const auto& [id, v] : everySingleKind())
            p.set (id, v);
        p.set ("step.repeat.option", 2).set ("step.tape.option", 1).set ("step.echo.option", 1).set ("step.echo.amount", 0.7);
        p.grid (everyStepRow());
        if (step)
            p.set ("mode", 1);
        p.prepare (kRate, block);
        return p;
    }

    /** 37 * 4096: an edge of every block size the tests use, where a host would say a change. */
    constexpr long kEdge = 151552;
}

TEST_CASE ("realtime: blocks of 1, 37, 64, 512 and 4096 samples play the same, through a tempo change, a loop jump, the mode switch and BYPASS")
{
    const auto in = plus (noise (5 * kEdge, 0.2, 7), bursts (5 * kEdge, 180, 0.25, 0.08));
    Timeline t = Timeline::at (124);
    t.tempo (kEdge, 128).jump (2 * kEdge, 2.3);
    for (const bool step : { false, true })
    {
        std::map<int, Stereo> out;
        for (const int block : { 512, 1, 37, 64, 4096 })
        {
            auto p = busy (step, 512);
            out[block] = p.play (in, block, t, [&] (long at) {
                if (at == 2 * kEdge) p.set ("mode", step ? 0 : 1);
                if (at == 3 * kEdge) p.set ("bypass", 1);
                if (at == 4 * kEdge) p.set ("bypass", 0);
            });
        }
        CHECK (maxDiffDb (out[512], in, 0, 0, (long) in.size()) > -20);   // it played something
        for (const int block : { 1, 37, 64, 4096 })
        {
            const double diff = maxDiffDb (out[block], out[512], 0, 0, (long) in.size());
            std::printf ("    %s, blocks of %d: %.1f dBFS from blocks of 512\n", step ? "STEP" : "SINGLE", block, diff);
            CHECK (diff < -144);
        }
        CHECK (maxDiffDb (out[1], out[4096], 0, 0, (long) in.size()) < -144);
    }
}

TEST_CASE ("realtime: OUTPUT can change every sample across multiple wraps of the automation ring")
{
    Plugin p;
    p.prepare (44100, 1);
    const int delay = p.latency(), n = 4 * delay;
    Stereo in ((size_t) n);
    std::fill (in.l.begin(), in.l.end(), 1.0f);
    const auto outputDb = [] (long at) { return -12.0 + 3.0 * (double) (at % 5); };
    const auto out = p.play (in, 1, Timeline::at (125, 44100), [&] (long at) {
        p.set ("output", outputDb (at));
    });

    // The host set -12 dB after prepare. That first value also covers the initial silence.
    dfx::dsp::Smoothed gain;
    gain.prepare (44100, 0.020);
    gain.snap (1);
    double worst = 0;
    for (int i = 0; i < n; ++i)
    {
        gain.target = (float) std::pow (10.0, outputDb (std::max (0, i - delay)) / 20);
        const float expected = gain.next();
        if (i >= delay)
            worst = std::max (worst, (double) std::abs (out.l[(size_t) i] - expected));
    }
    CHECK_NEAR (worst, 0, 1e-6);
}

TEST_CASE ("realtime: processBlock never allocates: SINGLE and STEP busy, blocks of 1 to 4096 (more than prepared), a mode switch, BYPASS, a tempo change, a jump and a stop")
{
    const long n = 4 * kEdge;
    const auto in = plus (noise ((size_t) n, 0.2, 3), bursts ((size_t) n, 220, 0.3, 0.05));
    Timeline t = Timeline::at (124);
    t.tempo (kEdge, 128).jump (2 * kEdge, 2.3).stop (3 * kEdge);
    for (const bool step : { false, true })
        for (const int block : { 1, 512, 4096 })
        {
            auto p = busy (step, 512);
            p->setPlayHead (p.head.get());
            p.head->timeline = &t;
            juce::AudioBuffer<float> buffer (2, block);
            juce::MidiBuffer midi;
            long allocations = 0;
            for (long at = 0; at < n; at += block)
            {
                const int m = (int) std::min<long> (block, n - at);
                buffer.setSize (2, m, false, false, true);
                std::copy_n (in.l.data() + at, m, buffer.getWritePointer (0));
                std::copy_n (in.r.data() + at, m, buffer.getWritePointer (1));
                p.head->sample = at;
                if (at == 2 * kEdge) p.set ("mode", step ? 0 : 1);
                if (at == 3 * kEdge) p.set ("bypass", 1);
                if (at == 3 * kEdge + kEdge / 2) p.set ("bypass", 0);
                CountAllocations scope;
                p->processBlock (buffer, midi);
                allocations += scope.count();
            }
            std::printf ("    %s, blocks of %d: %ld allocations\n", step ? "STEP" : "SINGLE", block, allocations);
            CHECK_EQ (allocations, 0L);
        }
}

TEST_CASE ("realtime: a 512-sample block at 48 kHz costs (mean and worst, 5 interleaved runs of 20 s): INIT at rest, SINGLE all on, STEP every row")
{
    struct Setup
    {
        const char* name;
        std::function<Plugin()> make;
    };
    const std::vector<Setup> setups {
        { "INIT at rest", [] { Plugin p; p.prepare (kRate, 512); return p; } },
        { "SINGLE, every kind on", [] { return busy (false, 512); } },
        { "STEP, every row", [] { return busy (true, 512); } },
    };
    const long n = (long) (20 * kRate);
    const auto in = plus (noise ((size_t) n, 0.2, 5), bursts ((size_t) n, 180, 0.25, 0.08));
    const auto t = Timeline::at (124);
    std::map<std::string, std::vector<double>> means, worsts;
    for (int round = 0; round < 5; ++round)
        for (const auto& setup : setups)
        {
            auto p = setup.make();
            p->setPlayHead (p.head.get());
            p.head->timeline = &t;
            juce::AudioBuffer<float> buffer (2, 512);
            juce::MidiBuffer midi;
            double total = 0, worst = 0, changed = 0;
            for (long at = 0; at + 512 <= n; at += 512)
            {
                std::copy_n (in.l.data() + at, 512, buffer.getWritePointer (0));
                std::copy_n (in.r.data() + at, 512, buffer.getWritePointer (1));
                p.head->sample = at;
                const auto start = std::chrono::steady_clock::now();
                p->processBlock (buffer, midi);
                const double us = std::chrono::duration<double, std::micro> (std::chrono::steady_clock::now() - start).count();
                total += us;
                worst = std::max (worst, us);
                if (at >= 48000)
                    changed = std::max (changed, (double) std::abs (buffer.getSample (0, 100) - in.l[(size_t) (at + 100 - p.latency())]));
            }
            CHECK (std::string (setup.name) == "INIT at rest" ? changed == 0 : changed > 1e-3);   // the work happened
            means[setup.name].push_back (total / (double) (n / 512));
            worsts[setup.name].push_back (worst);
        }
    const double budget = 512.0 / kRate * 1e6;
    for (const auto& setup : setups)
    {
        auto m = means[setup.name], w = worsts[setup.name];
        std::sort (m.begin(), m.end());
        std::sort (w.begin(), w.end());
        std::printf ("    %s: mean %.0f us (runs %.0f to %.0f), %.2f %% of a block's %.0f us; worst %.0f us (median of runs, %.0f to %.0f)\n", setup.name,
                     m[2], m.front(), m.back(), 100.0 * m[2] / budget, budget, w[2], w.front(), w.back());
        CHECK (m[2] < 0.25 * budget);
    }
    // At rest PITCH's shifter, the largest cost, has nothing to play (its wet is 0 at 0 st): INIT
    // costs under half of the chain at work, PITCH included.
    const auto median = [&] (const char* name) { auto m = means[name]; std::sort (m.begin(), m.end()); return m[2]; };
    CHECK (median ("INIT at rest") < 0.5 * median ("SINGLE, every kind on"));
}

TEST_CASE ("realtime: BUILD UPS with pads, roll, levers, DROP, bank and mode changes allocates nothing and agrees down to one sample")
{
    constexpr int n = 4096 * 34;
    const auto in = plus (noise (n, 0.1, 23), sine (n, 432, 0.4));
    for (double rate : { 44100.0, 48000.0 })
    {
        auto timeline = Timeline::at (120, rate);
        timeline.tempo (4096 * 12, 125).jump (4096 * 17, 15.92).stop (4096 * 31);
        auto play = [&] (int block) {
            Plugin p;
            p.set ("build.on", 1).set ("build.amount", 0.41).set ("build.length", 0)
                .set ("sampler.roll", 2).set ("sampler.colorType", 4).set ("sampler.color", 0.75).prepare (rate, 512);
            p->setPlayHead (p.head.get());
            p.head->timeline = &timeline;
            Stereo out (n);
            juce::AudioBuffer<float> buffer (2, block);
            juce::MidiBuffer midi;
            long allocations = 0;
            for (int at = 0; at < n; at += block)
            {
                if (at == 4096) p.set ("sampler.pad.a", 1).set ("build.lever3.on", 1);
                if (at == 4096 * 2) p.set ("build.amount", 0.94);
                if (at == 4096 * 4) p.set ("build.lever2.on", 1).set ("sampler.pad.b", 1);
                if (at == 4096 * 6) p.set ("sampler.bank", 1).set ("sampler.pad.c", 1);
                if (at == 4096 * 8) p.set ("build.lever1.type", 5).set ("build.lever1.on", 1);
                if (at == 4096 * 11) p.set ("sampler.pad.d", 1).set ("sampler.colorType", 5);
                if (at == 4096 * 14) p.set ("build.drop", 1);
                if (at == 4096 * 18) p.set ("sampler.bank", 0).set ("sampler.pad.a", 0);
                if (at == 4096 * 20) p.set ("build.amount", 0.01).set ("sampler.pad.a", 1);
                if (at == 4096 * 22) p.set ("build.on", 0);
                if (at == 4096 * 23) p.set ("build.on", 1).set ("build.amount", 1);
                if (at == 4096 * 25) p.set ("bypass", 1);
                if (at == 4096 * 26) p.set ("bypass", 0);
                p.head->sample = at;
                std::copy_n (in.l.data() + at, block, buffer.getWritePointer (0));
                std::copy_n (in.r.data() + at, block, buffer.getWritePointer (1));
                {
                    CountAllocations scope;
                    p->processBlock (buffer, midi);
                    allocations += scope.count();
                }
                std::copy_n (buffer.getReadPointer (0), block, out.l.data() + at);
                std::copy_n (buffer.getReadPointer (1), block, out.r.data() + at);
            }
            CHECK_EQ (allocations, 0L);
            return out;
        };
        const auto small = play (1), big = play (4096);
        const double difference = maxDiffDb (small, big, 0, 0, n);
        std::printf ("    BUILD UPS at %.0f Hz, blocks 1 vs 4096: %.2f dBFS\n", rate, difference);
        CHECK (difference < -144);
    }
}

TEST_CASE ("realtime: auto crosses the pitch threshold on a grid line, changes all 3 banks and drops without allocating")
{
    constexpr int n = 4096 * 112;
    const auto in = plus (noise (n, 0.1, 23), sine (n, 432, 0.4));
    for (double rate : { 44100.0, 48000.0 })
    {
        // Put beat 16 (75% of a four-bar run starting at beat 4) exactly on a
        // sample inside a chunk. Block-local ppq arithmetic can straddle 16 by one ulp.
        const int pitchAt = rate == 44100 ? 319549 : 336097;
        const double initial = 16 - pitchAt * 120.0 / (60 * rate);
        auto timeline = Timeline::at (120, rate).jump (0, initial);
        auto play = [&] (int block) {
            Plugin p;
            p.set ("build.on", 1).set ("build.length", 0).set ("sampler.roll", 2)
                .set ("sampler.colorType", 4).set ("sampler.color", 0.6).prepare (rate, 512);
            p->setPlayHead (p.head.get());
            p.head->timeline = &timeline;
            Stereo out (n);
            juce::AudioBuffer<float> buffer (2, block);
            juce::MidiBuffer midi;
            long allocations = 0;
            for (int at = 0; at < n; at += block)
            {
                if (at == 4096) p.set ("build.auto", 1);
                if (at == 8192) p.set ("build.auto", 0);
                if (at == 4096 * 20) p.set ("sampler.pad.a", 1).set ("build.lever3.on", 1);
                if (at == 4096 * 24) p.set ("sampler.bank", 1).set ("sampler.pad.c", 1);
                if (at == 4096 * 35) p.set ("build.roll.bank", 1).set ("build.roll.pad", 2);
                if (at == 4096 * 47) p.set ("build.hit.bank", 1).set ("build.hit.pad", 2);
                if (at == 4096 * 60) p.set ("build.roll.bank", 0).set ("build.roll.pad", 1);
                if (at == 4096 * 85)
                {
                    CHECK (p->state().view().run.running);
                    p.set ("build.drop", 1);
                }
                p.head->sample = at;
                std::copy_n (in.l.data() + at, block, buffer.getWritePointer (0));
                std::copy_n (in.r.data() + at, block, buffer.getWritePointer (1));
                {
                    CountAllocations scope;
                    p->processBlock (buffer, midi);
                    allocations += scope.count();
                }
                std::copy_n (buffer.getReadPointer (0), block, out.l.data() + at);
                std::copy_n (buffer.getReadPointer (1), block, out.r.data() + at);
            }
            CHECK_EQ (allocations, 0L);
            CHECK (! p->state().view().run.running && ! p->state().view().dropped);
            return out;
        };
        const auto small = play (1), big = play (4096);
        const double difference = maxDiffDb (small, big, 0, 0, n);
        std::printf ("    AUTO at %.0f Hz, blocks 1 vs 4096: %.2f dBFS\n", rate, difference);
        CHECK (difference < -144);
    }
}
