#include "Params.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace dfx
{

namespace
{
    constexpr KnobSpec kMix { "MIX", 0, 1, 1, Unit::percent, 0 };
}

const std::array<SingleSpec, kSingleKinds> kSingleSpecs { {
    { "pitch", "PITCH", { "PITCH", -12, 12, 0, Unit::semitones, 1 }, { "FINE", -50, 50, 0, Unit::cents, 0 }, kMix },
    { "drive", "DRIVE", { "DRIVE", 0, 1, 0, Unit::percent, 0 }, { "TONE", -1, 1, 0, Unit::bipolar, 0 }, kMix },
    { "crush", "CRUSH", { "CRUSH", 0, 1, 0, Unit::percent, 0 }, { "RATE", 0, 1, 0.5, Unit::percent, 0 }, kMix },
    { "filter", "FILTER", { "FILTER", -1, 1, 0, Unit::bipolar, 0 }, { "RESO", 0, 1, 0, Unit::percent, 0 }, { "MOTION", 0, 1, 0, Unit::percent, 0 } },
    { "punch", "PUNCH", { "PUNCH", -1, 1, 0, Unit::bipolar, 0 }, { "SPEED", 0, 1, 0.5, Unit::percent, 0 }, { "SUSTAIN", -1, 1, 0, Unit::bipolar, 0 } },
    { "pan", "PAN", { "PAN", -1, 1, 0, Unit::bipolar, 0 }, { "WIDTH", 0, 2, 1, Unit::times, 0 }, { "AUTO", 0, 1, 0, Unit::percent, 0 } },
    { "delay", "DELAY", { "DELAY", 0, 1, 0, Unit::percent, 0 }, { "TIME", 0, (double) kDelayTimes.size() - 1, 3, Unit::note, 1 }, { "FEEDBACK", 0, 1, 0.4, Unit::percent, 0 } },
    { "verb", "VERB", { "VERB", 0, 1, 0, Unit::percent, 0 }, { "SIZE", 0, 1, 0.72, Unit::percent, 0 }, { "DAMP", 0, 1, 0.45, Unit::percent, 0 } },
} };

const char* unitId (Unit unit)
{
    switch (unit)
    {
        case Unit::percent:   return "%";
        case Unit::bipolar:   return "bipolar";
        case Unit::semitones: return "st";
        case Unit::cents:     return "ct";
        case Unit::db:        return "dB";
        case Unit::times:     return "x";
        case Unit::note:      return "note";
    }
    return "%";
}

SingleFx defaultSingle()
{
    SingleFx fx;
    for (size_t k = 0; k < fx.size(); ++k)
        fx[k] = { true, kSingleSpecs[k].amount.def, kSingleSpecs[k].a.def, kSingleSpecs[k].b.def };
    return fx;
}

std::string singleId (SingleKind kind, const char* slot)
{
    return std::string (kSingleSpecs[(size_t) kind].id) + "." + slot;
}

std::string stepId (StepKind kind, const char* field)
{
    return std::string ("step.") + kStepSpecs[(size_t) kind].id + "." + field;
}

namespace
{
    /** STEP_FX_SPECS' labels, which the C++ StepSpec does not carry: the host names need them. */
    struct StepLabels
    {
        const char* label;
        const char* amount;
        const char* option;
        std::vector<std::string> options;
    };
    const std::array<StepLabels, kStepKinds>& stepLabels()
    {
        static const std::array<StepLabels, kStepKinds> labels { {
            { "REPEAT", nullptr, "SLICE", { "1/16", "1/32", "1/64" } },
            { "REVERSE", nullptr, nullptr, {} },
            { "TAPE", nullptr, "MODE", { "STOP", "START" } },
            { "GATE", "DEPTH", nullptr, {} },
            { "FILTER", "AMOUNT", "TYPE", { "LP", "HP" } },
            { "CRUSH", "AMOUNT", nullptr, {} },
            { "ECHO", "FEEDBACK", "TIME", { "1/16", "1/8", "3/16" } },
            { "VERB", "SEND", nullptr, {} },
        } };
        return labels;
    }

    ParamSpec knob (std::string id, std::string name, const KnobSpec& k)
    {
        ParamSpec p;
        p.id = std::move (id);
        p.name = std::move (name);
        p.type = ParamType::real;
        p.min = k.min;
        p.max = k.max;
        p.def = k.def;
        p.step = k.step;
        p.unit = k.unit;
        return p;
    }

    ParamSpec boolean (std::string id, std::string name, bool def)
    {
        ParamSpec p;
        p.id = std::move (id);
        p.name = std::move (name);
        p.type = ParamType::boolean;
        p.max = 1;
        p.def = def ? 1 : 0;
        return p;
    }

    ParamSpec choice (std::string id, std::string name, std::vector<std::string> choices, int def)
    {
        ParamSpec p;
        p.id = std::move (id);
        p.name = std::move (name);
        p.type = ParamType::choice;
        p.max = (double) choices.size() - 1;
        p.def = def;
        p.choices = std::move (choices);
        return p;
    }

    /** A SINGLE kind's on, amount, a and b. */
    void addSingle (std::vector<ParamSpec>& out, SingleKind kind)
    {
        const auto& s = kSingleSpecs[(size_t) kind];
        const std::string label = s.label;
        out.push_back (boolean (singleId (kind, "on"), label + " ON", true));
        out.push_back (knob (singleId (kind, "amount"), label, s.amount));
        out.push_back (knob (singleId (kind, "a"), label + " " + s.a.label, s.a));
        out.push_back (knob (singleId (kind, "b"), label + " " + s.b.label, s.b));
    }

    bool afterStep (SingleKind kind)
    {
        return std::find (kSingleKindsAfterStep.begin(), kSingleKindsAfterStep.end(), kind) != kSingleKindsAfterStep.end();
    }

    std::vector<ParamSpec> buildParams()
    {
        std::vector<ParamSpec> out;
        out.push_back (choice ("mode", "MODE", { "SINGLE", "STEP FX" }, 0));
        out.push_back (knob ("mix", "MIX", { "MIX", 0, 1, 1, Unit::percent, 0 }));
        out.push_back (knob ("output", "OUTPUT", { "OUTPUT", kOutputMinDb, kOutputMaxDb, 0, Unit::db, 0 }));
        out.push_back (boolean ("bypass", "BYPASS", false));
        for (size_t k = 0; k < kSingleSpecs.size(); ++k)
            if (! afterStep ((SingleKind) k))
                addSingle (out, (SingleKind) k);
        for (size_t k = 0; k < kStepSpecs.size(); ++k)
        {
            const auto& spec = kStepSpecs[k];
            const auto& labels = stepLabels()[k];
            const auto kind = (StepKind) k;
            const std::string label = std::string ("STEP ") + labels.label;
            out.push_back (boolean (stepId (kind, "on"), label + " ON", true));
            if (spec.hasAmount)
                out.push_back (knob (stepId (kind, "amount"), label + " " + labels.amount, { labels.amount, 0, 1, spec.amount, Unit::percent, 0 }));
            if (spec.options > 0)
                out.push_back (choice (stepId (kind, "option"), label + " " + labels.option, labels.options, spec.option));
        }
        for (const auto kind : kSingleKindsAfterStep)
            addSingle (out, kind);

        const auto first = out.size();
        out.push_back (boolean ("build.on", "BUILD UPS", false));
        out.push_back (knob ("build.amount", "BUILD", { "", 0, 1, 0, Unit::percent, 0 }));
        out.push_back (choice ("build.length", "BUILD LENGTH", { "4", "8", "16", "32" }, 1));
        out.push_back (boolean ("build.drop", "DROP", false));
        for (const std::string i : { "1", "2", "3" })
            out.push_back (boolean ("build.lever" + i + ".on", "LEVER " + i, false));
        for (int i = 1; i <= 3; ++i)
            out.push_back (choice ("build.lever" + std::to_string (i) + ".type", "LEVER " + std::to_string (i) + " TYPE",
                                   { "NOISE UP", "FILTER UP", "SPIRAL UP", "REVERB UP", "ROLL UP", "PITCH UP" }, i - 1));
        auto bank = knob ("sampler.bank", "BANK", { "", 0, 63, 0, Unit::percent, 1 });
        bank.type = ParamType::integer;
        out.push_back (bank);
        for (int i = 0; i < 4; ++i)
            out.push_back (boolean (std::string ("sampler.pad.") + (char) ('a' + i), std::string ("PAD ") + (char) ('A' + i), false));
        out.push_back (choice ("sampler.roll", "SAMPLE ROLL", { "OFF", "1/8", "1/4", "1/2", "1", "2", "1/6", "1/3", "2/3", "3/4", "4" }, 0));
        out.push_back (knob ("sampler.color", "COLOR FX", { "", -1, 1, 0, Unit::bipolar, 0 }));
        out.push_back (choice ("sampler.colorType", "COLOR FX TYPE", { "FILTER", "PITCH", "DECAY", "SWING", "ECHO", "SPACE" }, 0));
        out.push_back (knob ("sampler.volume", "SAMPLER VOLUME", { "", -40, 6, 0, Unit::db, 0 }));
        for (size_t i = first; i < out.size(); ++i)
            out[i].version = 2;
        const auto automatic = out.size();
        out.push_back (boolean ("build.auto", "START BUILD", false));
        bank.id = "build.roll.bank";
        bank.name = "ROLL BANK";
        out.push_back (bank);
        out.push_back (choice ("build.roll.pad", "ROLL SOUND", { "A", "B", "C", "D" }, 0));
        bank.id = "build.hit.bank";
        bank.name = "HIT BANK";
        out.push_back (bank);
        out.push_back (choice ("build.hit.pad", "DROP HIT", { "A", "B", "C", "D" }, 3));
        for (size_t i = automatic; i < out.size(); ++i)
            out[i].version = 3;
        return out;
    }
}

const std::vector<ParamSpec>& paramSpecs()
{
    static const std::vector<ParamSpec> specs = buildParams();
    return specs;
}

const ParamSpec* findParam (std::string_view id)
{
    static const std::map<std::string, size_t, std::less<>> index = []
    {
        std::map<std::string, size_t, std::less<>> m;
        for (size_t i = 0; i < paramSpecs().size(); ++i)
            m.emplace (paramSpecs()[i].id, i);
        return m;
    }();
    const auto it = index.find (id);
    return it == index.end() ? nullptr : &paramSpecs()[it->second];
}

double paramValue (const ParamSpec& spec, double value)
{
    switch (spec.type)
    {
        case ParamType::boolean:
            return value >= 0.5 ? 1.0 : 0.0;
        case ParamType::integer:
        case ParamType::choice:
            return std::clamp (std::floor (value + 0.5), 0.0, spec.max);
        case ParamType::real:
        {
            const double clamped = std::clamp (value, spec.min, spec.max);
            if (spec.step <= 0)
                return clamped;
            return std::clamp (spec.min + std::floor ((clamped - spec.min) / spec.step + 0.5) * spec.step, spec.min, spec.max);
        }
    }
    return value;
}

std::variant<double, std::string> keepParam (std::string_view id, double value)
{
    const auto* spec = findParam (id);
    if (spec == nullptr)
        return "Unknown parameter " + std::string (id);
    if (! std::isfinite (value))
        return std::string ("param.set needs a finite value");
    return paramValue (*spec, value);
}

juce::String displayValue (const ParamSpec& spec, double value)
{
    if (spec.type == ParamType::integer)
        return juce::String (juce::roundToInt (value));
    if (spec.type == ParamType::boolean)
        return value >= 0.5 ? "ON" : "OFF";
    if (spec.type == ParamType::choice)
        return juce::String (spec.choices[(size_t) std::clamp ((int) std::floor (value + 0.5), 0, (int) spec.choices.size() - 1)]);
    const auto signedText = [] (double v, int decimals)
    {
        const auto text = juce::String (std::abs (v), decimals);
        return (v > 0 ? "+" : v < 0 && text != juce::String (0.0, decimals) ? "-" : "") + text;
    };
    switch (spec.unit)
    {
        case Unit::percent:   return juce::String (juce::roundToInt (value * 100)) + " %";
        case Unit::bipolar:   return signedText (std::round (value * 100), 0);
        case Unit::semitones: return signedText (value, 0) + " st";
        case Unit::cents:     return signedText (value, 1) + " ct";
        case Unit::db:        return signedText (value, 1) + " dB";
        case Unit::times:     return juce::String (value, 2) + "x";
        case Unit::note:      return kDelayTimes[(size_t) std::clamp ((int) std::floor (value + 0.5), 0, (int) kDelayTimes.size() - 1)].label;
    }
    return juce::String (value);
}

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    for (const auto& spec : paramSpecs())
    {
        const juce::ParameterID id { spec.id, spec.version };
        switch (spec.type)
        {
            case ParamType::integer:
                layout.add (std::make_unique<juce::AudioParameterInt> (id, spec.name, (int) spec.min, (int) spec.max, (int) spec.def));
                break;
            case ParamType::boolean:
                layout.add (std::make_unique<juce::AudioParameterBool> (id, spec.name, spec.def >= 0.5));
                break;
            case ParamType::choice:
            {
                juce::StringArray choices;
                for (const auto& c : spec.choices)
                    choices.add (c);
                layout.add (std::make_unique<juce::AudioParameterChoice> (id, spec.name, choices, (int) spec.def));
                break;
            }
            case ParamType::real:
            {
                const juce::NormalisableRange<float> range ((float) spec.min, (float) spec.max, (float) spec.step);
                // The text carries its unit, so the parameter has no label a host would add twice.
                const auto attributes = juce::AudioParameterFloatAttributes()
                                            .withStringFromValueFunction ([spec] (float v, int) { return displayValue (spec, v); });
                layout.add (std::make_unique<juce::AudioParameterFloat> (id, spec.name, range, (float) spec.def, attributes));
                break;
            }
        }
    }
    return layout;
}

} // namespace dfx
