// playerbot_door.h: How a bot gets around the leaf of an open door that its path goes through

#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace BotDoor
{
    constexpr float MARGIN = 2.f; // Kept between the hull and the leaf

    struct Point {
        float x = 0, y = 0;
    };

    // The leaf seen from above, in a frame that turns with it. The hinge is at the origin.
    struct Leaf {
        Point hinge;
        float yaw  = 0; // Degrees
        float minX = 0, minY = 0, maxX = 0, maxY = 0;
    };

    // First past the free edge on the side of the bot, then on the other side
    struct Detour {
        Point around, beyond;
    };

    // Nothing when the leaf does not separate the bot from its goal.
    // halfWidth is half the side of the player hull, which never turns.
    inline std::optional<Detour> AroundLeaf(const Leaf& leaf, Point bot, Point goal, float halfWidth)
    {
        const float yaw = leaf.yaw * 0.01745329252f;
        const Point axisX {std::cos(yaw), std::sin(yaw)}, axisY {-axisX.y, axisX.x};

        // The leaf runs from the hinge along its longest side
        const bool  alongX = leaf.maxX - leaf.minX >= leaf.maxY - leaf.minY;
        const float low = alongX ? leaf.minX : leaf.minY, high = alongX ? leaf.maxX : leaf.maxY;
        const float side0 = alongX ? leaf.minY : leaf.minX, side1 = alongX ? leaf.maxY : leaf.maxX;
        const float way    = high >= -low ? 1.f : -1.f;
        const float length = std::max(high, -low);
        const Point base = alongX ? axisX : axisY, normal = alongX ? axisY : axisX;
        const Point along {base.x * way, base.y * way};

        const auto dot = [&](Point p, Point axis)
        {
            return (p.x - leaf.hinge.x) * axis.x + (p.y - leaf.hinge.y) * axis.y;
        };

        const float middle   = (side0 + side1) * .5f;
        const float botSide  = dot(bot, normal) - middle;
        const float goalSide = dot(goal, normal) - middle;
        if (botSide * goalSide >= 0) {
            return std::nullopt;
        }

        // The path passes the free edge by itself
        const float cross = botSide / (botSide - goalSide);
        const float at    = dot(bot, along) + (dot(goal, along) - dot(bot, along)) * cross;
        const float reach = halfWidth * (std::fabs(along.x) + std::fabs(along.y)) + MARGIN;
        if (at > length + reach || at < -reach) {
            return std::nullopt;
        }

        const float gap =
            (side1 - side0) * .5f + halfWidth * (std::fabs(normal.x) + std::fabs(normal.y)) + MARGIN;
        const float sign  = botSide > 0 ? 1.f : -1.f;
        const auto  point = [&](float across)
        {
            const float out = length + reach;
            return Point {
                leaf.hinge.x + along.x * out + normal.x * (middle + across),
                leaf.hinge.y + along.y * out + normal.y * (middle + across)
            };
        };
        // Between a leaf and a wall there may be less room than the gap
        return Detour {point(sign * std::min(gap, std::fabs(botSide))), point(-sign * gap)};
    }
} // namespace BotDoor
