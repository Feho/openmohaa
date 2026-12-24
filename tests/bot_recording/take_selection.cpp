#include "playerbot_take_selection.h"
#include <array>
#include <iostream>
#include <set>

using namespace BotPatrol;
#define CHECK(test)                                                        \
    do {                                                                   \
        if (!(test)) {                                                     \
            std::cerr << "Take selection failure at " << __LINE__ << '\n'; \
            return 1;                                                      \
        }                                                                  \
    } while (false)

struct Sample {
    int                  time;
    std::array<float, 3> origin;
    float                yaw        = 0;
    bool                 onGround   = true;
    bool                 wantCrouch = false;
};

int main()
{
    // Ten seconds of running along +x at 200 units per second
    std::vector<Sample> take;
    for (int time = 0; time <= 10000; time += 50) {
        take.push_back({
            time, {time * .2f, 0, 0},
             90
        });
    }
    auto entries = BuildEntries(take);
    CHECK(entries.size() == 6);
    CHECK(entries.front().sample == 0 && entries.back().time == 5000);
    CHECK(std::fabs(entries[2].speed - 200) < 1 && YawBetween(entries[2].moveYaw, 0) < 1);
    CHECK(entries[2].viewYaw == 90);

    // In the air from 1 s to 1.5 s: the entry waits for the landing
    for (auto& sample : take) {
        sample.onGround = sample.time < 1000 || sample.time >= 1500;
    }
    entries = BuildEntries(take);
    CHECK(entries[1].time == 1500);

    // The start stays an entry whatever its state
    take.front().onGround = false;
    CHECK(BuildEntries(take).front().sample == 0);

    // Hardly any travel left after the start
    std::vector<Sample> still;
    for (int time = 0; time <= 10000; time += 50) {
        still.push_back({
            time, {std::min(time * .2f, 300.f), 0, 0}
        });
    }
    CHECK(BuildEntries(still).size() == 1);

    // Duplicate times
    CHECK(BuildEntries(std::vector<Sample> {}).empty());
    entries = BuildEntries(std::vector<Sample> {
        {0, {0, 0, 0} },
        {0, {50, 0, 0}}
    });
    CHECK(entries.size() == 1 && entries[0].speed == 0);
    entries = BuildEntries(std::vector<Sample> {
        {0,   {0, 0, 0} },
        {0,   {0, 0, 0} },
        {200, {40, 0, 0}}
    });
    CHECK(std::fabs(entries[0].speed - 200) < 1);

    const auto at = [](float x, float y, float moveYaw, float speed = 200, bool crouched = false)
    {
        return EntryPoint {0, 0, x, y, 0, moveYaw, moveYaw, speed, crouched};
    };
    const EntryPose running {0, 0, 0, 0, 0, 200, false};
    const EntryPose standing {0, 0, 0, 0, 0, 0, false};

    // Each entry continues in the direction the bot arrives from, so only the turn back differs
    CHECK(EntryCost(running, at(300, 0, 0), 768) + .5f < EntryCost(running, at(-300, 0, 180), 768));
    CHECK(std::fabs(EntryCost(standing, at(300, 0, 0), 768) - EntryCost(standing, at(-300, 0, 180), 768)) < .001f);
    // Slightly behind but underfoot is no turn back
    CHECK(std::fabs(EntryCost(running, at(-20, 0, 0), 768) - EntryCost(running, at(20, 0, 0), 768)) < .001f);
    // Nearer is better, and an opposite take is worse
    CHECK(EntryCost(running, at(200, 0, 0), 768) < EntryCost(running, at(500, 0, 0), 768));
    CHECK(EntryCost(running, at(300, 0, 0), 768) < EntryCost(running, at(300, 0, 180), 768));
    // The direction of an entry that stands still is noise, its view is not
    EntryPoint  idle     = at(300, 0, 0, 0);
    const float idleCost = EntryCost(running, idle, 768);
    idle.moveYaw         = 135;
    CHECK(EntryCost(running, idle, 768) == idleCost);
    idle.viewYaw = 180;
    CHECK(EntryCost(running, idle, 768) > idleCost);

    // Angles wrap
    CHECK(std::fabs(YawBetween(179, -179) - 2) < .001f && std::fabs(YawBetween(-10, 730) - 20) < .001f);
    const EntryPose west {0, 0, 0, 179, 179, 200, false};
    CHECK(EntryCost(west, at(-300, 0, -179), 768) < .5f);

    CHECK(EntryCost(running, at(300, 0, 0, 200), 768) < EntryCost(running, at(300, 0, 0, 80), 768));
    CHECK(EntryCost(running, at(300, 0, 0), 768) < EntryCost(running, at(300, 0, 0, 200, true), 768));

    CHECK(std::isfinite(EntryCost(running, at(768, 0, 0), 768)));
    CHECK(std::isinf(EntryCost(running, at(769, 0, 0), 768)));
    CHECK(std::isinf(EntryCost(running, at(0, 0, 0), 0)));

    // Two tracks along the same corridor, 250 units/s, 100 ms between samples
    struct Point {
        float time;
        float origin[3];
    };

    const auto corridor = [](float from, float speed, float y, float z)
    {
        std::vector<Point> track;
        for (int i = 0; i <= 80; i++) {
            track.push_back({
                i * 100.f, {from + speed * i * .1f, y, z}
            });
        }
        return track;
    };
    const auto east = TrackFrom(corridor(0, 250, 0, 0), 0);
    CHECK(east.size() == 41 && east[1][0] == 50);
    CHECK(TrackFrom(corridor(0, 250, 0, 0), 4000).size() == 21 && TrackFrom(corridor(0, 250, 0, 0), 9000).empty());
    CHECK(TracksMeet(TrackFrom(corridor(2000, -250, 0, 0), 0), 0, east));
    CHECK(!TracksMeet(TrackFrom(corridor(2000, -250, 80, 0), 0), 0, east));
    CHECK(!TracksMeet(TrackFrom(corridor(2000, -250, 0, 200), 0), 0, east));
    // Following two seconds behind is fine, and so is passing once the other is gone
    CHECK(TracksMeet(east, 0, east) && !TracksMeet(east, 2000, east));
    CHECK(!TracksMeet(TrackFrom(corridor(2000, -250, 0, 0), 0), 20000, east));
    CHECK(!TracksMeet({}, 0, east) && !TracksMeet(east, 0, {}));

    unsigned   seed   = 1;
    const auto random = [&]()
    {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 8) / 16777216.f;
    };
    const float none = std::numeric_limits<float>::infinity();
    CHECK(RankEntries({}, 3, .2f, random).empty());
    CHECK(RankEntries({none, none}, 3, .2f, random).empty());
    CHECK(RankEntries({1, 2}, 0, .2f, random).empty());
    CHECK((RankEntries({3, none, 1, 2}, 9, 0, random) == std::vector<size_t> {2, 3, 0}));

    int bestFirst = 0;
    for (int i = 0; i < 1000; i++) {
        const auto ranked = RankEntries({.5f, none, .1f, 1.5f, 900.f}, 3, .2f, random);
        CHECK(ranked.size() == 3 && std::set<size_t>(ranked.begin(), ranked.end()).size() == 3);
        CHECK(std::find(ranked.begin(), ranked.end(), 1) == ranked.end());
        bestFirst += ranked[0] == 2;
    }
    CHECK(bestFirst > 750 && bestFirst < 1000);
    // Rounding at the end of the range still picks a valid entry
    CHECK(RankEntries({.1f, .2f}, 2, .2f, []() { return 1.f; }).size() == 2);

    return 0;
}
