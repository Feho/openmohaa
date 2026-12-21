#pragma once

#include "playerbot_team.h"

namespace BotTeam
{
    enum class Role {
        None,
        Hold,
        Flank
    };

    inline bool Matches(Report report, Point seen, int now)
    {
        const auto area = report.area;
        return report.ready > 0 && now >= report.ready && now - report.ready < 3000 && std::fabs(area.x - seen.x) <= 256
            && std::fabs(area.y - seen.y) <= 256 && std::fabs(area.z - seen.z) <= 80;
    }

    // Keep a few delivered areas so unrelated chatter does not immediately
    // displace the relevant report in a busy match.
    struct Inbox {
        std::array<Report, 4> recent {};
        unsigned              cursor = 0;

        void Receive(Report report) { recent[cursor++ % recent.size()] = report; }

        Report Latest(Point seen, int now) const
        {
            Report best;
            for (auto report : recent) {
                if (report.ready > best.ready && Matches(report, seen, now)) {
                    best = report;
                }
            }
            return best;
        }
    };

    // Reservations are keyed by a delayed radio cell, never by a player or
    // a precise sighting. Only the listener can check its own remembered point.
    class Roles
    {
        struct Claim {
            int   team = 0;
            Point area {};
            Role  role  = Role::None;
            int   until = 0;
        };

        std::array<Claim, 64> claims {};

    public:
        void Leave(int slot)
        {
            if (unsigned(slot) < claims.size()) {
                claims[slot] = {};
            }
        }

        Role ClaimSearch(int slot, int team, Report heard, Point remembered, int now, bool canFlank)
        {
            if (!team || unsigned(slot) >= claims.size() || !Matches(heard, remembered, now)) {
                return Role::None;
            }
            const auto area = heard.area;
            bool       held = false, flanked = false;
            for (const auto& c : claims) {
                if (c.team != team || now >= c.until || c.area.x != area.x || c.area.y != area.y
                    || c.area.z != area.z) {
                    continue;
                }
                if (&c == &claims[slot]) {
                    return c.role;
                }
                held |= c.role == Role::Hold;
                flanked |= c.role == Role::Flank;
            }
            if (held && (flanked || !canFlank)) {
                return Role::None;
            }
            const Role role = held ? Role::Flank : Role::Hold;
            claims[slot]    = {team, area, role, now + 1500};
            return role;
        }
    };
} // namespace BotTeam
