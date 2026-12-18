#pragma once

namespace BotTactics
{
    enum class Action {
        None,
        Hold,
        Pursue,
        Flank,
        Relocate,
        Feint,
        Leave
    };

    // One search per lost sighting. The controller supplies only remembered contact
    // geometry and the bot's own progress. No entity is retained here.
    struct Search {
        static constexpr int Lifetime = 3500;
        Action               action   = Action::None;
        int                  side = 1, until = 0, progressAt = 0;
        float                best      = 0;
        bool                 alternate = false;

        void Begin(int now, float range, bool window, bool pressured, int roll)
        {
            side = roll % 2 ? -1 : 1;
            if (pressured) {
                action = Action::Relocate;
            } else if (window || range > 1000 || range < 96) {
                action = Action::Hold;
                until  = now + (window ? 1400 : 800);
            } else if (range < 500 && roll < 2) {
                action = Action::Feint;
                until  = now + 500;
            } else {
                action = roll < 6 ? Action::Pursue : Action::Flank;
            }
        }

        void Issued(int now, float distance)
        {
            progressAt = now;
            best       = distance;
        }

        void Blocked()
        {
            if (alternate || action == Action::Feint) {
                action = Action::Leave;
                return;
            }
            alternate = true;
            side      = -side;
            if (action == Action::Pursue) {
                action = Action::Flank;
            }
        }

        void Advance(int now, int age, float distance, bool moving)
        {
            if (age >= Lifetime) {
                action = Action::Leave;
            } else if (action == Action::Hold) {
                if (now >= until) {
                    action = Action::Leave;
                }
            } else if (distance <= 48 || (action == Action::Feint && now >= until)) {
                action = Action::Hold;
                until  = now + 650;
            } else if (!moving || now - progressAt >= 900) {
                Blocked();
            } else if (distance <= best - 24) {
                Issued(now, distance);
            }
        }
    };

    // Quiet approaches to nearby sounds stay at walking speed through the
    // final stretch even if the initial walk timer expires on a detour.
    inline bool RunToSound(bool walking, bool expired, float distance)
    {
        return !walking || (expired && distance > 320);
    }
} // namespace BotTactics
