// The host parameters (shared/contract.ts § Host parameters): the APVTS layout is PARAMS, in order,
// with the ranges, defaults and choices of the table (shared/golden/params.json pins the table
// itself), and what a host shows for each value.

#include "Harness.h"
#include "../tools/host-check/Spec.h"
#include "Test.h"

using namespace dfx;

TEST_CASE ("params: the APVTS has every parameter of the table, in host order, at its default")
{
    dfxtest::Host host;
    const auto& params = host.getParameters();
    CHECK_EQ (params.size(), (int) paramSpecs().size());
    for (int i = 0; i < params.size() && i < (int) paramSpecs().size(); ++i)
    {
        const auto& spec = paramSpecs()[(size_t) i];
        auto* p = dynamic_cast<juce::RangedAudioParameter*> (params[i]);
        CHECK (p != nullptr);
        if (p == nullptr)
            continue;
        CHECK_EQ (p->getParameterID().toStdString(), spec.id);
        CHECK_EQ (p->getName (64).toStdString(), spec.name);
        CHECK_EQ (p->getVersionHint(), i < 53 ? 1 : i < 72 ? 2 : 3);
        if (spec.id.ends_with (".bank"))
            CHECK (dynamic_cast<juce::AudioParameterInt*> (p) != nullptr);
        CHECK_NEAR (p->getNormalisableRange().start, spec.min, 1e-6);
        CHECK_NEAR (p->getNormalisableRange().end, spec.max, 1e-6);
        // The 46 dB range round-trips 0 dB through a normalized float as -0.00000131.
        const double tolerance = spec.id == "sampler.volume" ? 2e-6 : 1e-6;
        CHECK_NEAR (p->convertFrom0to1 (p->getValue()), spec.def, tolerance);
        CHECK_NEAR (host.state.apvts.getRawParameterValue (spec.id)->load(), spec.def, tolerance);
    }
}

TEST_CASE ("params: 77 parameters, 4 global, 32 SINGLE, 17 STEP and 24 BUILD UPS; every id is unique")
{
    const auto& specs = paramSpecs();
    CHECK_EQ (specs.size(), (size_t) 77);
    std::set<std::string> ids;
    int single = 0, step = 0;
    for (const auto& s : specs)
    {
        ids.insert (s.id);
        single += ! s.id.starts_with ("build.") && ! s.id.starts_with ("sampler.") && findParam (s.id) != nullptr && s.id.find ('.') != std::string::npos && s.id.rfind ("step.", 0) != 0;
        step += s.id.rfind ("step.", 0) == 0;
    }
    CHECK_EQ (ids.size(), specs.size());
    CHECK_EQ (single, 32);
    CHECK_EQ (step, 17);
}

TEST_CASE ("params: DELAY, added after the first release, comes after STEP, so every parameter of 1.0 keeps its place")
{
    // 1.0's host order: the globals, the SINGLE kinds PITCH to VERB, then the STEP rows.
    const auto& specs = paramSpecs();
    CHECK (specs.size() >= 53);
    if (specs.size() < 53)
        return;
    CHECK_EQ (specs[3].id, std::string ("bypass"));
    CHECK_EQ (specs[4].id, std::string ("pitch.on"));
    CHECK_EQ (specs[27].id, std::string ("pan.b"));
    CHECK_EQ (specs[28].id, std::string ("verb.on"));
    CHECK_EQ (specs[31].id, std::string ("verb.b"));
    CHECK_EQ (specs[32].id, std::string ("step.repeat.on"));
    CHECK_EQ (specs[48].id, std::string ("step.verb.amount"));
    const std::vector<std::string> appended { "delay.on", "delay.amount", "delay.a", "delay.b" };
    for (size_t i = 0; i < appended.size(); ++i)
        CHECK_EQ (specs[49 + i].id, appended[i]);
}

TEST_CASE ("params: a host shows each value with its unit, and BYPASS is the host's bypass")
{
    const auto text = [] (const char* id, double v) { return displayValue (*findParam (id), v).toStdString(); };
    CHECK_EQ (text ("pitch.amount", 3), std::string ("+3 st"));
    CHECK_EQ (text ("pitch.amount", -12), std::string ("-12 st"));
    CHECK_EQ (text ("pitch.amount", 0), std::string ("0 st"));
    CHECK_EQ (text ("pitch.a", -12.5), std::string ("-12.5 ct"));
    CHECK_EQ (text ("drive.amount", 0.42), std::string ("42 %"));
    CHECK_EQ (text ("filter.amount", -0.35), std::string ("-35"));
    CHECK_EQ (text ("filter.amount", 0), std::string ("0"));
    CHECK_EQ (text ("pan.a", 1.6), std::string ("1.60x"));
    CHECK_EQ (text ("output", -6), std::string ("-6.0 dB"));
    CHECK_EQ (text ("mode", 1), std::string ("STEP FX"));
    CHECK_EQ (text ("step.echo.option", 2), std::string ("3/16"));
    CHECK_EQ (text ("bypass", 1), std::string ("ON"));
}

TEST_CASE ("params: DELAY's TIME reads as its note in the host, 1/16 to 1/2, the dotted 8th by default")
{
    const auto* time = findParam ("delay.a");
    CHECK (time != nullptr);
    if (time == nullptr)
        return;
    std::vector<std::string> notes;
    for (int i = 0; i <= 6; ++i)
        notes.push_back (displayValue (*time, i).toStdString());
    CHECK (notes == std::vector<std::string> ({ "1/16", "1/8T", "1/8", "3/16", "1/4", "3/8", "1/2" }));
    CHECK_EQ (displayValue (*time, time->def).toStdString(), std::string ("3/16"));
    CHECK_EQ (time->step, 1.0);
}

TEST_CASE ("params: each move from the host fixture survives a normalized round trip including integer BANK")
{
    dfxtest::Host host;
    const auto golden = juce::File (DICEFX_SOURCE_DIR).getSiblingFile ("shared").getChildFile ("golden/params.json");
    const auto specs = dfxhost::readGolden (golden);
    CHECK_EQ (specs.size(), paramSpecs().size());
    for (const auto& spec : specs)
    {
        auto* p = host.state.apvts.getParameter (spec.id);
        CHECK (p != nullptr);
        if (! p) continue;
        const double move = spec.otherThanDefault();
        CHECK_NEAR (p->convertTo0to1 (p->convertFrom0to1 ((float) move)), move, 1e-6);
    }
}
