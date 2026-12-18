#pragma once
#include "playerbot_combat_record.h"
#include <map>
#include <optional>
#include <tuple>
#include <functional>
#include <string_view>

namespace BotLearn
{
    using Point                = BotCapture::Point;
    constexpr size_t MaxPlaces = 768;
    uint64_t         MapKey(std::string_view map, int geometry);
    using Cell = std::tuple<uint64_t, int, int, int>;
    std::optional<Cell> Locate(uint64_t map, Point p);

    struct Place {
        Point                   spot;
        uint16_t                visits = 0, samples = 0, exposed = 0, pauses = 0, crouched = 0, jumps = 0;
        std::array<uint16_t, 4> arrivals {}, gaze {};
    };

    using Places = std::map<Cell, Place>;

    struct PlaceSession {
        std::map<Cell, unsigned> samples;
        unsigned                 total = 0;
        bool                     Observe(const BotCapture::Window& window, Places& places);
    };

    struct Patrol {
        unsigned                           eligible = 0, rejected = 0;
        std::array<std::optional<Cell>, 4> recent {};
        size_t                             cursor     = 0;
        int                                nextChoice = 0;
        std::optional<Point>               Choose(
                          const Places&,
                          uint64_t                           map,
                          Point                              from,
                          std::optional<Point>               goal,
                          const std::function<float(Point)>& penalty,
                          const std::function<bool(Point)>&  reachable,
                          float                              maxRise = 18
                      );
    };
} // namespace BotLearn
