#include "playerbot_places.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    uint64_t MapKey(std::string_view map, int geometry)
    {
        if (map.empty() || !geometry) {
            return 0;
        }
        uint64_t key = 14695981039346656037ull;
        for (unsigned char c : map) {
            key = (key ^ c) * 1099511628211ull;
        }
        return (key ^ uint32_t(geometry)) * 1099511628211ull;
    }

    std::optional<Cell> Locate(uint64_t map, Point p)
    {
        if (!map || !(std::abs(p.x) <= 65536 && std::abs(p.y) <= 65536 && std::abs(p.z) <= 65536)) {
            return {};
        }
        return Cell {map, int(std::floor(p.x / 192)), int(std::floor(p.y / 192)), int(std::floor(p.z / 80))};
    }

    static int Sector(float x, float y)
    {
        return std::abs(x) > std::abs(y) ? (x > 0 ? 0 : 2) : (y > 0 ? 1 : 3);
    }

    bool PlaceSession::Observe(const BotCapture::Window& w, Places& places)
    {
        using namespace BotCapture;
        auto map = MapKey(w.context.map, w.context.geometry);
        if (!map || w.session.source != Source::Human || w.actors.empty() || w.actors.front() != Source::Human
            || w.incomplete || w.records.size() > MaxRecords) {
            return false;
        }
        const Record *prev   = nullptr;
        int           seen   = -1;
        auto          before = total;
        for (auto& r : w.records) {
            if (total >= 4096) {
                break;
            }
            if (r.time < 0 || r.source != 1 || r.target > w.actors.size()) {
                continue;
            }
            if (r.kind == Kind::Contact && r.target && r.relation == Relation::Enemy
                && (r.cue.visible & r.cue.checked)) {
                seen = r.time;
            }
            if (r.kind != Kind::Sample) {
                continue;
            }
            auto& s    = r.state;
            auto  cell = Locate(map, s.origin);
            if (!cell || !s.grounded || !std::isfinite(s.yaw)) {
                prev = nullptr;
                continue;
            }
            auto last = prev;
            prev      = &r;
            if (!r.owned || (places.size() >= MaxPlaces && !places.contains(*cell))
                || (samples.size() >= 256 && !samples.contains(*cell))) {
                continue;
            }
            auto& used = samples[*cell];
            auto& p    = places[*cell];
            if (used >= 32 || p.samples == 65535) {
                continue;
            }
            ++used;
            ++total;
            if (!p.samples) {
                p.spot = s.origin;
            }
            ++p.samples;
            p.exposed += seen >= 0 && r.time >= seen && r.time - seen <= 200;
            p.pauses += !s.forward && !s.right;
            p.crouched += s.stance != 0;
            p.jumps += s.up > 0;
            float yaw = s.yaw * .017453293f;
            ++p.gaze[Sector(std::cos(yaw), std::sin(yaw))];
            if (!last || r.time <= last->time || r.time - last->time > 250) {
                ++p.visits;
            } else if (Locate(map, last->state.origin) != cell) {
                ++p.visits;
                float dx = s.origin.x - last->state.origin.x, dy = s.origin.y - last->state.origin.y;
                if (std::hypot(dx, dy) <= 128 && std::abs(s.origin.z - last->state.origin.z) <= 32) {
                    ++p.arrivals[Sector(dx, dy)];
                }
            }
        }
        return total != before;
    }

    std::optional<Point> Patrol::Choose(
        const Places&                      places,
        uint64_t                           map,
        Point                              from,
        std::optional<Point>               goal,
        const std::function<float(Point)>& penalty,
        const std::function<bool(Point)>&  reachable,
        float                              maxRise
    )
    {
        eligible = rejected = 0;
        if (!Locate(map, from) || (goal && !Locate(map, *goal))) {
            return {};
        }
        auto distance = [](Point a, Point b)
        {
            return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
        };
        // Rank intermediate destinations. Keep the original objective and require net progress.
        std::array<std::pair<float, const Places::value_type *>, 3> best {};
        for (auto it = places.lower_bound({map, -1024, -1024, -1024});
             it != places.end() && std::get<0>(it->first) == map;
             ++it) {
            auto& [cell, p] = *it;
            float d         = distance(from, p.spot);
            if (p.samples < 3 || !p.visits || d < 256 || d > 1280 || std::abs(p.spot.z - from.z) > maxRise
                || std::find(recent.begin(), recent.end(), cell) != recent.end()) {
                continue;
            }
            float progress = goal ? distance(from, *goal) - distance(p.spot, *goal) : 0;
            if (goal && progress < d * .65f) {
                continue;
            }
            ++eligible;
            int   dir        = Sector(p.spot.x - from.x, p.spot.y - from.y);
            float preference = std::min(1.f, .18f * p.visits + .15f * p.arrivals[dir] + .2f * p.pauses / p.samples);
            float score =
                .4f + preference + .7f * progress / d - d / 1600.f - .35f * p.exposed / p.samples - penalty(p.spot);
            std::pair<float, const Places::value_type *> candidate {score, &*it};
            for (auto& b : best) {
                if (candidate.first > b.first) {
                    std::swap(b, candidate);
                }
            }
        }
        for (auto& [score, entry] : best) {
            if (!entry) {
                break;
            }
            if (!reachable(entry->second.spot)) {
                ++rejected;
                continue;
            }
            recent[cursor++ % recent.size()] = entry->first;
            return entry->second.spot;
        }
        return {};
    }
} // namespace BotLearn
