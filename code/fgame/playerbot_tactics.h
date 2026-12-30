#pragma once

#include <algorithm>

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

    // Estimate exposure along the approach. A modest detour is worthwhile
    // when it avoids a known firing lane. Ties retain the sampled side.
    constexpr float ApproachCost(float distance, float risk, float caution, bool shelter)
    {
        return distance + 480.f * risk * caution - (shelter ? 180.f : 0.f);
    }

    constexpr bool StageApproach(float distance, float first, float remaining, float risk, float firstRisk)
    {
        return distance >= 288 && first >= 96 && remaining >= 96 && first + remaining <= distance * 1.15f && risk >= .2f
            && firstRisk <= risk;
    }

    // One search per lost sighting. The controller supplies only remembered contact
    // geometry and the bot's own progress. No entity is retained here.
    struct Search {
        static constexpr int Lifetime = 3500;
        Action               action   = Action::None;
        int                  side = 1, until = 0, progressAt = 0;
        float                best       = 0;
        bool                 alternate  = false;
        bool                 viaCover   = false;
        float                risk       = 0;
        bool                 lowCover   = false;
        int                  pauseUntil = 0;
        int                  lastReport = 0;

        bool CanCoordinate() const
        {
            return !viaCover && (action == Action::Hold || action == Action::Pursue || action == Action::Flank);
        }

        // An ally watching the opening makes a lateral route reasonable
        // even at a window where an unsupported bot would wait.
        bool CanFlankWithSupport(float range, bool outnumbered) const
        {
            return CanCoordinate() && !outnumbered && !alternate && range >= 192 && range <= 1600;
        }

        void Hold(int now)
        {
            action = Action::Hold;
            until  = now + 1500;
        }

        void AvoidUnsupportedFlank(int now, bool outnumbered)
        {
            if (outnumbered && action == Action::Flank) {
                viaCover = lowCover = false;
                Hold(now);
            }
        }

        bool PauseAtCover(int now, bool protectedHere)
        {
            if (!viaCover || !protectedHere) {
                return false;
            }
            if (!pauseUntil) {
                pauseUntil = now + 300;
            }
            return now < pauseUntil;
        }

        void ConsiderRisk(float directRisk, float caution)
        {
            if (action == Action::Pursue && directRisk * caution >= .4f) {
                action = Action::Flank;
            }
        }

        bool Run() const { return action != Action::Hold && (action != Action::Flank || best > 192 || risk >= .16f); }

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
            viaCover = lowCover = false;
            pauseUntil          = 0;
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

    // Bursts at the place where an enemy went out of sight. Decided once per lost sighting,
    // from what the bot remembers only. All random01 values go from 0 to 1.
    struct Suppression {
        static constexpr int   Delay     = 250;  // Out of sight for that long before deciding
        static constexpr int   DecideFor = 1000; // Too late to start after that
        static constexpr int   Cooldown  = 5000;
        static constexpr float MinRange  = 300.f;
        static constexpr float MaxRange  = 2000.f;
        static constexpr float StartClip = .4f; // Fraction of the clip needed to start
        static constexpr float KeepClip  = .2f; // Fraction kept in case the enemy comes back

        int  contact = -1; // Time of the lost sighting that was decided
        int  startAt = 0, until = 0, switchAt = 0, nextAt = 0;
        int  spent  = 0; // Time taken from the search that follows
        bool firing = false;

        static float Chance(float mean, float caution, bool machineGun)
        {
            return std::clamp(mean * (.6f + .8f * caution) * (machineGun ? 1.4f : .9f), 0.f, 1.f);
        }

        bool Active() const { return until != 0; }

        bool Decided(int lostAt) const { return contact == lostAt; }

        bool ShouldDecide(int now, int lostAt) const
        {
            return !Active() && !Decided(lostAt) && now >= nextAt && now - lostAt >= Delay && now - lostAt <= DecideFor;
        }

        int Spent(int lostAt) const { return Decided(lostAt) ? spent : 0; }

        void Decide(int lostAt)
        {
            contact = lostAt;
            spent   = 0;
        }

        void Begin(int now, float random01)
        {
            startAt  = now;
            until    = now + 1200 + int(1400 * random01);
            switchAt = now;
            firing   = false;
        }

        // Whether to hold the trigger. Short bursts with pauses.
        bool Advance(int now, float random01)
        {
            if (now >= switchAt) {
                firing   = !firing;
                switchAt = now + (firing ? 250 + int(400 * random01) : 250 + int(350 * random01));
            }
            return firing;
        }

        void End(int now)
        {
            if (Active()) {
                spent  = now - startAt;
                nextAt = now + Cooldown;
            }
            until  = 0;
            firing = false;
        }
    };

    // Steps back out after the bot's own movement, not the enemy's, broke the line of sight.
    // Keeps only places where the bot itself stood while it saw the enemy.
    struct Repeek {
        enum class Stage {
            Idle,
            Wait,
            Move,
            Watch
        };

        struct Spot {
            float x = 0, y = 0, z = 0;
            int   at = -1;
        };

        static constexpr int   Attempts    = 2; // Without seeing the enemy again
        static constexpr int   Checks      = 2; // The bot can still slide behind the wall after the first one
        static constexpr int   CheckEvery  = 200;
        static constexpr int   SpotEvery   = 150;
        static constexpr int   SpotLife    = 3000;
        static constexpr int   MoveTime    = 1500;
        static constexpr int   LongestWait = 5000;
        static constexpr float MinDistance = 16.f;
        static constexpr float MaxDistance = 256.f;

        Stage stage = Stage::Idle;
        Spot  recent, previous;
        int   contact = -1; // Time of the lost sighting being checked
        int   checkAt = 0, checks = 0, attempts = 0;
        int   startedAt = 0, until = 0;
        int   resumeAt = -1; // The ordinary search counts its time from here
        bool  ducked = false, reloadRequested = false;

        bool Active() const { return stage != Stage::Idle; }

        void Seen()
        {
            stage    = Stage::Idle;
            attempts = 0;
            resumeAt = -1;
        }

        void Stand(int now, float x, float y, float z)
        {
            if (recent.at < 0 || now - recent.at >= SpotEvery) {
                previous = recent;
                recent   = {x, y, z, now};
            }
        }

        static bool Usable(const Spot& spot, int lostAt) { return spot.at >= 0 && lostAt - spot.at <= SpotLife; }

        bool ShouldCheck(int now, int lostAt)
        {
            if (contact != lostAt) {
                contact = lostAt;
                checkAt = now;
                checks  = 0;
            }
            return !Active() && attempts < Attempts && checks < Checks && now >= checkAt && Usable(recent, lostAt);
        }

        void Checked(int now)
        {
            ++checks;
            checkAt = now + CheckEvery;
        }

        // A wounded bot, or one with a nearly empty clip, stays hidden longer.
        static int Pause(float caution, bool weak, float random01)
        {
            return 300 + int(700 * caution * (.5f + .5f * random01)) + (weak ? 1000 + int(500 * random01) : 0);
        }

        void Begin(int now, int pause, bool low)
        {
            stage     = Stage::Wait;
            startedAt = now;
            until     = now + pause;
            ducked    = low;
            ++attempts;
            reloadRequested = false;
        }

        // Returns whether to go now. A reload may outlast the pause.
        bool Leave(int now, bool reloading)
        {
            if (stage != Stage::Wait || now < until || (reloading && now - startedAt < LongestWait)) {
                return false;
            }
            stage = Stage::Move;
            until = now + MoveTime;
            return true;
        }

        // Returns false once the attempt is over.
        bool Advance(int now, bool arrived, bool stopped, float random01)
        {
            if (stage == Stage::Move) {
                if (arrived) {
                    stage = Stage::Watch;
                    until = now + 1000 + int(500 * random01);
                } else if (stopped || now >= until) {
                    return false;
                }
            }
            return stage != Stage::Watch || now < until;
        }

        void End(int now, bool hurt)
        {
            stage    = Stage::Idle;
            resumeAt = now;
            checks   = 0;
            checkAt  = now + 1000;
            if (hurt) {
                attempts = Attempts;
            }
        }

        int SearchFrom(int lostAt) const { return resumeAt > lostAt ? resumeAt : lostAt; }
    };

    // Quiet approaches to nearby sounds stay at walking speed through the
    // final stretch even if the initial walk timer expires on a detour.
    inline bool RunToSound(bool walking, bool expired, float distance)
    {
        return !walking || (expired && distance > 320);
    }
} // namespace BotTactics
