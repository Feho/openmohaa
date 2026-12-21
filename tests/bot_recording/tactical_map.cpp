#include "playerbot_tactical_map.h"
#include <iostream>

#define CHECK(test)                                                      \
    do {                                                                 \
        if (!(test)) {                                                   \
            std::cerr << "Tactical map failure at " << __LINE__ << '\n'; \
            return 1;                                                    \
        }                                                                \
    } while (false)

int main()
{
    using namespace BotTacticalMap;
    // Every polygon is visited exactly once, including a short final stripe.
    for (int count = 1; count <= 257; ++count) {
        bool seen[257] {};
        for (int i = 0; i < count; ++i) {
            const int index = SurveyIndex(i, count);
            CHECK(index >= 0 && index < count && !seen[index]);
            seen[index] = true;
        }
    }
    Survey s;
    s.reach.fill(600);
    const Point p {-1, 21, 0};
    Cache       cache;
    cache.Offer(s.Best(p));
    CHECK(!cache.Count()); // exposed in all directions

    s.reach[3] = 50;
    auto c     = s.Best(p);
    CHECK(c.direction == 7 && c.rearCover && !c.lowCover);
    cache.Offer(c);

    s.low[1] = true;
    c        = s.Best({-18, 30, 0});
    CHECK(c.direction == 1 && c.lowCover && !c.rearCover);
    cache.Offer(c);
    CHECK(cache.Count() == 1);
    auto *best = cache.Next(p, 40);
    CHECK(best && best->direction == 1);
    CHECK(!cache.Next(p, 1));
    cache.Offer(s.Best({-18, 30, 100}));
    cache.Offer(s.Best({1, 21, 0}));
    CHECK(cache.Count() == 3);

    const auto *a = cache.Next(p, 40);
    const auto *b = cache.Next(p, 40);
    CHECK(a && b && a != b && a->stand.z == 0 && b->stand.z == 0);
    CHECK(cache.Next(p, 40) == a);

    for (int i = 0; i < 20000; ++i) {
        cache.Offer(s.Best({i * 128.f, 0, 0}));
    }
    CHECK(cache.Count() <= 4096);
    cache.Clear();
    CHECK(cache.Count() == 0 && !cache.Next(p, 100));
    // A sightline and a threat can have different bearings from the same post.
    Survey shelter;
    shelter.reach.fill(600);
    shelter.reach[4] = 50;
    shelter.reach[2] = 70;
    shelter.low[7]   = true;
    cache.Offer(shelter.Best({-64, 0, 0}));
    cache.Offer(shelter.Best({32, 0, 100})); // upstairs
    bool        crouch = true;
    const Point origin {};
    CHECK(cache.Cover(origin, {-400, 0, 82}, 144, crouch) && !crouch);
    CHECK(cache.Cover(origin, {-64, 400, 82}, 144, crouch) && !crouch);
    CHECK(cache.Cover(origin, {336, -400, 82}, 144, crouch) && crouch);
    CHECK(!cache.Cover(origin, {400, 0, 82}, 144, crouch));
    CHECK(!cache.Cover(origin, {-64, 0, 82}, 144, crouch));
    CHECK(!cache.Cover(origin, {-400, 0, 82}, 63, crouch));
    cache.Offer(shelter.Best({32, 0, 0}));
    const auto *near = cache.Cover(origin, {-400, 0, 82}, 144, crouch);
    CHECK(near && near->stand.x == 32 && !crouch);
    cache.Clear();
    CHECK(!cache.Cover(origin, {-400, 0, 82}, 144, crouch));
    return 0;
}
