#pragma once

namespace BotCover
{
    // One voluntary retreat. The controller owns the verified destination and
    // interrupts on higher-priority commands, a changed contact or a blocked route.
    class Plan
    {
        enum class Stage {
            Idle,
            Approach,
            Hold,
            Expose,
            Return
        };

        Stage stage     = Stage::Idle;
        int   until     = 0;
        int   settledAt = 0;
        int   peekAt    = 0;

    public:
        bool Active() const { return stage != Stage::Idle; }

        bool Holding() const { return stage == Stage::Hold || stage == Stage::Return; }

        bool Exposing() const { return stage == Stage::Expose; }

        bool CanPeek(int now) const { return stage == Stage::Hold && now >= settledAt + 350 && now < until; }

        void Peek(int now)
        {
            if (CanPeek(now)) {
                stage  = Stage::Expose;
                peekAt = now;
                until  = now + 650;
            }
        }

        bool Withdraw(int now, int damageTime, bool unsafe)
        {
            if (Exposing() && (unsafe || damageTime >= peekAt || now >= until)) {
                stage = Stage::Return;
                until = now + 500;
                return true;
            }
            return false;
        }

        // A real reload may outlast the normal pause. Never keep extending it.
        void Reload()
        {
            if (stage == Stage::Hold) {
                until = settledAt + 3500;
            }
        }

        // Health is 0..100, distance in world units, times in milliseconds.
        // Evaluate only against a recognized threat. At point-blank range the
        // normal combat controller must remain free to fire or switch weapons.
        bool Wants(int now, float health, int ammo, int capacity, float distance, bool shortRange, bool pressured) const
        {
            if (Active() || now < until || health <= 0 || distance < 128) {
                return false;
            }
            if (health <= 35 || (capacity > 0 && ammo == 0)) {
                return true;
            }
            // Negative clip counts are unknown. A near-empty clip or moderate
            // wound warrants retreat under fire, as does a poor range matchup.
            return pressured
                && (health <= 65 || (ammo > 0 && capacity > 0 && ammo <= 1 + (capacity - 1) / 5)
                    || (shortRange && distance > 800));
        }

        // A healthy shooter can duck between bursts if already at a low wall.
        bool CanDuck(int now, int lastShot, float range, int ammo) const
        {
            return !Active() && now >= until && lastShot > 0 && now - lastShot >= 100 && now - lastShot < 600
                && range >= 400 && ammo > 0;
        }

        void Begin(int now)
        {
            if (!Active() && now >= until) {
                stage = Stage::Approach;
                until = now + 1500;
            }
        }

        // Failed spatial queries also consume the cooldown.
        void Cancel(int now)
        {
            stage = Stage::Idle;
            until = now + 3000;
        }

        bool Advance(int now, bool arrived, bool interrupted)
        {
            if (!Active()) {
                return false;
            }
            if (interrupted || (!Exposing() && now >= until) || (stage != Stage::Approach && !arrived)) {
                Cancel(now);
                return false;
            }
            if (arrived && stage == Stage::Approach) {
                stage     = Stage::Hold;
                settledAt = now;
                until     = now + 1300;
            }
            return true;
        }
    };
} // namespace BotCover
