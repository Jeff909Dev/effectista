#include "Audio.h"
#include "Test.h"
#include "../src/bridge/Contract.h"
#include <juce_audio_formats/juce_audio_formats.h>

using namespace dfxtest;

namespace
{
    struct Catalog
    {
        juce::File dir = juce::File (DICEFX_SOURCE_DIR).getSiblingFile (".tmp").getNonexistentChildFile ("banks", "");
        juce::File file = dir.getChildFile ("banks.json");
        Catalog()
        {
            CHECK (dir.createDirectory().wasOk());
            const auto wav = dir.getChildFile ("tone.wav");
            write (wav, sine (12000, 300, 0.6, 24000), 24000);
            auto text = juce::String (R"({"version":1,"banks":[
              {"name":"ONE","kind":"classic","pads":[
                {"name":"SYNC","path":"WAV","bpm":60},{"name":"FREE","path":"WAV","bpm":null},
                {"name":"MISSING","path":"NONE","bpm":null},{"name":"D","path":"BOOM","bpm":null}]},
              {"name":"TWO","kind":"complex","pads":[
                {"name":"A","path":"WAV"},{"name":"B","path":"WAV"},{"name":"C","path":"WAV"},{"name":"D","path":"WAV"}]}]})");
            CHECK (file.replaceWithText (text.replace ("WAV", wav.getFullPathName())
                                             .replace ("NONE", dir.getChildFile ("missing.wav").getFullPathName())
                                             .replace ("BOOM", dir.getChildFile ("boom.wav").getFullPathName())));
        }
        ~Catalog() { dir.deleteRecursively(); }

        static void write (juce::File path, const Stereo& samples, double rate)
        {
            std::unique_ptr<juce::OutputStream> stream = path.createOutputStream();
            auto writer = juce::WavAudioFormat().createWriterFor (stream, juce::AudioFormatWriterOptions {}
                .withSampleRate (rate).withNumChannels (2).withBitsPerSample (32)
                .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
            CHECK (writer != nullptr);
            const float* channels[] { samples.l.data(), samples.r.data() };
            if (writer) CHECK (writer->writeFromFloatArrays (channels, 2, (int) samples.size()));
        }
    };

    juce::var banks (Plugin& p)
    {
        return dfx::bridge::toVar (p->state().view())["build"]["banks"];
    }

    bool soundReady (Plugin& p, const char* key)
    {
        for (int i = 0; i < 500; ++i)
        {
            if ((bool) dfx::bridge::toVar (p->state().view())["build"][key]["loaded"]) return true;
            juce::Thread::sleep (4);
        }
        return false;
    }

    bool loaded (Plugin& p, int index)
    {
        for (int i = 0; i < 500; ++i)
        {
            const auto list = banks (p);
            if (list.size() != 4) return false;
            if ((bool) list[index]["pads"][0]["loaded"]) return true;
            juce::Thread::sleep (4);
        }
        return false;
    }
}

TEST_CASE ("banks: two factory banks in order, four loaded pads each, identical at every prepare")
{
    Plugin p;
    p.set ("sampler.bank", 63).prepare();
    const auto list = banks (p);
    CHECK_EQ (list.size(), 2);
    if (list.size() != 2) return;
    CHECK (list[0]["name"] == "909 FACTORY" && list[1]["name"] == "BUILD FACTORY");
    for (const auto& bank : *list.getArray())
    {
        CHECK (bank["source"] == "factory");
        CHECK_EQ (bank["pads"].size(), 4);
        for (const auto& pad : *bank["pads"].getArray())
            CHECK ((bool) pad["loaded"] && (double) pad["seconds"] > 0 && pad["bpm"].isVoid());
    }
    CHECK_EQ ((int) dfx::bridge::toVar (p->state().view())["build"]["bankIndex"], 1);
    p.prepare();
    CHECK (juce::JSON::toString (list) == juce::JSON::toString (banks (p)));
}

