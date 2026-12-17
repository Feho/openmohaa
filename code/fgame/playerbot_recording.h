#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

enum class BotSequenceStance {
    Stand,
    Crouch,
    Prone
};

// What a player did around a sample, for the parts of a take that do not replay well without an enemy
static constexpr int BOT_SEQ_MARK_FIRE = 1;
static constexpr int BOT_SEQ_MARK_HURT = 2;

struct BotSampleFields {
    int               time        = 0; // Milliseconds since the first sample
    float             pitch       = 0.0f;
    float             yaw         = 0.0f;
    int               forwardmove = 0; // Keys that led to this sample, so they apply to the time before it
    int               rightmove   = 0;
    int               upmove      = 0;
    bool              run         = false;
    int               lean        = 0; // -1 left, 0 none, 1 right
    BotSequenceStance stance      = BotSequenceStance::Stand;
    bool              onGround    = true;
    int               marks       = 0; // BOT_SEQ_MARK_*, since the previous sample

    uint32_t buttons = 0, pressed = 0, released = 0;
};

namespace BotRecording
{
    constexpr size_t MaxBytes    = 1024 * 1024;
    constexpr size_t MaxSamples  = 8192;
    constexpr int    MaxGap      = 1000;
    constexpr int    MaxDuration = 60000;

    // Allow a 64-unit margin and up to 2000 world units per second.
    constexpr float MaxStep(int elapsedMs)
    {
        return 64.f + 2.f * elapsedMs;
    }

    struct Sample : BotSampleFields {
        float x = 0, y = 0, z = 0;
    };

    struct Take {
        std::string         map, team, weapon;
        int                 interval  = 0;
        bool                automatic = false, bot = false;
        std::vector<Sample> samples;
    };

    bool        ValidMap(std::string_view map);
    std::string Encode(const Take& take);
    bool        Decode(std::string_view bytes, Take& take);
} // namespace BotRecording
