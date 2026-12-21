#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace BotBeliefs
{
    struct Point {
        float x, y, z;
    };

    // Owned by one bot. Only its own injuries and recognized sightings enter here.
    class MatchMemory
    {
        static constexpr float injuryWeight = .12f;
        static constexpr float deathWeight  = .45f;

        struct Crossing {
            Point spot {};
            int   time     = 0;
            float weight   = 0;
            float bearingX = 0, bearingY = 0;
        };

        struct Habit {
            Point spot {};
            int   slot     = -1;
            int   lastSeen = 0;
            int   previous = 0;
            bool  repeated = false;
        };

        std::array<Crossing, 12> crossings {};
        std::array<Habit, 16>    habits {};
        bool                     ended = false;

        static float DistanceSquared(Point a, Point b)
        {
            float x = a.x - b.x, y = a.y - b.y;
            return x * x + y * y;
        }

    public:
        void EndMatch()
        {
            *this = {};
            ended = true;
        }

        void Forget(int slot, bool changedSides = false)
        {
            if (changedSides) {
                habits = {};
                return;
            }
            for (auto& h : habits) {
                if (h.slot == slot) {
                    h = {};
                }
            }
        }

        void Hurt(Point p, int now, bool fatal, Point incoming = {})
        {
            if (ended) {
                return;
            }
            Crossing injury {p, now, fatal ? deathWeight : injuryWeight};
            // Damage carries the direction of travel. Discard magnitude and
            // elevation, neither gives the range or position of the shooter.
            float length = std::hypot(incoming.x, incoming.y);
            if (std::isfinite(length) && length > .001f) {
                injury.bearingX = -incoming.x / length;
                injury.bearingY = -incoming.y / length;
            }
            Crossing *oldest = &crossings.front();
            for (auto& c : crossings) {
                if (c.weight && std::fabs(c.spot.z - p.z) < 80 && DistanceSquared(c.spot, p) < 128 * 128) {
                    // A burst counts once. Upgrade its injury to a death.
                    if (now - c.time < 3000 && c.weight == injuryWeight) {
                        if (fatal) {
                            c = injury;
                        }
                        return;
                    }
                }
                if (!c.weight || c.time < oldest->time) {
                    oldest = &c;
                }
            }
            *oldest = injury;
        }

        // Straight-line estimate for comparing route candidates, never a path veto.
        float Risk(Point from, Point to, int now) const
        {
            float risk = 0;
            float dx = to.x - from.x, dy = to.y - from.y;
            float length2   = dx * dx + dy * dy;
            auto  proximity = [&](Point center, float radius)
            {
                const float dot = (center.x - from.x) * dx + (center.y - from.y) * dy;
                const float t   = length2 > 0 ? std::clamp(dot / length2, 0.f, 1.f) : 1.f;
                const Point nearPoint {from.x + t * dx, from.y + t * dy, from.z + t * (to.z - from.z)};
                if (std::fabs(nearPoint.z - center.z) >= 80) {
                    return 0.f;
                }
                return std::max(0.f, 1 - DistanceSquared(nearPoint, center) / (radius * radius));
            };
            for (const auto& c : crossings) {
                int age = now - c.time;
                if (!c.weight || age < 0 || age >= 120000) {
                    continue;
                }
                float exposure = (1 - age / 120000.f) * proximity(c.spot, 256);
                // A short, widening sector discourages running into recent fire.
                // Keep one cost per crossing even where the samples overlap.
                if (age < 12000 && (c.bearingX || c.bearingY)) {
                    auto ahead = [&](float offset) -> Point
                    {
                        return {c.spot.x + offset * c.bearingX, c.spot.y + offset * c.bearingY, c.spot.z};
                    };
                    const float sector = std::max(proximity(ahead(128), 128), proximity(ahead(320), 192));
                    exposure           = std::max(exposure, 1.6f * (1 - age / 12000.f) * sector);
                }
                risk += c.weight * exposure;
            }
            return std::min(.85f, risk);
        }

        bool See(int slot, Point p, int now)
        {
            if (ended || slot < 0) {
                return false;
            }
            Habit *oldest = &habits.front();
            for (auto& h : habits) {
                if (h.slot == slot && std::fabs(h.spot.z - p.z) < 80 && DistanceSquared(h.spot, p) < 160 * 160) {
                    int gap = now - h.lastSeen;
                    if (gap >= 3000) {
                        h.previous = h.lastSeen;
                        h.repeated = gap < 60000;
                    }
                    h.lastSeen = now;
                    return gap >= 3000 && h.repeated;
                }
                if (h.slot < 0 || h.lastSeen < oldest->lastSeen) {
                    oldest = &h;
                }
            }
            *oldest = {p, slot, now};
            return false;
        }

        // Favor existing open gaze rays passing near a repeatedly seen position.
        float Glance(Point eyes, Point direction, float open, int now) const
        {
            float bonus = 0;
            for (const auto& h : habits) {
                int age = now - h.previous;
                if (!h.repeated || age < 0 || age >= 60000 || std::fabs(h.spot.z - eyes.z) > 160) {
                    continue;
                }
                float dx = h.spot.x - eyes.x, dy = h.spot.y - eyes.y;
                float along = dx * direction.x + dy * direction.y;
                float side  = dx * direction.y - dy * direction.x;
                if (along >= 192 && along <= open && std::fabs(side) < 128) {
                    bonus = std::max(bonus, .9f * (1 - age / 60000.f));
                }
            }
            return bonus;
        }
    };
} // namespace BotBeliefs
