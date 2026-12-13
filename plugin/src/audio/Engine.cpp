#include "Engine.h"

#include "Analyser.h"

namespace dfx
{

Engine::Engine (const ParamAtomics& p, const SharedGrid& g, Banks& samples) : params (p), grid (g), banks (samples)
{
}

Engine::Controls Engine::read() const
{
    constexpr auto relaxed = std::memory_order_relaxed;
    Controls c;
    c.build = params.build();
    c.stepMode = params.mode->load (relaxed) >= 0.5f;
    c.bypass = params.bypass->load (relaxed) >= 0.5f;
    c.mix = params.mix->load (relaxed);
    // The APVTS keeps 0 dB as 7e-7: to 1e-4 dB, as PluginState reads its values, it is 0.
    const double outputDb = std::round ((double) params.output->load (relaxed) * 1e4) / 1e4;
    c.gain = (float) std::pow (10.0, outputDb / 20.0);
    for (size_t k = 0; k < c.single.size(); ++k)
        for (size_t s = 0; s < 4; ++s)
            c.single[k][s] = params.single[k][s]->load (relaxed);
    c.shift = c.single[(size_t) SingleKind::pitch][1] + c.single[(size_t) SingleKind::pitch][2] / 100.0f;

    // STEP: the grid, and each row's parameters; a row that is off plays nothing.
    auto& s = c.steps;
    s.steps = grid.steps.load (relaxed);
    s.stepBeats = stepRateBeats ((StepRate) grid.rate.load (relaxed));
    for (size_t k = 0; k < (size_t) kStepKinds; ++k)
    {
        s.mask[k] = params.stepOn[k]->load (relaxed) >= 0.5f ? grid.mask[k].load (relaxed) : 0u;
        s.amount[k] = params.stepAmount[k] != nullptr ? params.stepAmount[k]->load (relaxed) : 0.0f;
        s.option[k] = params.stepOption[k] != nullptr ? (int) std::lround (params.stepOption[k]->load (relaxed)) : 0;
    }
    return c;
}

void Engine::prepare (double sampleRate)
{
    rate = sampleRate;
    stretch.presetDefault (2, (float) sampleRate);
    delay = stretch.inputLatency() + stretch.outputLatency();
    stretchShift = 0;
    stretch.setTransposeSemitones (0);
    shifterLive = true;   // fresh, on the silence before the plugin started, as the capture is
    // Its block twice over, in whole chunks: 11520 samples at 48 kHz, under 1 ms of work once.
    catchUp = (2 * delay + kChunk - 1) / kChunk * kChunk;

    capture.prepare ((std::int64_t) delay + (std::int64_t) std::ceil (kStepCaptureSeconds * sampleRate) + 2 * kChunk);
    std::int64_t size = 1;
    while (size < delay + 2 * kChunk)
        size <<= 1;
    timeline.assign ((size_t) size, Moment {});
    timelineMask = size - 1;

    const auto c = read();
    // At most one change per input sample, plus the current and previous snapshots at wrap.
    automation.resize ((size_t) delay + 2);
    motion.prepare (sampleRate);
    buildChain.prepare (sampleRate);
    buildReader = 0;
    buildRan = heardDrop = false;
    heardRun = {};
    latest = delayedReader = pitchReader = 0;
    automation[0] = { c };
    single.prepare (sampleRate, c.single);
    singleRan = true;
    step.prepare (sampleRate, c.steps);
    stepRan = true;

    lfo.prepare (sampleRate, 0.005);
    lfo.snap (0);
    modeMix.prepare (sampleRate, kModeXfadeMs * 0.001);
    modeMix.snap (c.stepMode ? 1.0f : 0.0f);
    buildMix.prepare (sampleRate, kModeXfadeMs * 0.001);
    buildMix.snap (c.build.on ? 1.0f : 0.0f);
    bypassMix.prepare (sampleRate, kModeXfadeMs * 0.001);
    bypassMix.snap (c.bypass ? 1.0f : 0.0f);
    mix.prepare (sampleRate, 0.020);
    mix.snap (c.mix);
    gain.prepare (sampleRate, 0.020);
    gain.snap (c.gain);
}

void Engine::recordControls (std::int64_t first)
{
    const auto c = read();
    if (first == 0)
        automation[0] = { c };   // the host may set initial values after prepare, before playback
    else if (c != automation[latest].controls)
    {
        automation[latest].until = first;
        latest = (latest + 1) % automation.size();
        automation[latest] = { c };
    }
}

const Engine::Controls& Engine::controlsAt (std::int64_t first, size_t& reader, int& n) const
{
    if (first >= automation[reader].until)
        reader = (reader + 1) % automation.size();
    const auto& snapshot = automation[reader];
    if (first + n > snapshot.until)
        n = (int) (snapshot.until - first);
    return snapshot.controls;
}

// Compute each envelope once, even while the shifter sleeps. The timeline supplies the same
// frame to its analysis centre, to catch-up replay and to the fully delayed build chain.
void Engine::analyseBuild (std::int64_t first, int n)
{
    while (n > 0)
    {
        int count = n;
        const auto& c = controlsAt (first, buildReader, count);
        if (first < 0)
            count = std::min (count, (int) -first);
        else if (c.build.on || motion.active())
            for (int i = 0; i < count; ++i)
            {
                auto& t = timeline[(size_t) ((first + i) & timelineMask)];
                t.build = motion.next (c.build, t.ppq, t.playing);
            }
        first += count;
        n -= count;
    }
}

void Engine::shift (std::int64_t first, float* left, float* right, float* outL, float* outR, int n)
{
    // Signalsmith centres a transposition change inputLatency() samples behind its input.
    for (int done = 0; done < n;)
    {
        int m = n - done;
        const auto centre = first + done - stretch.inputLatency();
        const auto& c = controlsAt (centre, pitchReader, m);
        float semitones = c.shift;
        if (c.build.on)
        {
            const auto time = std::max (centre, pitchFloor);
            semitones = (float) momentAt (time).build.macro.pitch;
            if (centre < pitchFloor)
                m = std::min (m, (int) (pitchFloor - centre));
            else
            {
                int same = 1;
                while (same < m && (float) momentAt (centre + same).build.macro.pitch == semitones)
                    ++same;
                m = same;
            }
        }
        if (semitones != stretchShift)
        {
            stretchShift = semitones;
            stretch.setTransposeSemitones (semitones);
        }
        float* in[] { left + done, right + done };
        float* out[] { outL + done, outR + done };
        stretch.process (in, m, out, m);
        done += m;
    }
}

void Engine::catchUpShifter (std::int64_t first)
{
    // Prime the silent history at the first audible pitch. Replay any subsequent note changes
    // up to the analysis centre, even when several arrived while the shifter was asleep.
    pitchReader = delayedReader;
    float l[kChunk], r[kChunk], outL[kChunk], outR[kChunk];
    for (std::int64_t at = first - catchUp; at < first; at += kChunk)
    {
        for (int i = 0; i < kChunk; ++i)
            capture.at (at + i, l[i], r[i]);
        shift (at, l, r, outL, outR, kChunk);
    }
}

const Engine::Moment& Engine::momentAt (std::int64_t i) const
{
    return i < 0 ? before : timeline[(size_t) (i & timelineMask)];
}

void Engine::process (float* left, float* right, int n, const Transport& transport, Analyser* inputTap, Analyser* outputTap)
{
    if (timeline.empty())
        return;
    const auto& heard = momentAt (capture.size() - delay);
    heardAtBlock = { heard.ppq, heard.beatsPerSample, heard.playing };
    for (int done = 0; done < n;)
    {
        const auto first = capture.size();
        recordControls (first);
        int m = std::min (n - done, kChunk - (int) (first % kChunk));
        const auto& c = controlsAt (first - delay, delayedReader, m);
        if (first < delay)
            m = std::min (m, (int) (delay - first));
        // The smooth macro can cross the pitch threshold between control changes.
        // Start catch-up at that exact sample for every host block size.
        if (first >= delay && (c.build.on || buildRan))
        {
            // Stop the shifter and tails exactly when the last audible sample has
            // played. At 44.1 kHz neither the latency nor 10 ms ends on a chunk.
            const auto splitFade = [&m] (dsp::Ramp ramp, bool on) {
                ramp.target = on ? 1.0f : 0.0f;
                if (ramp.value == ramp.target) return;
                for (int i = 1; i < m; ++i)
                    if (ramp.next() == ramp.target)
                    {
                        m = i;
                        break;
                    }
            };
            splitFade (bypassMix, c.bypass);
            splitFade (buildMix, c.build.on);
            const auto time = first - delay;
            const bool pitched = momentAt (time).build.macro.pitch > 0;
            for (int i = 1; i < m; ++i)
                if ((momentAt (time + i).build.macro.pitch > 0) != pitched)
                {
                    m = i;
                    break;
                }
        }
        auto t = transport;
        if (t.playing)
            t.ppq += done * t.beatsPerSample;
        chunk (left + done, right + done, m, t, c, inputTap, outputTap);
        done += m;
    }
}

void Engine::chunk (float* left, float* right, int n, const Transport& transport, const Controls& c, Analyser* inputTap, Analyser* outputTap)
{
    // A mono bus plays the stereo engine on both sides of its one channel and hears their mean.
    float monoRight[kChunk];
    const bool mono = right == left;
    if (mono)
    {
        std::copy_n (left, n, monoRight);
        right = monoRight;
    }

    // The live timeline: the capture and the transport ring.
    const std::int64_t first = capture.size();
    for (int i = 0; i < n; ++i)
    {
        capture.push (left[i], right[i]);
        timeline[(size_t) ((first + i) & timelineMask)] = {
            transport.playing ? transport.ppq + i * transport.beatsPerSample : transport.ppq, transport.beatsPerSample, transport.playing, {}
        };
    }

    analyseBuild (first - stretch.inputLatency(), n);
    const auto delayed = first - delay;
    pitchFloor = std::max ((std::int64_t) 0, delayed);
    const bool buildRuns = delayed >= 0 && ! (bypassMix.value == 1 && c.bypass) && (c.build.on || buildMix.value > 0);
    if (buildRuns && ! buildRan)
        buildChain.reset();
    if (! buildRuns && delayed >= 0)
        buildChain.sampler.observe (c.build);
    buildRan = buildRuns;
    heardRun = buildRuns ? momentAt (delayed + n - 1).build.run : AutoRun {};
    heardDrop = buildRuns && momentAt (delayed + n - 1).build.dropped;

    // The modes: each runs while it is heard, and starts again from silence.
    buildMix.target = c.build.on ? 1.0f : 0.0f;
    modeMix.target = c.stepMode ? 1.0f : 0.0f;
    bypassMix.target = c.bypass ? 1.0f : 0.0f;
    const bool bypassed = bypassMix.value == 1.0f && bypassMix.target == 1.0f;
    const bool baseRuns = ! bypassed && (buildMix.value < 1.0f || buildMix.target < 1.0f);
    const bool singleRuns = baseRuns && (modeMix.value < 1.0f || modeMix.target < 1.0f);
    single.setTargets (c.single);
    if (singleRuns && ! singleRan)
        single.reset();

    // PITCH's shifter plays only while PITCH is heard: at 0 st 0 ct, off, at MIX 0 or in STEP it
    // rests, and the dry stands in for it. The delayed wet level and target decide when it wakes.
    float shiftedL[kChunk], shiftedR[kChunk];
    const bool shifts = (singleRuns && single.hearsPitch())
                        || (buildRuns && momentAt (delayed).build.macro.pitch > 0);
    if (shifts)
    {
        if (! shifterLive)
            catchUpShifter (first);
        shift (first, left, right, shiftedL, shiftedR, n);
    }
    shifterLive = shifts;

    // The delayed timeline: its input, and FX_LFO's sine at each sample's ppq.
    float dryL[kChunk], dryR[kChunk], sine[kChunk];
    double ppqs[kChunk];
    for (int i = 0; i < n; ++i)
    {
        capture.at (delayed + i, dryL[i], dryR[i]);
        const double ppq = ppqs[i] = momentAt (delayed + i).ppq;
        const double phase = (ppq - kFxLfoBeats * std::floor (ppq / kFxLfoBeats)) / kFxLfoBeats;
        lfo.target = (float) std::sin (2.0 * dsp::kPi * phase);
        sine[i] = lfo.next();
    }
    if (inputTap != nullptr)
        inputTap->push (dryL, dryR, n);

    float singleL[kChunk], singleR[kChunk];
    if (singleRuns)
        single.process (dryL, dryR, shifts ? shiftedL : dryL, shifts ? shiftedR : dryR, sine, momentAt (delayed).beatsPerSample, singleL, singleR, n);
    else
    {
        std::copy_n (dryL, n, singleL);
        std::copy_n (dryR, n, singleR);
    }
    singleRan = singleRuns;

    const bool stepRuns = baseRuns && (modeMix.value > 0.0f || modeMix.target > 0.0f);
    float stepL[kChunk], stepR[kChunk];
    step.setControls (c.steps);
    if (stepRuns)
    {
        if (! stepRan)
            step.reset();
        StepMoment moments[kChunk];
        for (int i = 0; i < n; ++i)
        {
            const auto& m = momentAt (delayed + i);
            moments[i] = { m.ppq, m.beatsPerSample, m.playing };
        }
        step.process (capture, delayed, moments, stepL, stepR, n);
    }
    else
    {
        std::copy_n (dryL, n, stepL);
        std::copy_n (dryR, n, stepR);
    }
    stepRan = stepRuns;

    const auto sounds = banks.acquire (c.build);

    // MIX, OUTPUT, BYPASS.
    mix.target = c.mix;
    gain.target = c.gain;
    for (int i = 0; i < n; ++i)
    {
        const float mw = modeMix.next(), bw = bypassMix.next(), m = mix.next(), g = gain.next();
        float l = mw == 0.0f ? singleL[i] : mw == 1.0f ? stepL[i] : singleL[i] + mw * (stepL[i] - singleL[i]);
        float r = mw == 0.0f ? singleR[i] : mw == 1.0f ? stepR[i] : singleR[i] + mw * (stepR[i] - singleR[i]);
        const float build = buildMix.next();
        if (buildRuns && build > 0)
        {
            const auto& t = momentAt (delayed + i);
            const Pair dry { dryL[i], dryR[i] };
            const Pair pitched = shifts ? Pair { shiftedL[i], shiftedR[i] } : dry;
            const auto samples = buildChain.sampler.process (c.build, sounds, t.ppq, t.beatsPerSample, t.playing, t.build);
            auto wet = buildChain.process (dry, pitched, t.build, t.ppq, t.beatsPerSample, samples);
            wet[0] += samples.bus[0];
            wet[1] += samples.bus[1];
            l = build == 1 ? wet[0] : l + build * (wet[0] - l);
            r = build == 1 ? wet[1] : r + build * (wet[1] - r);
        }
        if (m != 1.0f)
        {
            l = dryL[i] + m * (l - dryL[i]);
            r = dryR[i] + m * (r - dryR[i]);
        }
        if (g != 1.0f)
        {
            l *= g;
            r *= g;
        }
        if (bw == 1.0f)
        {
            l = dryL[i];
            r = dryR[i];
        }
        else if (bw != 0.0f)
        {
            l += bw * (dryL[i] - l);
            r += bw * (dryR[i] - r);
        }
        left[i] = mono ? 0.5f * (l + r) : l;
        right[i] = r;
    }
    if (outputTap != nullptr)
        outputTap->push (left, mono ? left : right, n, ppqs);
}

} // namespace dfx
