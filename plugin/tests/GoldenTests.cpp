// The golden fixtures (shared/golden/*.json): each file pins one rule that the engine and the UI
// or its mock engine both implement, as cases of an input and the output the documented rule
// gives. ui/src/golden.test.ts runs the same files against the TypeScript, so a change on one side
// fails until the other side matches. Each file runs here through the engine's own entry points:
// the bridge's parse for what crosses it, and the domain for the rest.

#include "../src/domain/Build.h"
#include "Harness.h"
#include "Test.h"

#include "../src/domain/Presets.h"
#include "../src/domain/Spectrum.h"

#include <deque>

using namespace dfx;

namespace
{
    juce::File goldenDir() { return juce::File (DICEFX_SOURCE_DIR).getChildFile ("../shared/golden"); }

    std::string show (const juce::var& v) { return juce::JSON::toString (v, true).toStdString(); }
    bool isNumber (const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

    /** Where `got` differs from `want`, one line each: numbers within `tol`, objects as unordered
        maps, JSON null as a void var. */
    void diff (const juce::var& got, const juce::var& want, double tol, const std::string& at, std::vector<std::string>& out)
    {
        const auto differs = [&] { out.push_back (at + ": got " + show (got) + ", expected " + show (want)); };
        if (want.isVoid() || want.isUndefined())
        {
            if (! (got.isVoid() || got.isUndefined()))
                differs();
        }
        else if (want.isBool())
        {
            if (! got.isBool() || (bool) got != (bool) want)
                differs();
        }
        else if (isNumber (want))
        {
            if (! isNumber (got) || ! (std::abs ((double) got - (double) want) <= tol))
                differs();
        }
        else if (want.isString())
        {
            if (! got.isString() || got.toString() != want.toString())
                differs();
        }
        else if (const auto* w = want.getArray())
        {
            const auto* g = got.getArray();
            if (g == nullptr || g->size() != w->size())
                return differs();
            for (int i = 0; i < w->size(); ++i)
                diff ((*g)[i], (*w)[i], tol, at + "[" + std::to_string (i) + "]", out);
        }
        else if (const auto* wo = want.getDynamicObject())
        {
            const auto* go = got.getDynamicObject();
            if (go == nullptr)
                return differs();
            for (const auto& p : wo->getProperties())
            {
                const auto key = p.name.toString().toStdString();
                if (! go->hasProperty (p.name))
                    out.push_back (at + "." + key + ": missing, expected " + show (p.value));
                else
                    diff (go->getProperty (p.name), p.value, tol, at + "." + key, out);
            }
            for (const auto& p : go->getProperties())
                if (! wo->hasProperty (p.name))
                    out.push_back (at + "." + p.name.toString().toStdString() + ": got " + show (p.value) + ", not expected");
        }
        else
            differs();
    }

    using Runner = std::function<juce::var (const juce::var& input)>;

    std::vector<std::string>& known()
    {
        static std::vector<std::string> files;
        return files;
    }

    void runFile (const std::string& file, const Runner& runner)
    {
        const auto golden = juce::JSON::parse (goldenDir().getChildFile (file + ".json"));
        const auto* cases = golden["cases"].getArray();
        if (cases == nullptr || cases->isEmpty())
            return dfxtest::fail (__FILE__, __LINE__, file + ".json: no cases");
        const double tol = isNumber (golden["tolerance"]) ? (double) golden["tolerance"] : 1e-9;
        for (const auto& c : *cases)
        {
            juce::var got;
            try
            {
                got = runner (c["input"]);
            }
            catch (const std::exception& e)
            {
                got = "threw: " + juce::String (e.what());
            }
            std::vector<std::string> out;
            diff (got, c["expected"], tol, "$", out);
            for (const auto& d : out)
                dfxtest::fail (__FILE__, __LINE__, file + ": " + c["name"].toString().toStdString() + ": " + d);
        }
    }

    /** Registers "golden: <file>", the cases of shared/golden/<file>.json run through `runner`. */
    bool golden (const char* file, Runner runner)
    {
        static std::deque<std::string> names;
        known().push_back (file);
        names.push_back (std::string ("golden: ") + file);
        return dfxtest::registerCase (names.back().c_str(), [name = std::string (file), runner] { runFile (name, runner); });
    }

    juce::var object (std::initializer_list<std::pair<const char*, juce::var>> fields)
    {
        auto* o = new juce::DynamicObject();
        for (const auto& [k, v] : fields)
            o->setProperty (k, v);
        return juce::var (o);
    }

    /** A StepFx as the engine keeps what it is sent, then as EngineState.step carries it. */
    juce::var sentStepFx (const juce::var& fx) { return bridge::toVar (bridge::stepFxOf (fx)); }

    const bool macro = golden ("build-macro", [] (const juce::var& in) {
        const auto m = buildMacro ((double) in);
        return object ({ { "filter", m.filter }, { "noise", m.noise }, { "rate", m.rate },
                         { "rollDb", m.rollDb }, { "verb", m.verb }, { "pitch", m.pitch } });
    });

    const bool params = golden ("params", [] (const juce::var&) {
        juce::Array<juce::var> list;
        for (const auto& spec : paramSpecs())
            list.add (bridge::toVar (spec));
        return juce::var (list);
    });

    /** param.set through the bridge's own parse, which keeps what paramValue keeps. */
    const bool paramSet = golden ("param-set", [] (const juce::var& in) {
        const auto parsed = bridge::parseCommand (object ({ { "type", "param.set" }, { "id", in["id"] }, { "value", in["value"] } }));
        if (const auto* why = std::get_if<std::string> (&parsed))
            return juce::var ("rejected: " + juce::String (*why));
        return juce::var (std::get<cmd::ParamSet> (std::get<Command> (parsed)).value);
    });

    const bool presets = golden ("presets", [] (const juce::var& in) {
        const auto* preset = findPreset (in["name"].toString().toStdString());
        if (preset == nullptr)
            return juce::var ("rejected: Unknown preset " + in["name"].toString());
        return bridge::toVar (preset->single);
    });

    const bool spectrumBands = golden ("spectrum-bands", [] (const juce::var&) {
        juce::Array<juce::var> list;
        for (const double e : spectrum::bandEdges())
            list.add (e);
        return juce::var (list);
    });

    const bool spectrumDb = golden ("spectrum-db", [] (const juce::var& in) { return juce::var (spectrum::db ((double) in)); });

    const bool levelDbFile = golden ("level-db", [] (const juce::var& in) { return juce::var (levelDb ((double) in)); });

    const bool mulberry = golden ("mulberry32", [] (const juce::var& in) {
        Mulberry32 rng ((std::uint32_t) (juce::int64) in["seed"]);
        juce::Array<juce::var> words;
        for (int i = 0; i < (int) in["count"]; ++i)
            words.add (rng.next() * 4294967296.0);
        return juce::var (words);
    });

    const bool stepFxNormalize = golden ("step-fx-normalize", [] (const juce::var& in) { return sentStepFx (in); });

    const bool stepAtFile = golden ("step-at", [] (const juce::var& in) { return juce::var (stepAt (bridge::stepFxOf (in), (double) in["ppq"])); });

    const bool stepFxDice = golden ("step-fx-dice", [] (const juce::var& in) {
        const auto base = bridge::stepFxOf (in["base"]);
        return bridge::toVar (diceStepFx ((std::uint32_t) (juce::int64) in["seed"], (double) in["density"], base, in["group"].toString().toStdString()));
    });
}

TEST_CASE ("golden: every file in shared/golden has a runner here, and every runner a file")
{
    std::vector<std::string> files;
    for (const auto& f : goldenDir().findChildFiles (juce::File::findFiles, false, "*.json"))
        files.push_back (f.getFileNameWithoutExtension().toStdString());
    std::sort (files.begin(), files.end());
    auto runners = known();
    std::sort (runners.begin(), runners.end());
    CHECK (files == runners);
}
