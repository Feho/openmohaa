#pragma once

#include <array>
#include <cmath>
#include <optional>
#include "playerbot_match_memory.h"

namespace BotTeam
{
    using BotBeliefs::Point;
    enum class Mode {
        Solo,
        Team,
        Round,
        Objective,
        Tow,
        Liberation
    };
    enum class Task {
        None,
        Plant,
        Defuse,
        Guard,
        Advance,
        Rescue
    };

    struct Policy {
        Task  task    = Task::None;
        float caution = 1;
        bool  urgent  = false;
    };

    inline Policy Decide(
        Mode mode,
        bool trailing,
        bool late,
        int  survivors,
        bool marker,
        bool knownSide,
        bool attacker,
        bool planted,
        Task authored
    )
    {
        if (mode == Mode::Solo) {
            return {};
        }
        Policy policy;
        if (mode == Mode::Round || mode == Mode::Objective) {
            policy.caution = survivors <= 1 ? 1.65f : 1.3f;
        }
        if (late && trailing) {
            policy.caution *= .7f;
        }
        if (!marker || (authored == Task::None && (mode == Mode::Team || mode == Mode::Round))) {
            return policy;
        }
        if (authored != Task::None) {
            policy.task = authored;
        } else if (mode == Mode::Objective && knownSide) {
            policy.task = attacker ? (planted ? Task::Guard : Task::Plant) : (planted ? Task::Defuse : Task::Guard);
        } else if (mode == Mode::Liberation) {
            policy.task = Task::Rescue;
        } else {
            policy.task = Task::Advance;
        }
        policy.urgent = policy.task == Task::Defuse || (late && policy.task != Task::Guard);
        return policy;
    }

    // Round scoreboard counts only. Avoid weakening last-survivor caution
    // or delaying urgent objective work.
    constexpr float StrengthCaution(Policy policy, int allies, int opponents)
    {
        if (policy.urgent || allies <= 1 || opponents <= 0) {
            return policy.caution;
        }
        if (opponents > allies) {
            return policy.caution * 1.2f;
        }
        return allies >= opponents + 2 ? policy.caution * .85f : policy.caution;
    }

    struct Report {
        Point area {};
        int   ready = 0;
    };

    struct Member {
        int    team = 0;
        Report report;
        Point  goal {};
        int    until     = 0;
        bool   objective = false;
        Point  watch {}; // horizontal look direction for an overwatch reservation
    };

    class Board
    {
        std::array<Member, 64> members {};

    public:
        void Leave(int slot)
        {
            if (unsigned(slot) < members.size()) {
                members[slot] = {};
            }
        }

        bool Share(int slot, int team, Point seen, int now)
        {
            if (!team || unsigned(slot) >= members.size()) {
                return false;
            }
            auto& m = members[slot];
            if (m.report.ready && now < m.report.ready + 5000) {
                return false;
            }
            m.team   = team;
            m.report = {
                {std::floor(seen.x / 384) * 384 + 192,
                 std::floor(seen.y / 384) * 384 + 192,
                 std::floor(seen.z / 128) * 128 + 64},
                now + 900 + (slot % 5) * 125
            };
            return true;
        }

        Report Sent(int slot) const { return unsigned(slot) < members.size() ? members[slot].report : Report {}; }

        std::optional<Report> Hear(int slot, int team, int since, int now) const
        {
            std::optional<Report> best;
            for (int i = 0; i < int(members.size()); ++i) {
                const auto& m     = members[i];
                int         ready = m.report.ready;
                if (team && i != slot && team == m.team && ready > since && ready <= now && now - ready < 3000
                    && (!best || ready > best->ready)) {
                    best = m.report;
                }
            }
            return best;
        }

        void Reserve(int slot, int team, Point goal, bool objective, int now, Point watch = {})
        {
            if (!team || unsigned(slot) >= members.size()) {
                return;
            }
            auto& m     = members[slot];
            m.team      = team;
            m.goal      = goal;
            m.until     = now + 1500;
            m.objective = objective;
            m.watch     = watch;
        }

        // A shared waypoint remains usable when no other approach exists.
        // Use the nearest claim so a large team cannot multiply the penalty.
        float Spacing(int slot, int team, int now, Point goal) const
        {
            if (!team) {
                return 0;
            }
            float nearest = 256 * 256;
            Routes(
                slot,
                team,
                now,
                [&](const Member& m)
                {
                    if (std::fabs(goal.z - m.goal.z) < 80) {
                        const float x = goal.x - m.goal.x, y = goal.y - m.goal.y;
                        nearest = std::min(nearest, x * x + y * y);
                    }
                }
            );
            return .7f * (1 - nearest / (256 * 256));
        }

        bool SectorTaken(int slot, int team, int now, Point stand, Point look) const
        {
            bool taken = false;
            Routes(
                slot,
                team,
                now,
                [&](const Member& m)
                {
                    if (taken || std::fabs(stand.z - m.goal.z) >= 80) {
                        return;
                    }
                    const float x = stand.x - m.goal.x, y = stand.y - m.goal.y;
                    const float distance = x * x + y * y;
                    if (distance < 80 * 80) {
                        taken = true; // leave room at a teammate's destination
                    } else if (distance < 320 * 320) {
                        // Nearby observers may cover different sectors (at least 30 degrees apart).
                        const float dot = look.x * m.watch.x + look.y * m.watch.y;
                        const float lengths =
                            (look.x * look.x + look.y * look.y) * (m.watch.x * m.watch.x + m.watch.y * m.watch.y);
                        taken = dot > 0 && dot * dot > .75f * lengths;
                    }
                }
            );
            return taken;
        }

        void Renew(int slot, int now)
        {
            if (unsigned(slot) < members.size() && members[slot].until > now) {
                members[slot].until = now + 1500;
            }
        }

        void Release(int slot)
        {
            if (unsigned(slot) < members.size()) {
                members[slot].until = 0;
            }
        }

        template<typename F>
        void Routes(int slot, int team, int now, F visit) const
        {
            for (int i = 0; i < int(members.size()); ++i) {
                const auto& m = members[i];
                if (team && i != slot && team == m.team && m.until > now) {
                    visit(m);
                }
            }
        }
    };
} // namespace BotTeam
