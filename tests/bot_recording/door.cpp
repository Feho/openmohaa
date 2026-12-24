#include "playerbot_door.h"
#include <iostream>

using namespace BotDoor;
#define CHECK(test)                                              \
    do {                                                         \
        if (!(test)) {                                           \
            std::cerr << "Door failure at " << __LINE__ << '\n'; \
            return 1;                                            \
        }                                                        \
    } while (false)

static bool Near(Point p, float x, float y)
{
    return std::fabs(p.x - x) < .1f && std::fabs(p.y - y) < .1f;
}

int main()
{
    // 56 units long along +x, 4 thick
    Leaf leaf {{100, 200}, 0, 0, -2, 56, 2};

    // From above to below, around the free edge
    auto detour = AroundLeaf(leaf, {120, 230}, {120, 170}, 15);
    CHECK(detour && Near(detour->around, 173, 219) && Near(detour->beyond, 173, 181));
    // Pressed between the leaf and a wall: no step toward the wall
    detour = AroundLeaf(leaf, {120, 217}, {120, 170}, 15);
    CHECK(detour && Near(detour->around, 173, 217));
    detour = AroundLeaf(leaf, {120, 170}, {120, 230}, 15);
    CHECK(detour && Near(detour->around, 173, 181) && Near(detour->beyond, 173, 219));

    // Same side, or a path that passes the free edge or the hinge by itself
    CHECK(!AroundLeaf(leaf, {120, 230}, {150, 220}, 15));
    CHECK(!AroundLeaf(leaf, {180, 230}, {180, 170}, 15));
    CHECK(!AroundLeaf(leaf, {70, 230}, {70, 170}, 15));

    // The leaf turned by a quarter, and one built toward negative y
    leaf.yaw = 90;
    detour   = AroundLeaf(leaf, {70, 220}, {130, 220}, 15);
    CHECK(detour && Near(detour->around, 81, 273) && Near(detour->beyond, 119, 273));
    leaf   = {{100, 200}, 0, -2, -56, 2, 0};
    detour = AroundLeaf(leaf, {70, 180}, {130, 180}, 15);
    CHECK(detour && Near(detour->around, 81, 127) && Near(detour->beyond, 119, 127));

    // The hull does not turn, so it needs more room beside a diagonal leaf
    leaf   = {{0, 0}, 45, 0, -2, 56, 2};
    detour = AroundLeaf(leaf, {0, 40}, {40, 0}, 15);
    CHECK(detour && std::fabs(std::hypot(detour->around.x - detour->beyond.x, detour->around.y - detour->beyond.y) - 50.4f) < .2f);
    return 0;
}
