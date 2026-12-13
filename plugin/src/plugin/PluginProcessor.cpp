#include "PluginProcessor.h"

namespace
{
    bool loadedAsStandalone()
    {
        return juce::PluginHostType::getPluginLoadedAs() == juce::AudioProcessor::wrapperType_Standalone;
    }

    std::unique_ptr<juce::FileLogger> openLog()
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("Library/Logs/" JucePlugin_Name);
        dir.createDirectory();
        // The build id (CMakeLists.txt): the log says which build wrote it.
        return std::make_unique<juce::FileLogger> (dir.getChildFile (JucePlugin_Name ".log"),
                                                   juce::String (JucePlugin_Name " " JucePlugin_VersionString " (") + juce::String (DICEFX_BUILD_NUMBER) + ") " DICEFX_COMMIT,
                                                   512 * 1024);
    }
}

juce::AudioProcessor::BusesProperties DiceFxProcessor::buses()
{
    auto b = BusesProperties();
    if (! loadedAsStandalone())
        b = b.withInput ("Input", juce::AudioChannelSet::stereo(), true);
    return b.withOutput ("Output", juce::AudioChannelSet::stereo(), true);
}

DiceFxProcessor::DiceFxProcessor()
    : DiceFxProcessor (juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                           .getChildFile ("Library/Application Support/" JucePlugin_Name "/banks.json"))
{
}

DiceFxProcessor::DiceFxProcessor (const juce::File& catalog)
    // Outside a plugin wrapper (DiceFxTests and its --process) nothing goes to the user's log.
    : AudioProcessor (buses()), logger (wrapperType == wrapperType_Undefined ? nullptr : openLog()),
      pluginState (*this, loadedAsStandalone(), catalog)
{
    // A host may ask for the latency before prepareToPlay.
    engine.prepare (44100);
    setLatencySamples (engine.latency());
    log (juce::String ("instance: ") + getWrapperTypeDescription (wrapperType) + " in " + juce::PluginHostType().getHostDescription());
}

void DiceFxProcessor::log (const juce::String& line)
{
    if (logger != nullptr)
        logger->logMessage (line);
}

bool DiceFxProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    const auto in = layouts.getMainInputChannelSet();
    const bool outOk = out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono();
    return outOk && (in.isDisabled() || in == out);
}

void DiceFxProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    rate = sampleRate;
    log ("prepare: " + juce::String (sampleRate) + " Hz, " + juce::String (samplesPerBlock) + " samples");
    input.prepare (sampleRate);
    output.prepare (sampleRate);
    lastBlockBeats = 0;
    advancedLastBlock = false;
    internalPpq = 0;
    pluginState.reportBuild (false, {});
    pluginState.banks.prepare (sampleRate, pluginState.params);
    engine.prepare (sampleRate);
    demo.prepare (sampleRate);
    // PITCH's latency, always: a latency that moved with a parameter would make the host re-align
    // the track mid-song (shared/contract.ts § Global).
    setLatencySamples (engine.latency());
}

void DiceFxProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    midi.clear();
    const int n = buffer.getNumSamples();
    auto& transport = pluginState.transport;

    double ppq = 0, bpm = 0;
    bool playing = false, fromHost = false;
    if (auto* head = getPlayHead())
        if (auto pos = head->getPosition())
            if (auto p = pos->getPpqPosition())
                if (auto b = pos->getBpm(); b && *b > 0)
                {
                    fromHost = true;
                    ppq = *p;
                    bpm = *b;
                    playing = pos->getIsPlaying();
                }

    if (fromHost)
    {
        // Live as AU advances ppq without setting isPlaying. One regular advance allows one
        // jump, so a loop keeps playing but a stationary ppq or a locate at rest cannot start it.
        hostSaysPlaying = hostSaysPlaying || playing;
        const bool advanced = lastBlockBeats > 0 && ppq > lastHostPpq && std::abs (ppq - (lastHostPpq + lastBlockBeats)) < 1e-3;
        if (! hostSaysPlaying)
            playing = advanced || (advancedLastBlock && ppq != lastHostPpq);
        advancedLastBlock = advanced;
        lastHostPpq = ppq;
        lastBlockBeats = n * bpm / (60.0 * rate);
    }
    else
    {
        // The internal clock: stopped, it sits at ppq 0, so a play starts on the grid's first step.
        lastBlockBeats = 0;
        advancedLastBlock = false;
        bpm = transport.internalBpm.load (std::memory_order_relaxed);
        playing = transport.internalPlaying.load (std::memory_order_relaxed);
        if (! playing)
            internalPpq = 0;
        ppq = internalPpq;
        if (playing)
            internalPpq += n * bpm / (60.0 * rate);
    }
    if (const int channels = buffer.getNumChannels(); channels > 0)
    {
        float* l = buffer.getWritePointer (0);
        float* r = channels > 1 ? buffer.getWritePointer (1) : l;
        if (getTotalNumInputChannels() == 0)
        {
            // No input (the Standalone): DEMO, in time with the transport, while it plays.
            buffer.clear();
            demo.render (l, r, n, ppq, bpm / (60.0 * rate), playing);
        }
        engine.process (l, r, n, { ppq, bpm / (60.0 * rate), playing }, &input, &output);
        pluginState.reportBuild (engine.dropped(), engine.autoRun());
        for (int c = 2; c < channels; ++c)
            buffer.clear (c, 0, n);
    }

    // The page's tick is what plays now: every path runs the latency behind its input and the
    // host's delay compensation lines that up with the song (shared/contract.ts § Transport).
    const auto heard = engine.heard();
    transport.ppq.store (heard.ppq, std::memory_order_relaxed);
    transport.bpm.store (bpm, std::memory_order_relaxed);
    transport.playing.store (heard.playing, std::memory_order_relaxed);
    transport.fromHost.store (fromHost, std::memory_order_relaxed);
}

dfx::spectrum::Frame DiceFxProcessor::takeFrame()
{
    dfx::spectrum::Frame frame;
    frame.input = input.take();
    frame.output = output.take (&frame.ppq);
    return frame;
}

juce::AudioProcessorParameter* DiceFxProcessor::getBypassParameter() const
{
    return pluginState.apvts.getParameter ("bypass");
}

void DiceFxProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    destData = pluginState.save();
}

void DiceFxProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto apply = [this, block = juce::MemoryBlock (data, (size_t) sizeInBytes)]
    {
        log (pluginState.restore (block.getData(), (int) block.getSize()) ? "state: restored" : "state: not a " JucePlugin_Name " state, ignored");
    };
    if (juce::MessageManager::existsAndIsCurrentThread())
        apply();
    else
        juce::MessageManager::callAsync ([weak = std::weak_ptr<bool> (alive), apply]
        {
            if (auto a = weak.lock(); a && *a)
                apply();
        });
}

