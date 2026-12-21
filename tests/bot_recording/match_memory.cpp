#include "playerbot_match_memory.h"
#include <iostream>

using namespace BotBeliefs;
#define CHECK(test)                                                           \
    do {                                                                      \
        if (!(test)) {                                                        \
            std::cerr << "Match memory failure at " << __LINE__ << std::endl; \
            return 1;                                                         \
        }                                                                     \
    } while (false)

int main()
{
    MatchMemory bot, other;
    const Point start {0, 0, 0}, street {512, 0, 0}, end {1024, 0, 0};
    bot.Hurt(street, 100, false);
    bot.Hurt(street, 200, false);
    CHECK(bot.Risk(start, end, 200) <= .12f);
    bot.Hurt(street, 300, true);
    CHECK(bot.Risk(start, end, 300) == .45f);
    CHECK(other.Risk(start, end, 300) == 0);
    CHECK(bot.Risk(start, {0, 1024, 0}, 300) == 0);
    CHECK(bot.Risk({0, 0, 128}, {1024, 0, 128}, 300) == 0);
    CHECK(bot.Risk(start, street, 5300) > .4f);
    bot.Hurt({504, 24, 0}, 5300, true);
    CHECK(bot.Risk(start, end, 5300) == .85f);
    CHECK(bot.Risk(start, end, 100000) < .3f);
    CHECK(bot.Risk(start, end, 125300) == 0);

    // A round travelling west gives a temporary bearing to the east.
    MatchMemory directional;
    directional.Hurt(start, 100, false, {-30, 0, 10});
    const float forward = directional.Risk(start, end, 100);
    CHECK(forward > .12f && forward < .2f);
    CHECK(directional.Risk(start, {-512, 0, 0}, 100) == .12f);
    CHECK(directional.Risk(start, {0, 512, 0}, 100) == .12f);
    CHECK(directional.Risk({320, -200, 0}, {320, 200, 0}, 100) == forward);
    CHECK(directional.Risk({320, -200, 128}, {320, 200, 128}, 100) == 0);
    CHECK(directional.Risk({600, 0, 0}, end, 100) == 0);
    CHECK(directional.Risk(start, end, 50) == 0);
    CHECK(directional.Risk(start, end, 1000) < forward);
    CHECK(directional.Risk(street, start, 12100) == directional.Risk(start, start, 12100));
    CHECK(directional.Risk(start, start, 12100) > 0);
    directional.Hurt(start, 200, false, {0, -1, 0});
    CHECK(directional.Risk(start, end, 200) < forward); // same burst
    directional.Hurt(start, 300, true, {0, -1, 0});
    CHECK(directional.Risk(start, end, 300) == .45f);
    CHECK(directional.Risk(start, {0, 512, 0}, 300) > .45f);
    directional.EndMatch();
    CHECK(directional.Risk(start, {0, 512, 0}, 300) == 0);

    const Point ray {1, 0, 0};
    auto        glance = [&](int now)
    {
        return bot.Glance(start, ray, 800, now);
    };
    for (int t = 0; t <= 5000; t += 50) {
        CHECK(!bot.See(4, street, t));
    }
    CHECK(!bot.See(5, street, 8000));
    CHECK(glance(8000) == 0);
    CHECK(bot.See(4, street, 8100));
    CHECK(glance(8100) > 0);
    CHECK(bot.Glance(start, ray, 400, 8100) == 0);
    CHECK(bot.Glance(start, {0, 1, 0}, 800, 8100) == 0);
    CHECK(glance(65000) == 0);
    bot.Forget(4);
    CHECK(glance(8200) == 0);
    CHECK(bot.Risk(start, end, 8200) > 0);
    CHECK(!bot.See(4, street, 12000));
    CHECK(glance(12000) == 0);
    CHECK(bot.See(5, street, 13000));
    CHECK(glance(13000) > 0);
    auto switched = bot;
    switched.Forget(1, true);
    CHECK(switched.Risk(start, end, 13000) > 0 && switched.Glance(start, ray, 800, 13000) == 0);
    bot.EndMatch();
    bot.Hurt(street, 14000, true);
    CHECK(!bot.See(5, street, 17000));
    CHECK(!bot.See(5, street, 21000));
    CHECK(bot.Risk(start, end, 21000) == 0 && glance(21000) == 0);

    for (int i = 0; i < 32; ++i) {
        Point p {512, float(i * 512), 0};
        other.Hurt(p, i, true);
        other.See(i, p, i);
    }
    CHECK(other.Risk(start, end, 100) == 0);
    CHECK(!other.See(0, street, 4000));
    CHECK(other.See(31, {512, 31 * 512, 0}, 4000));
    std::cout << sizeof(MatchMemory) << " bytes per bot\n";
}