TEST_CASE ("banks: only the selected user bank loads, missing paths stay silent, factory follows")
{
    Catalog catalog;
    Plugin p (catalog.file);
    p.set ("build.on", 1).prepare();
    CHECK (loaded (p, 0));
    const auto list = banks (p);
    CHECK_EQ (list.size(), 4);
    if (list.size() != 4) return;
    const auto& pads = list[0]["pads"];
    CHECK (list[0]["source"] == "user" && list[2]["name"] == "909 FACTORY");
    CHECK_NEAR ((double) pads[0]["seconds"], 0.5, 1e-6);
    CHECK_EQ ((double) pads[0]["bpm"], 60.0);
    CHECK (! (bool) pads[2]["loaded"]);
    CHECK (! (bool) list[1]["pads"][0]["loaded"]);
    p.set ("sampler.pad.c", 1);
    CHECK_EQ (rmsDb (p.play (silence (16000), 256, Timeline::at (120)).l, 0, 16000), -400.0);
    p.set ("sampler.bank", 1);
    CHECK (loaded (p, 1));
}

TEST_CASE ("pads: automation sounds on its exact delayed sample, 1/4-beat rolls and SWING follow ppq")
{
    for (const int swing : { 0, 1 })
    {
        Plugin p;
        p.set ("build.on", 1).set ("sampler.roll", 2).set ("sampler.colorType", 3).set ("sampler.color", swing).prepare();
        const auto out = p.play (silence (30000), 512, Timeline::at (120), [&] (long at) {
            if (at == 512) p.set ("sampler.pad.a", 1);
        });
        const auto delay = (size_t) p.latency();
        CHECK_EQ (rmsDb (out.l, 0, (long) delay + 512), -400.0);
        const float onset = out.l[delay + 512];
        CHECK (std::abs (onset) > 0.01f);
        Plugin reference;
        reference.set ("build.on", 1).set ("sampler.pad.a", 1).prepare();
        const auto once = reference.play (silence (16000), 512, Timeline::at (120));
        size_t last = 512;
        for (const size_t at : { 6000u, 12000u + (unsigned) swing * 2000, 18000u })
        {
            CHECK_NEAR (out.l[delay + at], onset + once.l[delay + at - last], 0.001);
            CHECK_EQ (out.l[delay + at + 96], once.l[delay + 96]);
            last = at;
        }
    }
}

TEST_CASE ("pads: factory synthesis repeats bit for bit and D is the reversed 909 crash")
{
    const auto play = [] (int bank, const char* pad) {
        Plugin p;
        p.set ("build.on", 1).set ("sampler.bank", bank).set (pad, 1).prepare();
        return p.play (silence (102000), 4096, Timeline::at (120));
    };
    for (int bank : { 0, 1 })
        for (const char* pad : { "sampler.pad.a", "sampler.pad.b", "sampler.pad.c", "sampler.pad.d" })
        {
            const auto first = play (bank, pad);
            CHECK (rmsDb (first.l, 5760, 101760) > -60);
            CHECK_EQ (maxDiffDb (first, play (bank, pad), 0, 0, 102000), -400.0);
        }
    const auto crash = play (0, "sampler.pad.d"), reversed = play (63, "sampler.pad.d");
    CHECK (std::equal (crash.l.begin() + 5760, crash.l.begin() + 101760, reversed.l.rbegin() + 240));
}

TEST_CASE ("pads: a 24 kHz WAV resamples to 48 kHz, follows host BPM, PITCH and sampler dB")
{
    Catalog catalog;
    for (const int pad : { 0, 1 })
        for (const int color : { -1, 0, 1 })
        {
            Plugin p (catalog.file);
            p.set ("build.on", 1).set ("sampler.colorType", 1).set ("sampler.color", color).set ("sampler.volume", -6).prepare();
            CHECK (loaded (p, 0));
            p.set (pad == 0 ? "sampler.pad.a" : "sampler.pad.b", 1);
            const auto out = p.play (silence (60000), 256, Timeline::at (120));
            const double speed = (pad == 0 ? 2 : 1) * std::exp2 (color);
            CHECK_NEAR (peakHz (powerSpectrum (out.l, p.latency(), 12), 48000), 300 * speed, 0.4);
            CHECK_NEAR (rmsDb (out.l, p.latency(), p.latency() + 4096), -13.45, 0.1);
            const auto end = p.latency() + (long) (24000 / speed);
            CHECK_EQ (rmsDb (out.l, end, 60000), -400.0);
            CHECK (rmsDb (out.l, end - 200, end) > -20);
        }
}

