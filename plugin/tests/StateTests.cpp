// PluginState: the commands the bridge parses land as host parameter changes or state, EngineState
// is drawn from it, and the plugin's state saves and restores all of it, the step grid included.

#include "Harness.h"
#include "Test.h"
#include "../src/plugin/PluginProcessor.h"

using namespace dfx;
using dfxtest::json;
using dfxtest::run;

namespace
{
    float raw (PluginState& s, const char* id) { return s.apvts.getRawParameterValue (id)->load(); }

    /** Counts the host's gestures and value changes, as a DAW recording automation sees them. */
    struct Recorder final : juce::AudioProcessorListener
    {
        int begins = 0, ends = 0, values = 0, gridChanges = 0;
        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override { ++values; }
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
        {
            if (details.nonParameterStateChanged)
            {
                CHECK (juce::MessageManager::existsAndIsCurrentThread());
                ++gridChanges;
            }
        }
        void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor*, int) override { ++begins; }
        void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor*, int) override { ++ends; }
    };
}

TEST_CASE ("state: painting, CLEAR and dice notify the host once per grid edit, restoring never does")
{
    DiceFxProcessor processor;
    Recorder rec;
    processor.addListener (&rec);
    auto& state = processor.state();
    const auto paint = json (R"({"type":"step.setGrid","grid":{"steps":16,"rate":"1/16","rows":{"gate":[3]}}})");
    const auto clear = json (R"({"type":"step.setGrid","grid":{"steps":16,"rate":"1/16","rows":{}}})");
    CHECK_EQ (run (state, paint), std::string());
    CHECK_EQ (rec.gridChanges, 1);
    juce::MemoryBlock saved;
    processor.getStateInformation (saved);
    rec.gridChanges = 0;
    CHECK_EQ (run (state, clear), std::string());
    CHECK_EQ (rec.gridChanges, 1);
    CHECK_EQ (rec.values + rec.begins + rec.ends, 0);
    rec.gridChanges = 0;
    CHECK_EQ (run (state, clear), std::string());
    CHECK_EQ (rec.gridChanges, 0);
    CHECK_EQ (run (state, json (R"({"type":"step.dice","seed":42,"density":0.8,"group":"bass"})")), std::string());
    CHECK_EQ (rec.gridChanges, 1);
    rec.gridChanges = 0;
    processor.setStateInformation (saved.getData(), (int) saved.getSize());
    CHECK (state.stepFx().row (StepKind::gate).steps == (1u << 3));
    CHECK_EQ (rec.gridChanges, 0);
    processor.removeListener (&rec);
}

TEST_CASE ("state: a fresh instance is INIT in SINGLE, the grid empty at 16 sixteenths, unmodified")
{
    dfxtest::Host host;
    const auto v = host.state.view();
    CHECK (v.mode == Mode::single);
    CHECK (v.single == defaultSingle());
    CHECK (v.single == findPreset (kDefaultPreset)->single);
    CHECK_EQ (v.preset, std::string (kDefaultPreset));
    CHECK (! v.presetModified);
    CHECK (v.step == StepFx());
    CHECK_EQ (v.mix, 1.0);
    CHECK_EQ (v.output, 0.0);
    CHECK (! v.bypass);
    CHECK_EQ (v.internalBpm, kInternalBpmDefault);
}

