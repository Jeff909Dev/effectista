#include "Contract.h"

#include <algorithm>
#include <cmath>

namespace dfx::bridge
{

namespace
{
    juce::var object (std::initializer_list<std::pair<const char*, juce::var>> fields)
    {
        auto* o = new juce::DynamicObject();
        for (const auto& [k, v] : fields)
            o->setProperty (k, v);
        return juce::var (o);
    }

    bool isNumber (const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

    std::optional<double> number (const juce::var& o, const char* key)
    {
        const auto& v = o[key];
        if (isNumber (v))
            return (double) v;
        return std::nullopt;
    }

    /** STEP_RATES, by StepRate. */
    constexpr std::array<const char*, 3> kStepRateNames { "1/8", "1/16", "1/32" };

    juce::Array<juce::var> stepList (const StepRow& row, int steps)
    {
        juce::Array<juce::var> list;
        for (int s = 0; s < steps; ++s)
            if (row.steps & (1u << s))
                list.add (s);
        return list;
    }

    /** A row's steps as sent: whole, in range, once (the bits make them ascending). */
    std::uint32_t stepBits (const juce::var& list, int steps)
    {
        std::uint32_t bits = 0;
        if (const auto* a = list.getArray())
            for (const auto& s : *a)
                if (isNumber (s) && (double) s == std::floor ((double) s) && (double) s >= 0 && (double) s < steps)
                    bits |= 1u << (int) (double) s;
        return bits;
    }

    std::optional<double> numberField (const juce::var& v, const char* key)
    {
        const auto& f = v[key];
        if (isNumber (f) && std::isfinite ((double) f))
            return (double) f;
        return std::nullopt;
    }
}

StepFx stepFxOf (const juce::var& v)
{
    StepFx fx;
    if (! v.isObject())
        return fx;
    if (const auto steps = number (v, "steps"); steps && (*steps == 16 || *steps == 32))
        fx.steps = (int) *steps;
    for (size_t i = 0; i < kStepRateNames.size(); ++i)
        if (v["rate"] == juce::var (kStepRateNames[i]))
            fx.rate = (StepRate) i;
    const auto& rows = v["rows"];
    for (size_t k = 0; k < fx.rows.size(); ++k)
    {
        const auto& r = rows[kStepSpecs[k].id];
        auto& row = fx.rows[k];
        // A StepGrid row is the list of its steps; a StepFx row an object with them.
        if (r.isArray())
        {
            row.steps = stepBits (r, fx.steps);
            continue;
        }
        if (! r.isObject())
            continue;
        if (r["on"].isBool())
            row.on = (bool) r["on"];
        if (const auto amount = number (r, "amount"))
            row.amount = *amount;
        if (const auto option = number (r, "option"); option && *option == std::floor (*option) && std::abs (*option) < 1e6)
            row.option = (int) *option;
        row.steps = stepBits (r["steps"], fx.steps);
    }
    return normalized (fx);
}

juce::var toVar (const StepFx& fx)
{
    auto* rows = new juce::DynamicObject();
    for (size_t k = 0; k < fx.rows.size(); ++k)
    {
        const auto& row = fx.rows[k];
        rows->setProperty (kStepSpecs[k].id, object ({ { "on", row.on }, { "steps", stepList (row, fx.steps) }, { "amount", row.amount }, { "option", row.option } }));
    }
    return object ({ { "steps", fx.steps }, { "rate", kStepRateNames[(size_t) fx.rate] }, { "rows", juce::var (rows) } });
}

juce::var gridVar (const StepFx& fx)
{
    auto* rows = new juce::DynamicObject();
    for (size_t k = 0; k < fx.rows.size(); ++k)
        rows->setProperty (kStepSpecs[k].id, stepList (fx.rows[k], fx.steps));
    return object ({ { "steps", fx.steps }, { "rate", kStepRateNames[(size_t) fx.rate] }, { "rows", juce::var (rows) } });
}

juce::var toVar (const SingleFx& fx)
{
    auto* o = new juce::DynamicObject();
    for (size_t k = 0; k < fx.size(); ++k)
        o->setProperty (kSingleSpecs[k].id, object ({ { "on", fx[k].on }, { "amount", fx[k].amount }, { "a", fx[k].a }, { "b", fx[k].b } }));
    return juce::var (o);
}

juce::var toVar (const ParamSpec& spec)
{
    switch (spec.type)
    {
        case ParamType::integer:
            return object ({ { "version", spec.version }, { "id", juce::String (spec.id) }, { "name", juce::String (spec.name) },
                             { "type", "int" }, { "min", spec.min }, { "max", spec.max }, { "default", spec.def }, { "step", spec.step } });
        case ParamType::boolean:
            return object ({ { "version", spec.version }, { "id", juce::String (spec.id) }, { "name", juce::String (spec.name) }, { "type", "bool" }, { "default", (int) spec.def } });
        case ParamType::choice:
        {
            juce::Array<juce::var> choices;
            for (const auto& c : spec.choices)
                choices.add (juce::String (c));
            return object ({ { "version", spec.version }, { "id", juce::String (spec.id) }, { "name", juce::String (spec.name) }, { "type", "choice" }, { "choices", choices }, { "default", (int) spec.def } });
        }
        case ParamType::real:
            break;
    }
    return object ({ { "version", spec.version }, { "id", juce::String (spec.id) }, { "name", juce::String (spec.name) }, { "type", "float" }, { "min", spec.min }, { "max", spec.max },
                     { "default", spec.def }, { "step", spec.step }, { "unit", unitId (spec.unit) } });
}

juce::var toVar (const EngineView& v)
{
    const auto& b = v.build;
    const auto sound = [] (SoundChoice choice, const Pad& pad) {
        return object ({ { "bank", choice.bank }, { "pad", choice.pad },
                         { "name", juce::String (pad.name) }, { "loaded", pad.loaded } });
    };
    juce::Array<juce::var> levers, pads, banks;
    for (size_t i = 0; i < b.leverOn.size(); ++i)
        levers.add (object ({ { "on", b.leverOn[i] }, { "type", b.leverType[i] } }));
    for (const auto& bank : v.banks)
    {
        juce::Array<juce::var> sounds;
        for (const auto& pad : bank.pads)
            sounds.add (object ({ { "name", juce::String (pad.name) }, { "seconds", pad.seconds },
                                  { "bpm", pad.bpm > 0 ? juce::var (pad.bpm) : juce::var() }, { "loaded", pad.loaded } }));
        banks.add (object ({ { "name", juce::String (bank.name) }, { "kind", juce::String (bank.kind) },
                             { "source", juce::String (bank.source) }, { "pads", sounds } }));
    }
    for (bool on : b.pads)
        pads.add (on);
    return object ({
        { "version", 1 },
        { "mode", b.on ? "build" : kModeIds[(size_t) v.mode] },
        { "baseMode", kModeIds[(size_t) v.mode] },
        { "build", object ({ { "on", b.on }, { "amount", b.amount }, { "length", b.length }, { "drop", b.drop },
                             { "autoPressed", b.autoPressed },
                             { "auto", object ({ { "running", v.run.running }, { "startPpq", v.run.startPpq }, { "bars", v.run.bars } }) },
                             { "rollSound", sound (b.rollSound, v.rollSound) },
                             { "hitSound", sound (b.hitSound, v.hitSound) },
                             { "levers", levers }, { "pads", pads }, { "bank", b.bank }, { "roll", b.roll },
                             { "color", b.color }, { "colorType", b.colorType }, { "volume", b.volume },
                             { "dropped", v.dropped }, { "banks", banks }, { "bankIndex", std::min (b.bank, banks.size() - 1) } }) },
        { "single", toVar (v.single) },
        { "step", toVar (v.step) },
        { "global", object ({ { "mix", v.mix }, { "output", v.output }, { "bypass", v.bypass } }) },
        { "preset", object ({ { "name", juce::String (v.preset) }, { "modified", v.presetModified } }) },
        { "internalBpm", v.internalBpm },
        { "transport", object ({ { "source", v.fromHost ? "host" : "internal" }, { "bpm", v.bpm }, { "playing", v.playing } }) },
        { "standalone", v.standalone },
    });
}

juce::var transportTick (double ppq, double bpm, bool playing, bool fromHost)
{
    return object ({ { "ppq", ppq }, { "bpm", bpm }, { "playing", playing }, { "source", fromHost ? "host" : "internal" } });
}

juce::var toVar (const spectrum::Frame& frame)
{
    const auto side = [] (const spectrum::Side& s)
    {
        juce::Array<juce::var> bands, stereo;
        for (const int b : s.bands)
            bands.add (b);
        for (const int b : s.side)
            stereo.add (b);
        return object ({ { "bands", bands }, { "side", stereo }, { "min", s.min }, { "max", s.max }, { "rms", s.rms } });
    };
    auto v = object ({ { "input", side (frame.input) }, { "output", side (frame.output) } });
    if (frame.ppq)
        v.getDynamicObject()->setProperty ("ppq", *frame.ppq);
    return v;
}

juce::var ok()
{
    return object ({ { "ok", true } });
}

juce::var failure (const std::string& error)
{
    return object ({ { "ok", false }, { "error", juce::String (error) } });
}

std::variant<Command, std::string> parseCommand (const juce::var& v)
{
    if (! v.isObject())
        return std::string ("A command is an object with a type");
    const auto type = v["type"].toString();
    if (type == "ui.ready")
        return Command { cmd::UiReady {} };
    if (type == "param.set")
    {
        const auto id = v["id"].toString().toStdString();
        const auto value = isNumber (v["value"]) ? (double) v["value"] : std::nan ("");
        const auto kept = keepParam (id, value);
        if (const auto* why = std::get_if<std::string> (&kept))
            return *why;
        return Command { cmd::ParamSet { id, std::get<double> (kept) } };
    }
    if (type == "param.gesture")
    {
        const auto id = v["id"].toString().toStdString();
        if (findParam (id) == nullptr)
            return "Unknown parameter " + id;
        if (! v["begin"].isBool())
            return std::string ("param.gesture needs begin: true or false");
        return Command { cmd::ParamGesture { id, (bool) v["begin"] } };
    }
    if (type == "step.setGrid")
    {
        if (! v["grid"].isObject())
            return std::string ("step.setGrid needs a grid");
        return Command { cmd::StepSetGrid { stepFxOf (v["grid"]) } };
    }
    if (type == "step.dice")
    {
        const auto seed = numberField (v, "seed");
        const auto density = numberField (v, "density");
        const auto group = v["group"].toString().toStdString();
        if (! seed || *seed != std::floor (*seed) || *seed < 0 || *seed > 4294967295.0 || ! density)
            return std::string ("step.dice needs a whole seed (0..2^32-1) and a density");
        if (std::find (kGroupIds.begin(), kGroupIds.end(), group) == kGroupIds.end())
            return "Unknown group " + group;
        return Command { cmd::StepDice { (std::uint32_t) *seed, std::clamp (*density, 0.0, 1.0), group } };
    }
    if (type == "preset.load")
        return Command { cmd::PresetLoad { v["name"].toString().toStdString() } };
    if (type == "transport.setPlaying")
    {
        if (! v["playing"].isBool())
            return std::string ("transport.setPlaying needs playing: true or false");
        return Command { cmd::TransportSetPlaying { (bool) v["playing"] } };
    }
    if (type == "transport.setBpm")
    {
        const auto bpm = numberField (v, "bpm");
        if (! bpm)
            return std::string ("transport.setBpm needs a bpm");
        return Command { cmd::TransportSetBpm { std::clamp (*bpm, kInternalBpmMin, kInternalBpmMax) } };
    }
    return "Unknown command " + type.toStdString();
}

} // namespace dfx::bridge