TEST_CASE ("pads: COLOR filters, shortens, echoes or spatializes the bus independently")
{
    Catalog catalog;
    const auto play = [&] (int type, double color) {
        Plugin p (catalog.file);
        p.set ("build.on", 1).set ("sampler.pad.b", 1).set ("sampler.colorType", type).set ("sampler.color", color).prepare();
        CHECK (loaded (p, 0));
        return p.play (silence (60000), 333, Timeline::at (120));
    };
    CHECK (rmsDb (play (0, 1).l, 10000, 20000) < -50);
    CHECK (rmsDb (play (0, -1).l, 10000, 20000) < -12);
    CHECK (rmsDb (play (2, -1).l, 20000, 24000) < -60);
    CHECK_NEAR (rmsDb (play (4, 1).l, 30500, 38000), -7.45, 0.1);
    CHECK (rmsDb (play (5, 1).l, 32000, 42000) > -50);
}

TEST_CASE ("DROP: next bar fires the default hit, with SUB BOOM as the onset probe")
{
    Catalog catalog;
    // In the factory order SUB BOOM is C. Put that exact synthesized sound on D in a test bank.
    Plugin factory;
    factory.set ("build.on", 1).set ("sampler.bank", 1).set ("sampler.pad.c", 1).prepare();
    const auto rendered = factory.play (silence (80000), 512, Timeline::at (120));
    Stereo boom (72000);
    std::copy_n (rendered.l.begin() + factory.latency(), boom.size(), boom.l.begin());
    boom.r = boom.l;
    Catalog::write (catalog.dir.getChildFile ("boom.wav"), boom, 48000);

    Plugin p (catalog.file);
    p.set ("build.on", 1).set ("build.amount", 0.2).set ("build.roll.pad", 2).set ("build.length", 0).set ("build.drop", 1).prepare();
    CHECK (loaded (p, 0));
    CHECK (soundReady (p, "hitSound"));
    const auto clock = Timeline::at (120).jump (8192, 3.75);
    const int landing = 8192 + 6000 + p.latency();
    const auto out = p.play (silence (32000), 512, clock, [&] (long at) {
        if (at == 512) p.set ("build.drop", 0);
        if (at == 19456) CHECK (! (bool) dfx::bridge::toVar (p->state().view())["build"]["dropped"]);
    });
    CHECK_EQ (rmsDb (out.l, 0, landing), -400.0);
    CHECK (boom.l.front() > 0.8f);
    CHECK (maxDiffDb (out, boom, landing, 0, 10000) < -140);
    CHECK ((bool) dfx::bridge::toVar (p->state().view())["build"]["dropped"]);
    p.set ("build.amount", 0.05);
    p.play (silence (7000), 127, clock);
    CHECK ((bool) dfx::bridge::toVar (p->state().view())["build"]["dropped"]);
    p.set ("build.amount", 0.049);
    p.play (silence (7000), 127, clock);
    CHECK (! (bool) dfx::bridge::toVar (p->state().view())["build"]["dropped"]);
}

TEST_CASE ("DROP: stopped fires factory D immediately, held DROP never repeats")
{
    auto play = [] (const char* trigger) {
        Plugin p;
        p.set ("build.on", 1).set ("build.amount", 0.2).prepare();
        return p.play (silence (50000), 127, Timeline::at (120, 48000, false), [&] (long at) {
            if (at == 127) p.set (trigger, 1);
        });
    };
    const auto drop = play ("build.drop");
    CHECK_EQ (rmsDb (drop.l, 0, 5760 + 127), -400.0);
    CHECK_EQ (maxDiffDb (drop, play ("sampler.pad.d"), 0, 0, 50000), -400.0);
}

TEST_CASE ("DROP: even held levers, reverb and SPIRAL are silent after 10 ms")
{
    Catalog catalog; // D is missing
    Plugin p (catalog.file);
    p.set ("build.on", 1).set ("build.amount", 1).set ("build.lever1.on", 1).set ("build.lever3.on", 1).prepare();
    CHECK (loaded (p, 0));
    const auto out = p.play (silence (65000), 512, Timeline::at (120, 48000, false), [&] (long at) {
        if (at == 32768) p.set ("build.drop", 1);
    });
    const auto hit = 32768 + p.latency();
    CHECK (rmsDb (out.l, hit, hit + 240) > -30);
    CHECK_EQ (rmsDb (out.l, hit + 480, 65000), -400.0);
}

