#include "PluginState.h"

#include "../bridge/Contract.h"

namespace dfx
{

namespace
{
    constexpr const char* kStateType = "DiceFx";
    constexpr int kStateVersion = 1;

    /** A raw APVTS value as its spec writes it: the APVTS keeps a float through 0..1, so its 0.72
        reads 0.7200000286 and OUTPUT's 0 dB reads 7e-7. To 1e-5, it reads 0.72 and 0. */
    double plain (const std::atomic<float>* value)
    {
        return std::round ((double) value->load() * 1e5) / 1e5;
    }
}

BuildControls ParamAtomics::build() const
{
    BuildControls b;
    b.on = buildOn->load() >= 0.5f;
    b.drop = drop->load() >= 0.5f;
    b.autoPressed = autoPressed->load() >= 0.5f;
    b.rollSound = { (int) rollBank->load(), (int) rollPad->load() };
    b.hitSound = { (int) hitBank->load(), (int) hitPad->load() };
    b.amount = plain (amount);
    b.length = (int) length->load();
    b.bank = (int) bank->load();
    b.roll = (int) roll->load();
    b.color = plain (color);
    b.colorType = (int) colorType->load();
    b.volume = plain (volume);
    for (size_t i = 0; i < b.pads.size(); ++i)
        b.pads[i] = pads[i]->load() >= 0.5f;
    for (size_t i = 0; i < b.leverOn.size(); ++i)
    {
        b.leverOn[i] = leverOn[i]->load() >= 0.5f;
        b.leverType[i] = (int) leverType[i]->load();
    }
    return b;
}

void SharedGrid::set (const StepFx& fx)
{
    steps.store (fx.steps, std::memory_order_relaxed);
    rate.store ((int) fx.rate, std::memory_order_relaxed);
    for (size_t k = 0; k < mask.size(); ++k)
        mask[k].store (fx.rows[k].steps, std::memory_order_relaxed);
}

StepFx SharedGrid::read() const
{
    StepFx fx;
    fx.steps = steps.load (std::memory_order_relaxed);
    fx.rate = (StepRate) rate.load (std::memory_order_relaxed);
    for (size_t k = 0; k < mask.size(); ++k)
        fx.rows[k].steps = mask[k].load (std::memory_order_relaxed);
    return fx;
}

PluginState::PluginState (juce::AudioProcessor& processor, bool isStandalone, const juce::File& catalog)
    : apvts (processor, nullptr, kStateType, createLayout()), standalone (isStandalone), banks (catalog)
{
    const auto raw = [this] (const std::string& id) { return apvts.getRawParameterValue (id); };
    params.buildOn = raw ("build.on");
    params.amount = raw ("build.amount");
    params.length = raw ("build.length");
    params.drop = raw ("build.drop");
    params.autoPressed = raw ("build.auto");
    params.rollBank = raw ("build.roll.bank");
    params.rollPad = raw ("build.roll.pad");
    params.hitBank = raw ("build.hit.bank");
    params.hitPad = raw ("build.hit.pad");
    params.bank = raw ("sampler.bank");
    params.roll = raw ("sampler.roll");
    params.color = raw ("sampler.color");
    params.colorType = raw ("sampler.colorType");
    params.volume = raw ("sampler.volume");
    for (size_t i = 0; i < params.pads.size(); ++i)
        params.pads[i] = raw (std::string ("sampler.pad.") + (char) ('a' + i));
    for (size_t i = 0; i < params.leverOn.size(); ++i)
    {
        const auto id = "build.lever" + std::to_string (i + 1);
        params.leverOn[i] = raw (id + ".on");
        params.leverType[i] = raw (id + ".type");
    }
    params.mode = raw ("mode");
    params.mix = raw ("mix");
    params.output = raw ("output");
    params.bypass = raw ("bypass");
    constexpr std::array<const char*, 4> slots { "on", "amount", "a", "b" };
    for (size_t k = 0; k < (size_t) kSingleKinds; ++k)
        for (size_t s = 0; s < slots.size(); ++s)
            params.single[k][s] = raw (singleId ((SingleKind) k, slots[s]));
    for (size_t k = 0; k < (size_t) kStepKinds; ++k)
    {
        const auto kind = (StepKind) k;
        params.stepOn[k] = raw (stepId (kind, "on"));
        if (kStepSpecs[k].hasAmount)
            params.stepAmount[k] = raw (stepId (kind, "amount"));
        if (kStepSpecs[k].options > 0)
            params.stepOption[k] = raw (stepId (kind, "option"));
    }
    for (const auto& spec : paramSpecs())
        apvts.addParameterListener (spec.id, this);
    grid.set (gridState);
}

PluginState::~PluginState()
{
    for (const auto& spec : paramSpecs())
        apvts.removeParameterListener (spec.id, this);
}

void PluginState::parameterChanged (const juce::String&, float)
{
    changes.fetch_add (1, std::memory_order_relaxed);
}

void PluginState::setParam (const std::string& id, double value)
{
    auto* param = apvts.getParameter (id);
    if (param == nullptr)
        return;
    const bool inGesture = gestures.count (id) != 0;
    if (! inGesture)
        param->beginChangeGesture();
    param->setValueNotifyingHost (param->convertTo0to1 ((float) value));
    if (! inGesture)
        param->endChangeGesture();
}

bool PluginState::setGrid (const StepFx& fx)
{
    {
        const std::scoped_lock guard (lock);
        if (gridState.steps == fx.steps && gridState.rate == fx.rate
            && std::equal (gridState.rows.begin(), gridState.rows.end(), fx.rows.begin(),
                           [] (const StepRow& a, const StepRow& b) { return a.steps == b.steps; }))
            return false;
        gridState = fx;
    }
    grid.set (fx);
    changes.fetch_add (1, std::memory_order_relaxed);
    return true;
}

std::optional<std::string> PluginState::apply (const Command& command)
{
    bool gridChanged = false;
    if (const auto* set = std::get_if<cmd::ParamSet> (&command))
    {
        setParam (set->id, set->value);
    }
    else if (const auto* gesture = std::get_if<cmd::ParamGesture> (&command))
    {
        auto* param = apvts.getParameter (gesture->id);
        if (gesture->begin && gestures.insert (gesture->id).second)
            param->beginChangeGesture();
        else if (! gesture->begin && gestures.erase (gesture->id) != 0)
            param->endChangeGesture();
    }
    else if (const auto* sent = std::get_if<cmd::StepSetGrid> (&command))
    {
        gridChanged = setGrid (sent->grid);
    }
    else if (const auto* dice = std::get_if<cmd::StepDice> (&command))
    {
        const auto dealt = diceStepFx (dice->seed, dice->density, stepFx(), dice->group);
        gridChanged = setGrid (dealt);
        for (size_t k = 0; k < (size_t) kStepKinds; ++k)
        {
            const auto kind = (StepKind) k;
            const auto& row = dealt.rows[k];
            setParam (stepId (kind, "on"), row.on ? 1 : 0);
            if (kStepSpecs[k].hasAmount)
                setParam (stepId (kind, "amount"), row.amount);
            if (kStepSpecs[k].options > 0)
                setParam (stepId (kind, "option"), row.option);
        }
    }
    else if (const auto* load = std::get_if<cmd::PresetLoad> (&command))
    {
        const auto* preset = findPreset (load->name);
        if (preset == nullptr)
            return "Unknown preset " + load->name;
        for (size_t k = 0; k < (size_t) kSingleKinds; ++k)
        {
            const auto kind = (SingleKind) k;
            const auto& slot = preset->single[k];
            setParam (singleId (kind, "on"), slot.on ? 1 : 0);
            setParam (singleId (kind, "amount"), slot.amount);
            setParam (singleId (kind, "a"), slot.a);
            setParam (singleId (kind, "b"), slot.b);
        }
        {
            const std::scoped_lock guard (lock);
            presetName = preset->name;
        }
        changes.fetch_add (1, std::memory_order_relaxed);
    }
    else if (const auto* playing = std::get_if<cmd::TransportSetPlaying> (&command))
    {
        transport.internalPlaying = playing->playing;
        changes.fetch_add (1, std::memory_order_relaxed);
    }
    else if (const auto* tempo = std::get_if<cmd::TransportSetBpm> (&command))
    {
        transport.internalBpm = std::clamp (tempo->bpm, kInternalBpmMin, kInternalBpmMax);
        changes.fetch_add (1, std::memory_order_relaxed);
    }
    // Only UI edits ask the host to save. A listener can read the complete state, including dice's parameters.
    if (gridChanged)
        apvts.processor.updateHostDisplay (juce::AudioProcessor::ChangeDetails{}.withNonParameterStateChanged (true));
    return std::nullopt;
}

SingleFx PluginState::single() const
{
    SingleFx fx;
    for (size_t k = 0; k < fx.size(); ++k)
    {
        const auto& p = params.single[k];
        fx[k] = { p[0]->load() >= 0.5f, plain (p[1]), plain (p[2]), plain (p[3]) };
    }
    return fx;
}

StepFx PluginState::stepFx() const
{
    StepFx fx;
    {
        const std::scoped_lock guard (lock);
        fx = gridState;
    }
    for (size_t k = 0; k < fx.rows.size(); ++k)
    {
        auto& row = fx.rows[k];
        row.on = params.stepOn[k]->load() >= 0.5f;
        row.amount = params.stepAmount[k] != nullptr ? plain (params.stepAmount[k]) : 0.0;
        row.option = params.stepOption[k] != nullptr ? (int) std::lround (params.stepOption[k]->load()) : 0;
    }
    return fx;
}

EngineView PluginState::view() const
{
    EngineView v;
    v.mode = params.mode->load() >= 0.5f ? Mode::step : Mode::single;
    v.single = single();
    v.step = stepFx();
    v.build = params.build();
    v.dropped = dropped.load();
    v.run = { running.load(), startPpq.load(), bars.load() };
    banks.describeView (v);
    v.mix = plain (params.mix);
    v.output = plain (params.output);
    v.bypass = params.bypass->load() >= 0.5f;
    {
        const std::scoped_lock guard (lock);
        v.preset = presetName;
    }
    const auto* preset = findPreset (v.preset);
    v.presetModified = preset == nullptr || ! sameChain (v.single, preset->single);
    v.internalBpm = transport.internalBpm.load();
    v.fromHost = transport.fromHost.load();
    v.bpm = transport.bpm.load();
    v.playing = transport.playing.load();
    v.standalone = standalone;
    return v;
}

juce::MemoryBlock PluginState::save()
{
    auto state = apvts.copyState();
    {
        const std::scoped_lock guard (lock);
        state.setProperty ("grid", juce::JSON::toString (bridge::gridVar (gridState), true), nullptr);
        state.setProperty ("preset", juce::String (presetName), nullptr);
    }
    state.setProperty ("internalBpm", transport.internalBpm.load(), nullptr);
    state.setProperty ("version", kStateVersion, nullptr);
    juce::MemoryBlock data;
    if (const auto xml = state.createXml())
        juce::AudioProcessor::copyXmlToBinary (*xml, data);
    return data;
}

bool PluginState::restore (const void* data, int size)
{
    const auto xml = juce::AudioProcessor::getXmlFromBinary (data, size);
    if (xml == nullptr || ! xml->hasTagName (kStateType))
        return false;
    auto state = juce::ValueTree::fromXml (*xml);
    const auto gridVar = juce::JSON::parse (state.getProperty ("grid").toString());
    const auto preset = state.getProperty ("preset", kDefaultPreset).toString().toStdString();
    const double bpm = state.getProperty ("internalBpm", kInternalBpmDefault);
    for (const auto* key : { "grid", "preset", "internalBpm", "version" })
        state.removeProperty (key, nullptr);
    // A state saved before a parameter existed (1.0.x has no delay.*) has no child for it, and the
    // APVTS would keep its value from before the load: it takes its default, as in a fresh instance.
    for (const auto& spec : paramSpecs())
        if (const juce::String id (spec.id); ! state.getChildWithProperty ("id", id).isValid())
            state.appendChild (juce::ValueTree ("PARAM", { { "id", id }, { "value", spec.def } }), nullptr);
    apvts.replaceState (state);
    setGrid (bridge::stepFxOf (gridVar));
    {
        const std::scoped_lock guard (lock);
        presetName = findPreset (preset) != nullptr ? preset : kDefaultPreset;
    }
    transport.internalBpm = std::clamp (std::isfinite (bpm) ? bpm : kInternalBpmDefault, kInternalBpmMin, kInternalBpmMax);
    changes.fetch_add (1, std::memory_order_relaxed);
    return true;
}

} // namespace dfx
