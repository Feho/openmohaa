// playerbot_aftermath.h: What recorded players did in the seconds after their last shot, and how to replay it elsewhere

#pragma once

#include "playerbot_recording.h"
#include "playerbot_take_selection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace BotAftermath
{
    // Without a departure, a shorter quiet time may be a pause cut by the next fight
    constexpr int MIN_QUIET_MS    = 4000;
    constexpr int MAX_DURATION_MS = 6000;
    constexpr int MIN_DURATION_MS = 600;
    // Running this fast for this long is a departure. Some of the run is kept, so that the bot leaves in motion.
    constexpr float DEPART_SPEED   = 150.f;
    constexpr int   DEPART_MS      = 1000;
    constexpr int   DEPART_LEAD_MS = 300;
    // A kill this long before or after the last shot belongs to it
    constexpr int KILL_BEFORE_MS = 1500;
    constexpr int KILL_AFTER_MS  = 500;
    // The weapon event of a shot can be a little later than its sample
    constexpr int WEAPON_AFTER_MS = 100;
    // BUTTON_USE, which q_shared.h defines
    constexpr uint32_t USE_BUTTON = 1 << 3;

    constexpr float SAME_SPOT_DIST   = 128.f;
    constexpr float SAME_SPOT_HEIGHT = 48.f;
    constexpr float SAME_SPOT_YAW    = 45.f;

    // Cost of the worst case of each term
    constexpr float COST_OUTCOME   = .5f;
    constexpr float COST_ELSEWHERE = .6f;
    constexpr float COST_DURATION  = .5f;
    constexpr float COST_STANCE    = .15f;
    constexpr float COST_WEAPON    = .15f;
    // Durations that suit the least and the most cautious bot
    constexpr float BOLD_MS     = 1000.f;
    constexpr float CAUTIOUS_MS = 5000.f;

    // Degrees to add to the rotation when the path is blocked, in the order to try them
    constexpr std::array<float, 5> PIVOTS {0.f, 15.f, -15.f, 30.f, -30.f};

    // Share of the possible swing around the mean that caution uses
    constexpr float CAUTION_SWING = .7f;

    // Chance for a bot of this caution. The mean over all bots stays the given one, and 0 and 1 stay as they are.
    inline float Chance(float mean, float caution)
    {
        mean = std::clamp(mean, 0.f, 1.f);
        return mean + (std::clamp(caution, 0.f, 1.f) * 2 - 1) * CAUTION_SWING * std::min(mean, 1 - mean);
    }

    constexpr uint32_t PRIMARY_ATTACK = 1; // BUTTON_ATTACKLEFT

    struct Moment {
        size_t      first = 0, last = 0; // Samples, both included
        float       shotYaw    = 0;      // View at the last shot, in degrees
        bool        kill       = false;  // The last shots are known to have killed
        float       enemyYaw   = 0;      // Toward the killed enemy, or shotYaw
        int         durationMs = 0;
        bool        movesOff   = false; // Ends because the player ran away
        std::string weapon;             // Empty when unknown
        int         reloadMs = -1;      // From the first sample, -1 when unknown
        float       x = 0, y = 0, z = 0;
        bool        crouched = false;
    };

    struct Situation {
        float       x = 0, y = 0, z = 0;
        float       enemyYaw = 0, viewYaw = 0; // Degrees
        bool        afterKill = false;
        float       caution   = .5f; // 0 to 1
        bool        crouched  = false;
        std::string weapon;
    };

    // Events are in time order
    template<typename Samples>
    std::vector<Moment> Extract(const Samples& samples, const std::vector<BotTakeEvent>& events)
    {
        std::vector<Moment> moments;
        const size_t        count = samples.size();

        for (size_t shot = 0; shot + 2 < count; shot++) {
            // The mark also covers the second attack, which aims through a scope without firing
            if (!(samples[shot].marks & BOT_SEQ_MARK_FIRE)
                || !((samples[shot].buttons | samples[shot].pressed | samples[shot].released) & PRIMARY_ATTACK)) {
                continue;
            }

            const size_t first   = shot + 1;
            const int    begin   = samples[first].time;
            size_t       last    = first;
            size_t       run     = 0; // Sample at the start of the current run, 0 for none
            bool         departs = false;

            size_t end = first; // Last sample of the quiet time
            for (size_t i = first; i < count && !samples[i].marks; i++) {
                end = i;
                if (i == first) {
                    continue;
                }
                const float dt   = float(samples[i].time - samples[i - 1].time);
                const float dist = std::hypot(
                    float(samples[i].origin[0] - samples[i - 1].origin[0]),
                    float(samples[i].origin[1] - samples[i - 1].origin[1])
                );
                if (dist * 1000.f <= DEPART_SPEED * dt) {
                    run = 0;
                } else {
                    run = run ? run : i - 1;
                    if (samples[i].time - samples[run].time >= DEPART_MS) {
                        departs = true;
                        break;
                    }
                }
            }
            if (samples[first].marks || (!departs && samples[end].time - samples[shot].time < MIN_QUIET_MS)) {
                continue;
            }

            int stop = begin + MAX_DURATION_MS;
            if (departs && samples[run].time + DEPART_LEAD_MS <= stop) {
                stop = samples[run].time + DEPART_LEAD_MS;
            } else {
                departs = false;
            }
            while (last < end && samples[last + 1].time <= stop) {
                last++;
            }
            if (samples[last].time - begin < MIN_DURATION_MS) {
                continue;
            }

            const bool replays = std::all_of(
                samples.begin() + first,
                samples.begin() + last + 1,
                [](const auto& sample) {
                    return sample.onGround && sample.grenade == BotThrow::None
                        && !((sample.buttons | sample.pressed) & USE_BUTTON);
                }
            );
            if (!replays) {
                continue;
            }

            Moment moment;
            moment.first      = first;
            moment.last       = last;
            moment.shotYaw    = samples[shot].yaw;
            moment.enemyYaw   = moment.shotYaw;
            moment.durationMs = samples[last].time - begin;
            moment.movesOff   = departs;
            moment.x          = samples[first].origin[0];
            moment.y          = samples[first].origin[1];
            moment.z          = samples[first].origin[2];
            moment.crouched   = samples[first].wantCrouch;

            const int shotTime = samples[shot].time;
            for (const BotTakeEvent& event : events) {
                if (event.kind == BotTakeEventKind::Weapon && event.time <= shotTime + WEAPON_AFTER_MS) {
                    moment.weapon = event.weapon;
                } else if (event.kind == BotTakeEventKind::Kill && event.time >= shotTime - KILL_BEFORE_MS
                           && event.time <= shotTime + KILL_AFTER_MS) {
                    moment.kill     = true;
                    moment.enemyYaw = BotPatrol::YawOf(
                        event.x - float(samples[shot].origin[0]), event.y - float(samples[shot].origin[1])
                    );
                } else if (event.kind == BotTakeEventKind::Reload && moment.reloadMs < 0 && event.time >= shotTime
                           && event.time <= samples[last].time) {
                    moment.reloadMs = std::max(0, event.time - begin);
                }
            }
            moments.push_back(std::move(moment));
        }
        return moments;
    }

    // Whether the moment can be replayed right where it was recorded
    inline bool SameSpot(const Moment& moment, const Situation& bot)
    {
        return std::hypot(moment.x - bot.x, moment.y - bot.y) <= SAME_SPOT_DIST
            && std::fabs(moment.z - bot.z) <= SAME_SPOT_HEIGHT
            && BotPatrol::YawBetween(moment.enemyYaw, bot.enemyYaw) <= SAME_SPOT_YAW;
    }

    // Lower is better. Draw from the costs with BotPatrol::RankEntries.
    inline float Cost(const Moment& moment, const Situation& bot)
    {
        const float suits = BOLD_MS + (CAUTIOUS_MS - BOLD_MS) * std::clamp(bot.caution, 0.f, 1.f);
        float cost = COST_DURATION * std::min(1.f, std::fabs(moment.durationMs - suits) / (CAUTIOUS_MS - BOLD_MS));

        if (moment.kill != bot.afterKill) {
            cost += COST_OUTCOME;
        }
        if (!SameSpot(moment, bot)) {
            cost += COST_ELSEWHERE;
        }
        if (moment.crouched != bot.crouched) {
            cost += COST_STANCE;
        }
        if (!moment.weapon.empty() && !bot.weapon.empty() && moment.weapon != bot.weapon) {
            cost += COST_WEAPON;
        }
        return cost;
    }

    // The samples of a moment as a take of its own, from this position and turned by these degrees.
    // When still, only the view, the stance and the lean are kept.
    template<typename Samples, typename Position>
    Samples Adapt(const Samples& samples, const Moment& moment, const Position& position, float rotation, bool still)
    {
        const float c = std::cos(rotation / 57.29577951f), s = std::sin(rotation / 57.29577951f);
        Samples     result(samples.begin() + moment.first, samples.begin() + moment.last + 1);

        for (auto& sample : result) {
            const auto& from = samples[moment.first];
            const float dx   = still ? 0.f : float(sample.origin[0] - from.origin[0]);
            const float dy   = still ? 0.f : float(sample.origin[1] - from.origin[1]);
            const float dz   = still ? 0.f : float(sample.origin[2] - from.origin[2]);

            sample.origin[0] = position[0] + dx * c - dy * s;
            sample.origin[1] = position[1] + dx * s + dy * c;
            sample.origin[2] = position[2] + dz;
            sample.yaw       = std::remainder(sample.yaw + rotation, 360.f);
            sample.time -= from.time;
            sample.marks   = 0;
            sample.buttons = sample.pressed = sample.released = 0;
            if (still) {
                sample.forwardmove = sample.rightmove = sample.upmove = 0;
            }
        }
        return result;
    }
} // namespace BotAftermath
