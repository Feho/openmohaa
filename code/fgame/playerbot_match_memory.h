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
            int   time   = 0;
            float weight = 0;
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

        void Hurt(Point p, int now, bool fatal)
        {
            if (ended) {
                return;
            }
            Crossing *oldest = &crossings.front();
            for (auto& c : crossings) {
                if (c.weight && std::fabs(c.spot.z - p.z) < 80 && DistanceSquared(c.spot, p) < 128 * 128) {
                    // A burst counts once. Upgrade its injury to a death.
                    if (now - c.time < 3000 && c.weight == injuryWeight) {
                        if (fatal) {
                            c = {p, now, deathWeight};
                        }
                        return;
                    }
                }
                if (!c.weight || c.time < oldest->time) {
                    oldest = &c;
                }
            }
            *oldest = {p, now, fatal ? deathWeight : injuryWeight};
        }

        // Straight-line estimate for comparing patrol candidates, never a path veto.
        float Risk(Point from, Point to, int now) const
        {
            float risk = 0;
            float dx = to.x - from.x, dy = to.y - from.y;
            float length2 = dx * dx + dy * dy;
            for (const auto& c : crossings) {
                int age = now - c.time;
                if (!c.weight || age < 0 || age >= 120000) {
                    continue;
                }
                float dot = (c.spot.x - from.x) * dx + (c.spot.y - from.y) * dy;
                float t   = length2 > 0 ? std::clamp(dot / length2, 0.f, 1.f) : 1.f;
                Point nearPoint {from.x + t * dx, from.y + t * dy, from.z + t * (to.z - from.z)};
                if (std::fabs(nearPoint.z - c.spot.z) < 80) {
                    float d = DistanceSquared(nearPoint, c.spot);
                    risk += c.weight * (1 - age / 120000.f) * std::max(0.f, 1 - d / (256 * 256));
                }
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
