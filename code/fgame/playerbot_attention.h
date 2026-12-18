#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace BotLearn
{
    struct Personality {
        float profile, initiative, caution, concentration;

        static Personality Build(std::string_view name, uint32_t serverSeed)
        {
            uint32_t seed = 2166136261u ^ serverSeed;
            for (unsigned char c : name) {
                seed = (seed ^ c) * 16777619u;
            }
            auto draw = [&]()
            {
                seed = 1664525u * seed + 1013904223u;
                return float(seed >> 8) / 16777216.f;
            };
            return {draw(), draw(), draw(), draw()};
        }
    };

    struct Attention {
        float stress = 0;
        int   last = -1, dividedUntil = 0;

        void Advance(int now)
        {
            if (now < last) {
                *this = {};
            }
            if (last >= 0) {
                stress = std::max(0.f, stress - (now - last) * .00012f);
            }
            last = now;
        }

        void Stimulus(int now, float strength)
        {
            Advance(now);
            stress = std::min(1.f, stress + strength);
        }

        // Called once when the existing reaction clock is sampled.
        int Hesitation(int now, bool surprise, bool competing)
        {
            Stimulus(now, (surprise ? .35f : 0.f) + (competing ? .2f : 0.f));
            if (competing) {
                dividedUntil = now + 900;
            }
            return int(100 * stress) + (surprise ? 60 : 0) + (competing ? 45 : 0);
        }

        float SpotScale(bool occupied, float concentration) const
        {
            return (occupied ? .48f + .3f * concentration : 1.f) * (1.f - .18f * stress);
        }

        int TrackingLag(int now) const { return int(45 * stress) + (now < dividedUntil ? 35 : 0); }
    };
} // namespace BotLearn
