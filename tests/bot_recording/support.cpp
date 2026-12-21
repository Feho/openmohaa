#include "playerbot_support.h"
#include <iostream>

#define CHECK(test)                                                      \
    do {                                                                 \
        if (!(test)) {                                                   \
            std::cerr << "Support failure at " << __LINE__ << std::endl; \
            return 1;                                                    \
        }                                                                \
    } while (false)

int main()
{
    using namespace BotSupport;
    CHECK(!CanHold(100, 0, 0));
    CHECK(!CanHold(-40, 40, 0));
    CHECK(!CanHold(-130, 0, 192));
    CHECK(CanHold(-200, 0, 0));
    CHECK(CanHold(160, -120, 0));

    Watch first, second;
    CHECK(!first.Offer(100, 4, false, false, true, false, 200));
    CHECK(first.Offer(100, 4, true, false, true, false, 200));
    CHECK(!first.Advance(299, true));
    CHECK(first.Advance(300, true));
    CHECK(!second.Offer(310, 4, true, false, true, first.Claimed(310, 4), 200));
    CHECK(!first.Claimed(310, 5));
    CHECK(!first.Offer(450, 4, true, false, true, false, 200));
    CHECK(!first.Advance(1500, true));
    CHECK(!first.Offer(1510, 4, true, false, true, false, 200));
    CHECK(second.Offer(1510, 4, false, true, true, first.Claimed(1510, 4), 200));
    CHECK(second.Advance(1710, true));
    CHECK(!second.Advance(1720, false));
    CHECK(!second.Claimed(1730, 4));
    CHECK(!second.Advance(1730, true));
    CHECK(first.Offer(5500, 4, false, false, false, false, 150));
    CHECK(first.Advance(5650, true));
    CHECK(!first.Advance(6400, true));
}