TEST_CASE ("pads: a press exactly on a roll boundary fires once, and re-entering with a held pad stays silent")
{
    Plugin p;
    p.set ("build.on", 1).set ("sampler.roll", 2).prepare();
    const auto out = p.play (silence (34000), 100, Timeline::at (120), [&] (long at) {
        if (at == 6000) p.set ("sampler.pad.a", 1);
        if (at == 9500) p.set ("build.on", 0).set ("sampler.roll", 0);
        if (at == 11500) p.set ("build.on", 1);
    });
    Plugin reference;
    reference.set ("build.on", 1).set ("sampler.pad.a", 1).prepare();
    const auto once = reference.play (silence (8000), 100, Timeline::at (120));
    CHECK_EQ (maxDiffDb (out, once, 6000, 5760, 7000), -400.0);
    CHECK_EQ (rmsDb (out.l, 18000, 34000), -400.0);
}

TEST_CASE ("banks: mono AIFF is duplicated, capped at 120 s and refreshed on a sample-rate change")
{
    Catalog catalog;
    const auto file = catalog.dir.getChildFile ("long.aiff");
    {
        std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
        auto writer = juce::AiffAudioFormat().createWriterFor (stream, juce::AudioFormatWriterOptions {}
            .withSampleRate (8000).withNumChannels (1).withBitsPerSample (16));
        CHECK (writer != nullptr);
        if (! writer) return;
        const auto tone = sine (121 * 8000, 330, 0.7, 8000);
        const float* channels[] { tone.l.data() };
        CHECK (writer->writeFromFloatArrays (channels, 1, (int) tone.size()));
    }
    const auto text = catalog.file.loadFileAsString().replace ("boom.wav", "long.aiff");
    CHECK (catalog.file.replaceWithText (text));
    Plugin p (catalog.file);
    p.set ("build.on", 1).set ("sampler.pad.d", 1).prepare (24000);
    CHECK (loaded (p, 0));
    CHECK_EQ ((double) banks (p)[0]["pads"][3]["seconds"], 120.0);
    const auto out = p.play (silence (16000), 512, Timeline::at (120, 24000));
    CHECK (out.l == out.r);
    CHECK_NEAR (peakHz (powerSpectrum (out.l, p.latency(), 13), 24000), 330, 0.2);
    CHECK (file.deleteFile());
    p.prepare (48000);
    CHECK (loaded (p, 0));
    CHECK (! (bool) banks (p)[0]["pads"][3]["loaded"]);
}

TEST_CASE ("DROP NOW: below .05 the next manual build needs no reset")
{
    for (double amount : { 0.0, 0.049 })
    {
        Plugin p;
        p.set ("build.on", 1).set ("build.amount", amount).set ("build.drop", 1).prepare();
        p.play (silence (8000), 333, Timeline::at (120, 48000, false));
        CHECK (! p->state().view().dropped);
    }
}

TEST_CASE ("DROP NOW: next bar fires the independent hit and ends auto, only manual drops latch")
{
    Catalog catalog;
    for (bool automatic : { false, true })
    {
        const auto play = [&] (bool missing) {
            Plugin p (catalog.file);
            p.set ("build.on", 1).set ("build.amount", 0.05).set ("build.auto", automatic)
                .set ("build.roll.pad", 2).set ("sampler.bank", 2).set ("sampler.volume", -6)
                .set ("build.hit.bank", missing ? 0 : 3).set ("build.hit.pad", 2).prepare();
            auto clock = Timeline::at (120).jump (0, 3.875).jump (8192, 7.75);
            const auto out = p.play (silence (26000), 512, clock, [&] (long at) {
                if (at == 8192) p.set ("build.drop", 1);
                if (at == 8704) p.set ("build.drop", 0);
                if (at == 19456)
                {
                    const auto build = dfx::bridge::toVar (p->state().view())["build"];
                    CHECK_EQ ((bool) build["auto"]["running"], automatic);
                    CHECK (! (bool) build["dropped"]);
                }
            });
            const auto view = p->state().view();
            CHECK_EQ (view.dropped, ! automatic);
            CHECK (! view.run.running);
            p.set ("build.amount", 0.049);
            p.play (silence (8000), 512, clock);
            CHECK (! p->state().view().dropped);
            return out;
        };
        const auto hit = play (false), silent = play (true);
        constexpr int landing = 8192 + 6000 + 5760;
        CHECK_EQ (maxDiffDb (hit, silent, 0, 0, landing), -400.0);
        CHECK_NEAR (hit.l[landing] - silent.l[landing], 0.9 * std::pow (10.0, -6.0 / 20), 1e-6);
    }
}