TEST_CASE ("state: param.set keeps what paramValue keeps, as one host gesture unless one is open")
{
    dfxtest::Host host;
    Recorder rec;
    host.addListener (&rec);
    const auto before = host.state.serial();
    CHECK_EQ (run (host.state, json (R"({"type":"param.set","id":"drive.amount","value":0.4})")), std::string());
    CHECK_NEAR (raw (host.state, "drive.amount"), 0.4, 1e-6);
    CHECK_EQ (rec.begins, 1);
    CHECK_EQ (rec.ends, 1);
    CHECK (host.state.serial() > before);
    CHECK (host.state.view().presetModified);

    // A knob drag: one gesture around every value.
    CHECK_EQ (run (host.state, json (R"({"type":"param.gesture","id":"filter.amount","begin":true})")), std::string());
    for (const double v : { -0.1, -0.2, -0.3 })
        run (host.state, json ((R"({"type":"param.set","id":"filter.amount","value":)" + std::to_string (v) + "}").c_str()));
    CHECK_EQ (run (host.state, json (R"({"type":"param.gesture","id":"filter.amount","begin":false})")), std::string());
    CHECK_EQ (rec.begins, 2);
    CHECK_EQ (rec.ends, 2);
    CHECK_NEAR (raw (host.state, "filter.amount"), -0.3, 1e-6);

    CHECK_EQ (run (host.state, json (R"({"type":"param.set","id":"pitch.amount","value":3.4})")), std::string());
    CHECK_NEAR (raw (host.state, "pitch.amount"), 3.0, 1e-6);
    CHECK_EQ (run (host.state, json (R"({"type":"param.set","id":"nope","value":1})")), std::string ("Unknown parameter nope"));
    CHECK_EQ (run (host.state, json (R"({"type":"param.gesture","id":"mix"})")), std::string ("param.gesture needs begin: true or false"));
    host.removeListener (&rec);
}

TEST_CASE ("state: preset.load sets the whole SINGLE chain and names it; moving a knob marks it modified; an unknown name changes nothing")
{
    dfxtest::Host host;
    CHECK_EQ (run (host.state, json (R"({"type":"preset.load","name":"LO-FI"})")), std::string());
    auto v = host.state.view();
    CHECK_EQ (v.preset, std::string ("LO-FI"));
    CHECK (! v.presetModified);
    CHECK (v.single == findPreset ("LO-FI")->single);
    CHECK_NEAR (raw (host.state, "crush.b"), 0.6, 1e-6);
    CHECK_NEAR (raw (host.state, "verb.a"), 0.72, 1e-6);   // left out: its default

    run (host.state, json (R"({"type":"param.set","id":"crush.b","value":0.9})"));
    CHECK (host.state.view().presetModified);
    run (host.state, json (R"({"type":"param.set","id":"crush.b","value":0.6})"));
    CHECK (! host.state.view().presetModified);

    CHECK_EQ (run (host.state, json (R"({"type":"preset.load","name":"NOPE"})")), std::string ("Unknown preset NOPE"));
    CHECK_EQ (host.state.view().preset, std::string ("LO-FI"));
    // The mode, the mix and the grid are not the preset's.
    run (host.state, json (R"({"type":"param.set","id":"mode","value":1})"));
    run (host.state, json (R"({"type":"preset.load","name":"INIT"})"));
    CHECK (host.state.view().mode == Mode::step);
}

TEST_CASE ("state: the plugin state saves and restores every parameter, the grid, the preset and the internal tempo")
{
    dfxtest::Host a;
    run (a.state, json (R"({"type":"preset.load","name":"WIDE SPACE"})"));
    run (a.state, json (R"({"type":"param.set","id":"mode","value":1})"));
    run (a.state, json (R"({"type":"param.set","id":"output","value":-6})"));
    run (a.state, json (R"({"type":"param.set","id":"step.echo.option","value":1})"));
    run (a.state, json (R"({"type":"step.setGrid","grid":{"steps":32,"rate":"1/8","rows":{"repeat":[1,2],"gate":[4,20],"echo":[31]}}})"));
    run (a.state, json (R"({"type":"transport.setBpm","bpm":128})"));
    run (a.state, json (R"({"type":"param.set","id":"pan.b","value":0.5})"));
    juce::MemoryBlock saved;
    a.getStateInformation (saved);

    dfxtest::Host b;
    b.setStateInformation (saved.getData(), (int) saved.getSize());
    const auto va = a.state.view(), vb = b.state.view();
    CHECK (vb.mode == Mode::step);
    CHECK (vb.single == va.single);
    CHECK (vb.step == va.step);
    CHECK_EQ (vb.step.steps, 32);
    CHECK (vb.step.rate == StepRate::eighth);
    CHECK_EQ (vb.step.row (StepKind::gate).steps, (1u << 4) | (1u << 20));
    CHECK_EQ (vb.step.row (StepKind::echo).option, 1);
    CHECK_NEAR (vb.output, -6.0, 1e-6);
    CHECK_EQ (vb.preset, std::string ("WIDE SPACE"));
    CHECK (vb.presetModified);
    CHECK_EQ (vb.internalBpm, 128.0);
    // The audio thread's copy of the grid follows.
    CHECK_EQ (b.state.grid.read().row (StepKind::repeat).steps, (1u << 1) | (1u << 2));

    // Not this plugin's state: nothing changes.
    const char junk[] = "not a state";
    CHECK (! b.state.restore (junk, sizeof junk));
    CHECK (b.state.view().mode == Mode::step);
}

