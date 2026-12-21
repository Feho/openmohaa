#pragma once

namespace BotSupport
{
    // Do not stop in an ally's firing lane or immediately beside them.
    constexpr bool CanHold(float forward, float lateral, float height)
    {
        return height >= -128 && height <= 128 && forward * forward + lateral * lateral >= 96 * 96
            && (forward < 0 || lateral < -80 || lateral > 80);
    }

    struct Watch {
        int  ally      = -1;
        int  ready     = 0;
        int  until     = 0;
        int  next      = 0;
        bool advancing = false;
        bool wounded   = false;

        bool Claimed(int now, int slot) const { return slot == ally && now < until; }

        bool Offer(int now, int slot, bool moving, bool hurt, bool walking, bool taken, int delay)
        {
            if (now < next || taken || (walking && !moving && !hurt)) {
                return false;
            }
            ally      = slot;
            advancing = moving;
            wounded   = hurt;
            ready     = now + delay;
            until     = ready + (moving || hurt ? 1200 : 750);
            // Give another listener a turn on the next burst.
            next = until + 4000;
            return true;
        }

        bool Advance(int now, bool eligible)
        {
            if (now >= until || !eligible) {
                ally = -1;
                return false;
            }
            return ally >= 0 && now >= ready;
        }
    };
} // namespace BotSupport