TEST_CASE ("banks: roll and hit load single pads independently while browsing a third bank")
{
    Catalog catalog;
    Plugin p (catalog.file);
    p.set ("sampler.bank", 2).set ("build.roll.pad", 1).set ("build.hit.bank", 1).prepare();
    CHECK (soundReady (p, "rollSound"));
    CHECK (soundReady (p, "hitSound"));
    const auto b = dfx::bridge::toVar (p->state().view())["build"];
    CHECK (b["rollSound"]["name"] == "FREE");
    CHECK (b["hitSound"]["name"] == "D");
    CHECK (! (bool) b["banks"][0]["pads"][0]["loaded"]);
    CHECK (! (bool) b["banks"][1]["pads"][0]["loaded"]);
    p.set ("build.roll.pad", 2);
    const auto missing = dfx::bridge::toVar (p->state().view())["build"];
    CHECK (missing["rollSound"]["name"] == "MISSING");
    CHECK (! (bool) missing["rollSound"]["loaded"]);
    CHECK ((bool) missing["hitSound"]["loaded"]);
    p.set ("build.hit.bank", 63).set ("build.roll.bank", 2);
    const auto factory = dfx::bridge::toVar (p->state().view())["build"];
    CHECK (factory["rollSound"]["name"] == "OPEN HAT" && (bool) factory["rollSound"]["loaded"]);
    CHECK (factory["hitSound"]["name"] == "REVERSE CRASH" && (bool) factory["hitSound"]["loaded"]);
    CHECK_EQ ((int) factory["hitSound"]["bank"], 63);
}

TEST_CASE ("ROLL: 120 BPM grid to the sample, -18 + 18b dB before HPF, VOLUME and silence below .02")
{
    Catalog catalog;
    Stereo impulse (16);
    impulse.l[0] = impulse.r[0] = 1;
    Catalog::write (catalog.dir.getChildFile ("boom.wav"), impulse, 48000);
    for (const auto [b, period] : std::array<std::pair<double, int>, 6> {{
             { 0.01, 0 }, { 0.02, 24000 }, { 0.3, 24000 }, { 0.6, 12000 }, { 0.8, 6000 }, { 0.95, 3000 } }})
    {
        const auto play = [&] (int pad) {
            Plugin p (catalog.file);
            p.set ("build.on", 1).set ("build.amount", b).set ("sampler.bank", 1)
                .set ("sampler.volume", -6).set ("build.roll.pad", pad).prepare();
            if (pad == 3) CHECK (soundReady (p, "rollSound"));
            return p.play (silence (80000), 317, Timeline::at (120).jump (0, 0.0625));
        };
        // Subtract the same deterministic noise and compare only the roll path.
        const auto wet = play (3), missing = play (2);
        if (! period)
        {
            CHECK_EQ (rmsDb (wet.l, 0, 80000), -400.0);
            continue;
        }
        const int first = 5760 + period - 1500;
        const double g = std::tan (kPi * 20 * std::pow (100, b) / 48000);
        const double gain = std::pow (10.0, (-24 + 18 * b) / 20) / (1 + g + g * g);
        CHECK_NEAR (20 * std::log10 ((wet.l[(size_t) first] - missing.l[(size_t) first]) / gain), 0, 0.1);
        int attacks = 0;
        for (size_t i = 0; i < wet.size(); ++i)
            if (wet.l[i] - missing.l[i] > 0.7 * gain)
                CHECK_EQ ((int) i, first + period * attacks++);
        CHECK_EQ (attacks, 1 + (79999 - first) / period);
    }
}