TEST_CASE ("state: restoring a retired factory preset preserves the saved sound and uses the default label")
{
    dfxtest::Host host;
    run (host.state, json (R"({"type":"param.set","id":"drive.amount","value":0.4})"));
    const auto saved = host.state.save();
    const auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), (int) saved.getSize());
    CHECK (xml != nullptr);
    xml->setAttribute ("preset", "RETIRED PRESET");
    juce::MemoryBlock olderState;
    juce::AudioProcessor::copyXmlToBinary (*xml, olderState);
    dfxtest::Host reopened;
    CHECK (reopened.state.restore (olderState.getData(), (int) olderState.getSize()));
    const auto view = reopened.state.view();
    CHECK_EQ (view.preset, std::string (kDefaultPreset));
    CHECK (view.presetModified);
    CHECK (view.single == host.state.view().single);
}

TEST_CASE ("state: a state saved before DELAY existed loads with DELAY at its defaults, whatever the instance had")
{
    // 1.0.x saved no delay.* parameters: its state is today's without them.
    dfxtest::Host saver;
    run (saver.state, json (R"({"type":"preset.load","name":"WARM GLUE"})"));
    run (saver.state, json (R"({"type":"param.set","id":"output","value":-6})"));
    const auto saved = saver.state.save();
    const auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), (int) saved.getSize());
    CHECK (xml != nullptr);
    if (xml == nullptr)
        return;
    std::vector<juce::XmlElement*> delayParams;
    for (auto* child : xml->getChildIterator())
        if (child->getStringAttribute ("id").startsWith ("delay."))
            delayParams.push_back (child);
    CHECK_EQ (delayParams.size(), (size_t) 4);
    for (auto* child : delayParams)
        xml->removeChildElement (child, true);
    juce::MemoryBlock older;
    juce::AudioProcessor::copyXmlToBinary (*xml, older);

    // An instance with its DELAY up, as a set playing a dub throw would have it.
    dfxtest::Host host;
    for (const auto* set : { R"({"type":"param.set","id":"delay.on","value":0})", R"({"type":"param.set","id":"delay.amount","value":0.8})",
                             R"({"type":"param.set","id":"delay.a","value":6})", R"({"type":"param.set","id":"delay.b","value":0.9})" })
        run (host.state, json (set));
    CHECK (host.state.restore (older.getData(), (int) older.getSize()));
    const auto view = host.state.view();
    CHECK (view.single == findPreset ("WARM GLUE")->single);
    CHECK_EQ (view.preset, std::string ("WARM GLUE"));
    CHECK (! view.presetModified);
    CHECK_NEAR (view.output, -6.0, 1e-6);
    for (const char* id : { "delay.on", "delay.amount", "delay.a", "delay.b" })
        if (const auto* spec = findParam (id); spec != nullptr)
            CHECK_NEAR (raw (host.state, id), spec->def, 1e-6);
        else
            dfxtest::fail (__FILE__, __LINE__, std::string ("no parameter ") + id);
}

