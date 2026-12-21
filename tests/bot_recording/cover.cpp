#include "playerbot_cover.h"
#include <iostream>

#define CHECK(test)                                                    \
    do {                                                               \
        if (!(test)) {                                                 \
            std::cerr << "Cover failure at " << __LINE__ << std::endl; \
            return 1;                                                  \
        }                                                              \
    } while (false)

int main()
{
    BotCover::Plan plan;
    CHECK(!plan.Wants(0, 0, 0, 10, 500, true, true));
    CHECK(!plan.Wants(0, 20, 0, 10, 90, true, true));
    CHECK(plan.Wants(0, 20, 10, 10, 500, false, false));
    CHECK(plan.Wants(0, 100, 0, 10, 500, false, false));
    CHECK(!plan.Wants(0, 100, -1, 10, 500, false, true));
    CHECK(!plan.Wants(0, 100, 2, 10, 500, false, false));
    CHECK(plan.Wants(0, 100, 2, 10, 500, false, true));
    CHECK(plan.Wants(0, 60, 10, 10, 500, false, true));
    CHECK(!plan.Wants(0, 100, 10, 10, 900, false, true));
    CHECK(plan.Wants(0, 100, 10, 10, 900, true, true));
    CHECK(!plan.Wants(0, 100, 10, 10, 500, true, true));

    CHECK(!plan.Wants(0, 100, 0, 0, 500, false, true));
    CHECK(!plan.Wants(0, 100, 2, 5, 500, false, true));
    CHECK(plan.Wants(0, 100, 6, 30, 500, false, true));
    plan.Begin(0);
    CHECK(plan.Active() && !plan.Holding());
    CHECK(!plan.Wants(10, 20, 0, 10, 500, false, true));
    CHECK(plan.Advance(300, false, false));
    CHECK(plan.Advance(500, true, false) && plan.Holding());
    CHECK(plan.Advance(1799, true, false));
    CHECK(!plan.Advance(1800, true, false));
    CHECK(!plan.Active());
    CHECK(!plan.Wants(4799, 20, 0, 10, 500, false, true));
    CHECK(plan.Wants(4800, 20, 0, 10, 500, false, true));

    // Repeated requests cannot extend a stalled approach.
    plan.Begin(4800);
    plan.Begin(5700);
    CHECK(!plan.Advance(6300, false, false));
    plan.Begin(9300);
    CHECK(!plan.Advance(9400, true, true));
    plan.Begin(12400);
    CHECK(plan.Advance(12500, true, false));
    CHECK(!plan.Advance(12600, false, false));

    BotCover::Plan failed;
    failed.Cancel(100);
    CHECK(!failed.Wants(3099, 10, 0, 10, 500, false, true));
    CHECK(failed.Wants(3100, 10, 0, 10, 500, false, true));
}