TEST_CASE ("ROLL: a silent WAV at .6 leaves the filtered input independent of gate phase")
{
    Catalog catalog;
    Catalog::write (catalog.dir.getChildFile ("boom.wav"), silence (200), 48000);
    const auto play = [&] (double ppq) {
        Plugin p (catalog.file);
        p.set ("build.on", 1).set ("build.amount", 0.6).set ("build.roll.pad", 3).prepare();
        CHECK (soundReady (p, "rollSound"));
        return p.play (sine (50000, 3000, 0.6), 512, Timeline::at (120).jump (0, ppq));
    };
    const auto a = play (0), b = play (0.5);
    CHECK_EQ (maxDiffDb (a, b, 0, 0, 50000), -400.0);
    CHECK (rmsDb (a.l, 5760 + 13000, 5760 + 22000) > -9);
}

TEST_CASE ("auto: next bar, linear over 8 bars, manual maximum and 50 ms cancellation without a hit")
{
    dfx::BuildMotion motion;
    motion.prepare (48000);
    dfx::BuildControls b;
    b.on = b.autoPressed = true;
    CHECK_EQ (motion.next (b, 1.25, true).macro.filter, 0.0);
    b.autoPressed = false;
    for (double ppq : { 3.99, 4.0, 4.25, 7.5, 12.0, 20.0, 28.0 })
        CHECK_NEAR (motion.next (b, ppq, true).macro.filter, std::max (0.0, (ppq - 4) / 32), 1e-10);
    b.autoPressed = true;
    motion.next (b, 28, true);
    for (int i = 1; i <= 2400; ++i)
    {
        const auto frame = motion.next (b, 28 + i / 24000.0, true);
        if (i == 1200 || i == 2400)
            CHECK_NEAR (frame.macro.filter, 0.75 * (1 - i / 2400.0), 0.0004);
        CHECK (! frame.fireHit);
    }
    const auto end = motion.next (b, 36, true);
    CHECK (! end.fireHit && ! end.dropped && end.macro.filter == 0);

    motion.prepare (48000);
    b.amount = 0.4;
    CHECK_EQ (motion.next (b, 3.5, false).macro.filter, 0.4);
    CHECK_EQ (motion.next (b, 11.5, true).macro.filter, 0.4);
    CHECK_EQ (motion.next (b, 19.5, true).macro.filter, 0.5);
}

TEST_CASE ("auto: at 124 BPM the delayed hit lands exactly 8 bars after start, also across a tempo change")
{
    for (const bool change : { false, true })
    {
        constexpr int start = 12000, tempoAt = 192000;
        const double beat = 48000 * 60.0 / 124;
        auto clock = Timeline::at (124).jump (0, 4 - start / beat);
        if (change) clock.tempo (tempoAt, 150);
        const int end = change ? tempoAt + (int) std::ceil ((36 - clock.ppq (tempoAt)) * 19200)
                               : start + (int) std::ceil (32 * beat);
        const auto render = [&] (bool withHit) {
            Catalog catalog;
            if (withHit)
            {
                Stereo impulse (16);
                impulse.l[0] = impulse.r[0] = 0.75f;
                Catalog::write (catalog.dir.getChildFile ("boom.wav"), impulse, 48000);
            }
            Plugin p (catalog.file);
            p.set ("build.on", 1).set ("build.auto", 1).set ("build.roll.pad", 2).prepare();
            CHECK (loaded (p, 0));
            if (withHit) CHECK (soundReady (p, "hitSound"));
            auto out = p.play (silence ((size_t) end + 10000), 256, clock, [&] (long at) {
                if (at == 256) p.set ("build.auto", 0);
                if (at == 8192)
                {
                    const auto run = dfx::bridge::toVar (p->state().view())["build"]["auto"];
                    CHECK ((bool) run["running"]);
                    CHECK_EQ ((double) run["startPpq"], 4.0);
                    CHECK_EQ ((int) run["bars"], 8);
                }
            });
            const auto state = dfx::bridge::toVar (p->state().view())["build"];
            CHECK (! (bool) state["dropped"] && ! (bool) state["auto"]["running"]);
            CHECK (rmsDb (out.l, end, end + p.latency()) > -30);
            CHECK_EQ (rmsDb (out.l, end + p.latency() + 480, end + 10000), -400.0);
            return out;
        };
        const auto wet = render (true), dry = render (false);
        const int landing = end + 5760;
        CHECK_EQ (maxDiffDb (wet, dry, 0, 0, landing), -400.0);
        CHECK_NEAR (wet.l[(size_t) landing] - dry.l[(size_t) landing], 0.75, 1e-6);
    }
}
