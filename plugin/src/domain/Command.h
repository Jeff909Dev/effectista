#pragma once

// shared/contract.ts Command, as plugin/src/bridge/Contract.cpp parses it, and the EngineState the
// engine draws from (EngineView).

#include "Params.h"

#include <cstdint>
#include <string>
#include <variant>

namespace dfx
{

namespace cmd
{
    struct UiReady {};
    /** id is a known parameter and value what paramValue keeps (the parse checked both). */
    struct ParamSet { std::string id; double value; };
    struct ParamGesture { std::string id; bool begin; };
    /** Only the grid counts: steps, rate and each row's steps, normalized. */
    struct StepSetGrid { StepFx grid; };
    /** group is one of kGroupIds; density 0..1. */
    struct StepDice { std::uint32_t seed; double density; std::string group; };
    struct PresetLoad { std::string name; };
    struct TransportSetPlaying { bool playing; };
    /** Clamped to the internal clock's range. */
    struct TransportSetBpm { double bpm; };
}

using Command = std::variant<cmd::UiReady, cmd::ParamSet, cmd::ParamGesture, cmd::StepSetGrid, cmd::StepDice, cmd::PresetLoad,
                             cmd::TransportSetPlaying, cmd::TransportSetBpm>;

struct Pad
{
    std::string name;
    double seconds = 0, bpm = 0; // 0 BPM means free playback
    bool loaded = false;
};

struct Bank
{
    std::string name, kind, source;
    std::array<Pad, 4> pads;
};

struct SoundChoice
{
    int bank = 0, pad = 0;
    friend bool operator== (const SoundChoice&, const SoundChoice&) = default;
};

struct AutoRun
{
    bool running = false;
    double startPpq = 0;
    int bars = 8;
    friend bool operator== (const AutoRun&, const AutoRun&) = default;
};

struct BuildControls
{
    bool autoPressed = false;
    SoundChoice rollSound, hitSound { 0, 3 };
    bool on = false, drop = false;
    double amount = 0, color = 0, volume = 0;
    int length = 1, bank = 0, roll = 0, colorType = 0;
    std::array<bool, 3> leverOn {};
    std::array<int, 3> leverType { 0, 1, 2 };
    std::array<bool, 4> pads {};
    friend bool operator== (const BuildControls&, const BuildControls&) = default;
};

/** EngineState, the fields the bridge sends. */
struct EngineView
{
    Mode mode = Mode::single;
    SingleFx single = defaultSingle();
    StepFx step;
    BuildControls build;
    bool dropped = false;
    AutoRun run;
    std::vector<Bank> banks;
    Pad rollSound, hitSound;
    double mix = 1, output = 0;
    bool bypass = false;
    std::string preset;
    bool presetModified = false;
    double internalBpm = kInternalBpmDefault;
    bool fromHost = false;
    double bpm = kInternalBpmDefault;
    bool playing = false;
    bool standalone = false;
};

} // namespace dfx
