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

enum class BotThrow : uint8_t {
    None,
    Primary,
    Secondary
};

// What happened during a take, beyond the marks of its samples
enum class BotTakeEventKind : uint8_t {
    Weapon, // The first shot, or a shot with another weapon than the previous one
    Kill,   // The player killed an enemy, who was at x, y, z
    Reload  // The player started to reload
};

struct BotTakeEvent {
    BotTakeEventKind kind = BotTakeEventKind::Weapon;
    int              time = 0; // Milliseconds since the first sample
    std::string      weapon;   // The weapon in hand
    float            x = 0, y = 0, z = 0;
};

struct BotSampleFields {
    BotThrow          grenade     = BotThrow::None; // Trigger press confirmed by a projectile launch
    int               time        = 0;              // Milliseconds since the first sample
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
    constexpr size_t MaxEvents   = 256;

    // Allow a 64-unit margin and up to 2000 world units per second.
    constexpr float MaxStep(int elapsedMs)
    {
        return 64.f + 2.f * elapsedMs;
    }

    // Only confirmed throws can turn an attack button into a playback action.
    struct Actions {
        bool     use     = false;
        BotThrow grenade = BotThrow::None;
    };

    struct ActionCursor {
        size_t   next = 0;
        BotThrow held = BotThrow::None;

        template<class Sample>
        Actions Advance(
            const std::vector<Sample>& samples,
            size_t                     index,
            uint32_t                   use,
            uint32_t                   primary,
            uint32_t                   secondary,
            uint32_t                   talk
        )
        {
            Actions result;
            // Keep taps across skipped samples and consume them only once when tracking stalls.
            while (next <= index) {
                const auto& sample = samples[next++];
                if (sample.buttons & talk) {
                    held = BotThrow::None;
                    continue;
                }
                result.use |= (sample.pressed & use) != 0;
                if (sample.grenade != BotThrow::None) {
                    held = result.grenade = sample.grenade;
                }
                if (!(sample.buttons & (held == BotThrow::Primary ? primary : secondary))) {
                    held = BotThrow::None;
                }
            }
            result.use |= (samples[index].buttons & (use | talk)) == use;
            if (held != BotThrow::None) {
                result.grenade = held;
            }
            return result;
        }
    };

    struct Sample : BotSampleFields {
        float x = 0, y = 0, z = 0;
    };

    struct Take {
        std::string               map, team, weapon;
        int                       interval  = 0;
        bool                      automatic = false, bot = false;
        std::vector<Sample>       samples;
        std::vector<BotTakeEvent> events; // In time order
    };

    bool        ValidMap(std::string_view map);
    bool        ValidEvent(const BotTakeEvent& event);
    std::string Encode(const Take& take);
    bool        Decode(std::string_view bytes, Take& take);
} // namespace BotRecording
