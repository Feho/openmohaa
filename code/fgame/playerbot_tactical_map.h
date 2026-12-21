#pragma once

#include <array>
#include <cmath>
#include <numbers>

class Vector;

namespace BotTacticalMap
{
    // One shared cache per loaded level. Never stores contact or team information.
    void Reset();
    void Advance();
    bool Complete();
    int  Count();
    bool Nearby(const Vector& origin, float radius, Vector& stand, Vector& look);

    // The returned hint still needs a current line-of-sight and movement check.
    bool Cover(const Vector& origin, const Vector& threat, float radius, Vector& stand, bool& crouch);

    struct Point {
        float x, y, z;
    };

    // Counterclockwise in equal increments, starting at +X.
    constexpr unsigned Directions = 8;

    struct Candidate {
        Point         stand;
        unsigned      direction;
        float         reach;
        bool          lowCover;
        bool          rearCover;
        unsigned char standingMask  = 0;
        unsigned char crouchingMask = 0;

        // Compare cover bonuses in units of additional sightline length.
        float Quality() const { return reach + (lowCover ? 512.f : 0.f) + (rearCover ? 256.f : 0.f); }

        bool Shelters(Point threat, bool& crouch) const
        {
            const float dx = threat.x - stand.x, dy = threat.y - stand.y;
            if ((dx == 0 && dy == 0) || !std::isfinite(dx) || !std::isfinite(dy)) {
                return false;
            }
            const int      octant = int(std::round(std::atan2(dy, dx) * (4.f / std::numbers::pi_v<float>)));
            const unsigned bit    = 1u << ((octant + Directions) % Directions);
            if (!((standingMask | crouchingMask) & bit)) {
                return false;
            }
            crouch = !(standingMask & bit);
            return true;
        }
    };

    struct Survey {
        std::array<float, Directions> reach {};
        std::array<bool, Directions>  low {};

        Candidate Best(Point stand) const
        {
            Candidate best {};
            for (unsigned d = 0; d < Directions; ++d) {
                const bool rear = reach[(d + Directions / 2) % Directions] < 96;
                if (reach[d] < 256 || (!rear && !low[d])) {
                    continue;
                }
                Candidate c {stand, d, reach[d], low[d], rear};
                if (c.Quality() > best.Quality()) {
                    best = c;
                }
            }
            // Preserve shelter outside the preferred overwatch direction too.
            for (unsigned d = 0; d < Directions; ++d) {
                if (reach[d] < 96) {
                    best.standingMask |= 1u << d;
                }
                if (low[d]) {
                    best.crouchingMask |= 1u << d;
                }
            }
            return best;
        }
    };

    // Visit distant parts of a tile from the first frames. Detour commonly
    // stores adjacent floors and whole rooftops in contiguous runs.
    constexpr int SurveyIndex(int index, int count)
    {
        const int stride = (count + 31) / 32;
        const int full   = count / stride;
        const int extra  = count % stride;
        const int first  = extra * (full + 1);
        if (index < first) {
            return index / (full + 1) + index % (full + 1) * stride;
        }
        index -= first;
        return extra + index / full + index % full * stride;
    }

    // Keep the best sightline per cell, with separate levels for multi-storey buildings.
    // Four slots per hash bucket bound both memory and insertion work on large maps.
    class Cache
    {
        static constexpr unsigned    Slots = 4096;
        std::array<Candidate, Slots> spots {};
        unsigned                     cursor = 0;
        int                          count  = 0;

        struct Cell {
            int x, y, z;

            explicit Cell(Point p)
                : x(int(std::floor(p.x / 128)))
                , y(int(std::floor(p.y / 128)))
                , z(int(std::floor(p.z / 96)))
            {}

            bool operator==(const Cell&) const = default;

            unsigned Bucket() const
            {
                const unsigned hash = x * 73856093u ^ y * 19349663u ^ z * 83492791u;
                return hash % (Slots / 4) * 4;
            }
        };

    public:
        void Clear()
        {
            spots.fill({});
            cursor = 0;
            count  = 0;
        }

        int Count() const { return count; }

        void Offer(Candidate c)
        {
            if (!c.reach) {
                return;
            }
            const Cell cell(c.stand);
            Candidate *slot    = &spots[cell.Bucket()];
            Candidate *replace = slot;
            for (unsigned i = 0; i < 4; ++i) {
                if (!slot[i].reach || Cell(slot[i].stand) == cell) {
                    replace = slot + i;
                    break;
                }
                if (slot[i].Quality() < replace->Quality()) {
                    replace = slot + i;
                }
            }
            if (replace->Quality() < c.Quality()) {
                count += !replace->reach;
                *replace = c;
            }
        }

        // Probe at most 5 x 5 x 2 buckets. Ignore other floors and positions
        // too close for a meaningful sidestep. No change to patrol rotation.
        const Candidate *Cover(Point p, Point threat, float radius, bool& crouch) const
        {
            if (!count || !(radius >= 24)) {
                return nullptr;
            }
            if (radius > 256) {
                radius = 256;
            }
            const Cell       first({p.x - radius, p.y - radius, p.z - 32});
            const Cell       last({p.x + radius, p.y + radius, p.z + 32});
            const Candidate *best         = nullptr;
            float            bestDistance = radius * radius;
            Cell             cell         = first;
            for (; cell.x <= last.x; ++cell.x) {
                for (cell.y = first.y; cell.y <= last.y; ++cell.y) {
                    for (cell.z = first.z; cell.z <= last.z; ++cell.z) {
                        const unsigned start = cell.Bucket();
                        for (unsigned i = start; i < start + 4; ++i) {
                            const auto& c = spots[i];
                            if (!c.reach) {
                                break;
                            }
                            const float x = c.stand.x - p.x, y = c.stand.y - p.y, z = c.stand.z - p.z;
                            const float dist = x * x + y * y + z * z;
                            if (dist < 24 * 24 || dist > bestDistance || std::abs(z) > 32) {
                                continue;
                            }
                            if (c.Shelters(threat, crouch)) {
                                best         = &c;
                                bestDistance = dist;
                            }
                        }
                    }
                }
            }
            return best;
        }

        // Rotate so an unreachable or occupied point cannot starve the next query.
        const Candidate *Next(Point p, float radius)
        {
            if (!count || radius <= 0) {
                return nullptr;
            }
            const Candidate *first    = nullptr;
            const Candidate *best     = nullptr;
            float            bestCost = 0;
            unsigned         eligible = 0;
            for (unsigned i = 0; i < Slots; ++i) {
                const auto& c = spots[cursor];
                cursor        = (cursor + 1) % Slots;
                if (!c.reach) {
                    continue;
                }
                const float x = c.stand.x - p.x, y = c.stand.y - p.y, z = c.stand.z - p.z;
                const float distance = x * x + y * y + z * z;
                if (distance > radius * radius) {
                    continue;
                }
                if (!first) {
                    first = &c;
                }
                // Prefer a nearby post on the same floor. Keep the final
                // path check outside the cache, where dynamic blockers apply.
                const float cost = distance + 8 * z * z;
                if (!best || cost < bestCost) {
                    bestCost = cost;
                    best     = &c;
                }
                if (++eligible == 8) {
                    return best;
                }
            }
            // A full scan wraps back to the same cursor. Rotate sparse
            // neighborhoods too, or both path checks would test one post.
            if (first) {
                cursor = (unsigned(first - spots.data()) + 1) % Slots;
            }
            return first;
        }
    };
} // namespace BotTacticalMap
