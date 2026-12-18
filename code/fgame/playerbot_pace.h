#pragma once

#include "playerbot_combat_record.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    enum class Pace {
        Generic,
        Walk,
        Run
    };

    inline Pace ObservedPace(const BotCapture::State& s)
    {
        if (!s.grounded || s.stance || s.up || s.lean || s.reloading || (s.buttons & 3) || (!s.forward && !s.right)
            || !(s.expectedSpeed > 0) || !std::isfinite(s.expectedSpeed)) {
            return Pace::Generic;
        }
        const float ratio = std::hypot(s.velocity.x, s.velocity.y) / s.expectedSpeed;
        return ratio >= .8f && ratio <= 1.2f ? (s.buttons & 4 ? Pace::Run : Pace::Walk) : Pace::Generic;
    }

    struct PaceStats {
        float    walk = 0, run = 0, recentWalk = 0, recentRun = 0;
        uint32_t sessions = 0;

        float Confidence() const
        {
            float n = walk + run;
            return n / (n + 30) * std::min(1.f, sessions / 3.f);
        }

        float WalkShare() const
        {
            float n = walk + run, recent = recentWalk + recentRun;
            if (!n) {
                return 0;
            }
            float mix = std::min(.25f, recent / n);
            return (1 - mix) * walk / n + (recent ? mix * recentWalk / recent : 0);
        }
    };

    struct PaceChoice {
        int  until         = 0;
        bool investigating = false;
        Pace value         = Pace::Generic;

        bool Due(int now, bool sound) const { return now >= until || sound != investigating; }

        void Choose(int now, bool sound, const PaceStats& stats, float caution, float gate, float draw)
        {
            investigating = sound;
            until         = now + 2400;
            float p       = stats.WalkShare();
            p += (caution - .5f) * p * (1 - p);
            value = gate >= stats.Confidence() ? Pace::Generic : draw < p ? Pace::Walk : Pace::Run;
        }
    };
} // namespace BotLearn