TEST_CASE ("state: host automation of every parameter reaches the page: the serial moves and EngineState shows the new value")
{
    // Where each parameter sits in EngineState, as the page reads it (ui/src/domain/params.ts paramOf).
    const auto shown = [] (const juce::var& v, const std::string& id) -> juce::var
    {
        const juce::String s (id);
        if (s == "mode")
            return v["mode"];
        if (s == "mix" || s == "output" || s == "bypass")
            return v["global"][juce::Identifier (s)];
        const auto parts = juce::StringArray::fromTokens (s, ".", "");
        if (parts[0] == "build" || parts[0] == "sampler")
        {
            if (parts[1] == "auto") return v["build"]["autoPressed"];
            if (parts[0] == "build" && parts.size() == 3 && (parts[1] == "roll" || parts[1] == "hit"))
                return v["build"][juce::Identifier (parts[1] + "Sound")][juce::Identifier (parts[2])];
            if (parts[1].startsWith ("lever"))
                return v["build"]["levers"][parts[1].getTrailingIntValue() - 1][juce::Identifier (parts[2])];
            if (parts[1] == "pad")
                return v["build"]["pads"][parts[2][0] - 'a'];
            return v["build"][juce::Identifier (parts[1])];
        }
        if (parts[0] == "step")
            return v["step"]["rows"][juce::Identifier (parts[1])][juce::Identifier (parts[2])];
        return v["single"][juce::Identifier (parts[0])][juce::Identifier (parts[1])];
    };
    dfxtest::Host host;
    int moved = 0;
    for (const auto& spec : paramSpecs())
    {
        // A value away from its default, as an automation lane would send it.
        double want = spec.type == ParamType::boolean ? 1.0 - spec.def
                    : spec.type == ParamType::choice  ? std::fmod (spec.def + 1.0, (double) spec.choices.size())
                                                      : paramValue (spec, spec.min + 0.37 * (spec.max - spec.min));
        if (want == spec.def)
            want = paramValue (spec, spec.min + 0.71 * (spec.max - spec.min));
        auto* param = host.state.apvts.getParameter (spec.id);
        const auto before = host.state.serial();
        param->setValueNotifyingHost (param->convertTo0to1 ((float) want));
        CHECK (host.state.serial() > before);
        const auto got = shown (bridge::toVar (host.state.view()), spec.id);
        const double value = spec.id == "mode" ? (got.toString() == "step" ? 1.0 : 0.0) : got.isBool() ? ((bool) got ? 1.0 : 0.0) : (double) got;
        if (std::abs (value - want) > 1e-4)
            dfxtest::fail (__FILE__, __LINE__, spec.id + " shows " + std::to_string (value) + " after automation to " + std::to_string (want));
        ++moved;
    }
    CHECK_EQ (moved, 77);
}

TEST_CASE ("state: transport.setPlaying and setBpm drive the internal clock, the tempo clamped to 40..240")
{
    dfxtest::Host host (true);
    CHECK (host.state.view().standalone);
    run (host.state, json (R"({"type":"transport.setPlaying","playing":true})"));
    CHECK (host.state.transport.internalPlaying.load());
    run (host.state, json (R"({"type":"transport.setBpm","bpm":400})"));
    CHECK_EQ (host.state.view().internalBpm, 240.0);
    run (host.state, json (R"({"type":"transport.setBpm","bpm":12})"));
    CHECK_EQ (host.state.view().internalBpm, 40.0);
    CHECK_EQ (run (host.state, json (R"({"type":"transport.setBpm"})")), std::string ("transport.setBpm needs a bpm"));
    CHECK_EQ (run (host.state, json (R"({"type":"warp.drive"})")), std::string ("Unknown command warp.drive"));
}

TEST_CASE ("state: a 53-parameter STEP save clears all 24 new controls and keeps STEP automation at 1")
{
    dfxtest::Host host;
    run (host.state, json (R"({"type":"param.set","id":"mode","value":1})"));
    const auto saved = host.state.save();
    auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), (int) saved.getSize());
    CHECK (xml != nullptr);
    if (! xml) return;
    std::vector<juce::XmlElement*> additions;
    for (auto* child : xml->getChildIterator())
    {
        const auto id = child->getStringAttribute ("id");
        if (id.startsWith ("build.") || id.startsWith ("sampler.")) additions.push_back (child);
    }
    CHECK_EQ (additions.size(), (size_t) 24);
    for (auto* child : additions)
    {
        auto* p = host.state.apvts.getParameter (child->getStringAttribute ("id"));
        p->setValueNotifyingHost (p->getDefaultValue() > 0.5f ? 0.0f : 1.0f);
        xml->removeChildElement (child, true);
    }
    juce::MemoryBlock older;
    juce::AudioProcessor::copyXmlToBinary (*xml, older);
    CHECK (host.state.restore (older.getData(), (int) older.getSize()));
    CHECK_EQ (host.state.apvts.getParameter ("mode")->getValue(), 1.0f);
    CHECK (host.state.view().build == BuildControls {});
    CHECK (bridge::toVar (host.state.view())["mode"] == "step");
}
