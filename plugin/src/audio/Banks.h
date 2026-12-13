#pragma once

#include "../domain/Command.h"
#include <mutex>

namespace dfx
{
struct Sample
{
    std::vector<std::array<float, 2>> frames;
    double bpm = 0;
};

struct Sounds
{
    int index = -1, pad = -1; // -1 decodes the whole bank
    std::array<Sample, 4> pads;
};

struct ParamAtomics;

/** A single audio reader pins its bank across chunks, including the delay between
    a host edit and its arrival on the delayed timeline. Only the message timer
    reclaims retired banks. The worker never waits for the audio thread. */
class Banks final : private juce::Thread, private juce::Timer
{
public:
    explicit Banks (const juce::File& file);
    ~Banks() override;
    void prepare (double sampleRate, const ParamAtomics&);
    void describeView (EngineView&) const;
    int clamp (int index) const { return std::min (index, (int) paths.size() + 1); }
    struct Selection
    {
        const Sounds* bank;
        const Sample *roll, *hit;
    };
    Selection acquire (const BuildControls&);
    std::atomic<std::uint64_t> changes { 0 };

private:
    void run() override;
    void timerCallback() override;
    void synthesize();

    std::vector<std::array<juce::File, 4>> paths;
    std::vector<Bank> catalog;
    std::array<Sounds, 2> factory;
    double rate = 0;
    struct Slot
    {
        const std::atomic<float> *bank {}, *pad {};
        SoundChoice last { -1, -1 };
        std::unique_ptr<Sounds> current;
        std::vector<std::unique_ptr<Sounds>> retired;
        std::atomic<const Sounds*> published {}, pinned {};
        static_assert (decltype (published)::is_always_lock_free);
    };
    Slot browse, roll, hit;
    const Sounds* acquire (Slot&, SoundChoice);
    mutable std::mutex ownership;
};
} // namespace dfx
