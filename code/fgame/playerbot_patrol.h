#pragma once

#include <algorithm>

namespace BotPatrol
{
    enum class Choice {
        Take,
        Tactical,
        Autonomous
    };

    // Try pathfinding only on the take branch. If it fails, reuse that branch's
    // uniform draw to split its share proportionally between the other options.
    template<typename Start>
    Choice Choose(float roll, float take, float tactical, Start start)
    {
        take     = std::clamp(take, 0.f, 1.f);
        tactical = std::clamp(tactical, 0.f, 1.f - take);
        if (roll < take) {
            if (start()) {
                return Choice::Take;
            }
            return roll * (1.f - take) < tactical * take ? Choice::Tactical : Choice::Autonomous;
        }
        return roll < take + tactical ? Choice::Tactical : Choice::Autonomous;
    }
} // namespace BotPatrol
