// playerbot_take_selection.h: Where a patrolling bot can enter the recorded takes, and which entry suits it best

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace BotPatrol
{
    // Time between two entries of a take, and what must be left to play after one
    constexpr float ENTRY_SPACING_MS       = 1000.f;
    constexpr float ENTRY_MIN_REMAINING_MS = 5000.f;
    constexpr float ENTRY_MIN_TRAVEL       = 256.f;
    // The speed at an entry is measured over this time
    constexpr float ENTRY_VELOCITY_MS = 200.f;
    // Slower than this counts as standing, and the direction of motion means nothing
    constexpr float ENTRY_MOVING_SPEED = 40.f;
    // Closer than this, the bot is already at the entry and the bearing to it means nothing
    constexpr float ENTRY_NEAR_DIST = 64.f;

    // Cost of the worst case of each term
    constexpr float ENTRY_COST_DISTANCE  = 1.f;
    constexpr float ENTRY_COST_TURN_BACK = 1.f;
    constexpr float ENTRY_COST_ARRIVAL   = .75f;
    constexpr float ENTRY_COST_SPEED     = .25f;
    constexpr float ENTRY_COST_STANCE    = .25f;
    // Speed difference that costs the most, about a full run
    constexpr float ENTRY_SPEED_RANGE = 250.f;

    // Two bots this close, at times this close, would block each other
    constexpr float MEET_STEP_MS  = 200.f;
    constexpr int   MEET_SLACK    = 3; // Steps, as playbacks run a little early or late
    constexpr float MEET_DIST     = 48.f;
    constexpr float MEET_HEIGHT   = 96.f;
    constexpr float MEET_APPROACH = 200.f; // Speed assumed on the way to an entry

    struct EntryPoint {
        size_t sample = 0;
        float  time   = 0; // Milliseconds into the take
        float  x = 0, y = 0, z = 0;
        float  moveYaw = 0, viewYaw = 0; // Degrees
        float  speed    = 0;
        bool   crouched = false;
    };

    struct EntryPose {
        float x = 0, y = 0, z = 0;
        float moveYaw = 0, viewYaw = 0; // Degrees
        float speed    = 0;
        bool  crouched = false;
    };

    // Unsigned angle between two directions, from 0 to 180
    inline float YawBetween(float a, float b)
    {
        return std::fabs(std::remainder(a - b, 360.f));
    }

    inline float YawOf(float x, float y)
    {
        return std::atan2(y, x) * 57.29577951f;
    }

    template<typename Samples>
    std::vector<EntryPoint> BuildEntries(const Samples& samples)
    {
        std::vector<EntryPoint> entries;
        const size_t            count = samples.size();

        if (!count) {
            return entries;
        }

        // Horizontal distance left to travel from each sample
        std::vector<float> left(count, 0.f);
        for (size_t i = count - 1; i > 0; i--) {
            left[i - 1] = left[i]
                        + std::hypot(
                              float(samples[i].origin[0] - samples[i - 1].origin[0]),
                              float(samples[i].origin[1] - samples[i - 1].origin[1])
                        );
        }

        for (size_t i = 0; i < count; i++) {
            const auto& sample = samples[i];

            // The start is always an entry
            if (i
                && (!sample.onGround || sample.time - entries.back().time < ENTRY_SPACING_MS
                    || samples[count - 1].time - sample.time < ENTRY_MIN_REMAINING_MS || left[i] < ENTRY_MIN_TRAVEL)) {
                continue;
            }

            EntryPoint entry;
            entry.sample   = i;
            entry.time     = float(sample.time);
            entry.x        = sample.origin[0];
            entry.y        = sample.origin[1];
            entry.z        = sample.origin[2];
            entry.viewYaw  = sample.yaw;
            entry.crouched = sample.wantCrouch;

            size_t end = i;
            while (end + 1 < count && samples[end].time - sample.time < ENTRY_VELOCITY_MS) {
                end++;
            }
            const float elapsed = float(samples[end].time - sample.time);
            if (elapsed > 0) {
                const float dx = samples[end].origin[0] - sample.origin[0];
                const float dy = samples[end].origin[1] - sample.origin[1];
                entry.speed    = std::hypot(dx, dy) * 1000.f / elapsed;
                entry.moveYaw  = YawOf(dx, dy);
            }
            entries.push_back(entry);
        }
        return entries;
    }

    // Lower is better. Infinite when the entry is out of reach.
    inline float EntryCost(const EntryPose& bot, const EntryPoint& entry, float maxDist)
    {
        const float dx = entry.x - bot.x, dy = entry.y - bot.y;
        const float flat = std::hypot(dx, dy);
        const float dist = std::hypot(flat, entry.z - bot.z);

        if (!(maxDist > 0) || !(dist <= maxDist)) {
            return std::numeric_limits<float>::infinity();
        }

        const bool botMoves   = bot.speed >= ENTRY_MOVING_SPEED;
        const bool entryMoves = entry.speed >= ENTRY_MOVING_SPEED;
        const bool travels    = flat > ENTRY_NEAR_DIST;
        float      cost       = ENTRY_COST_DISTANCE * dist / maxDist;

        if (travels && botMoves) {
            cost += ENTRY_COST_TURN_BACK * YawBetween(bot.moveYaw, YawOf(dx, dy)) / 180.f;
        }

        // The bot arrives facing where it came from, unless it is already there
        const float arrival = travels ? YawOf(dx, dy) : botMoves ? bot.moveYaw : bot.viewYaw;
        cost += ENTRY_COST_ARRIVAL * YawBetween(arrival, entryMoves ? entry.moveYaw : entry.viewYaw) / 180.f;
        cost += ENTRY_COST_SPEED * std::min(1.f, std::fabs(bot.speed - entry.speed) / ENTRY_SPEED_RANGE);
        if (bot.crouched != entry.crouched) {
            cost += ENTRY_COST_STANCE;
        }
        return cost;
    }

    using TrackPositions = std::vector<std::array<float, 3>>;

    // Where a playback is at each step, from this time of the take to its end
    template<typename Samples>
    TrackPositions TrackFrom(const Samples& samples, float time)
    {
        TrackPositions positions;
        for (size_t i = 0; i < samples.size(); i++) {
            const auto& sample = samples[i];
            while (sample.time >= time) {
                positions.push_back({float(sample.origin[0]), float(sample.origin[1]), float(sample.origin[2])});
                time += MEET_STEP_MS;
            }
        }
        return positions;
    }

    // Whether a playback that begins after delayMs comes across another one that is already running
    inline bool TracksMeet(const TrackPositions& starting, float delayMs, const TrackPositions& running)
    {
        const int delay = int(std::max(0.f, delayMs) / MEET_STEP_MS);
        for (int i = 0; i < int(starting.size()); i++) {
            const int last = std::min(int(running.size()) - 1, i + delay + MEET_SLACK);
            for (int j = std::max(0, i + delay - MEET_SLACK); j <= last; j++) {
                const auto &a = starting[i], &b = running[j];
                if (std::hypot(a[0] - b[0], a[1] - b[1]) < MEET_DIST && std::fabs(a[2] - b[2]) < MEET_HEIGHT) {
                    return true;
                }
            }
        }
        return false;
    }

    // Up to count distinct indices, in the order to try them: cheap ones tend to come first.
    // random01 returns a number from 0 to 1.
    template<typename Random>
    std::vector<size_t> RankEntries(const std::vector<float>& costs, size_t count, float temperature, Random random01)
    {
        std::vector<size_t> pool, ranked;
        for (size_t i = 0; i < costs.size(); i++) {
            if (std::isfinite(costs[i])) {
                pool.push_back(i);
            }
        }

        const auto cheaper = [&](size_t a, size_t b)
        {
            return costs[a] < costs[b];
        };
        std::vector<float> weights;

        while (!pool.empty() && ranked.size() < count) {
            // Measured from the best one left, so that the weights never all vanish
            size_t pick = std::min_element(pool.begin(), pool.end(), cheaper) - pool.begin();

            if (temperature > 0) {
                const float best  = costs[pool[pick]];
                float       total = 0;
                weights.clear();
                for (size_t index : pool) {
                    weights.push_back(std::exp((best - costs[index]) / temperature));
                    total += weights.back();
                }

                float roll = float(random01()) * total;
                for (size_t i = 0; i < pool.size(); i++) {
                    roll -= weights[i];
                    if (roll < 0) {
                        pick = i;
                        break;
                    }
                }
            }
            ranked.push_back(pool[pick]);
            pool.erase(pool.begin() + pick);
        }
        return ranked;
    }
} // namespace BotPatrol
