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
    CHECK(plan.CanDuck(500, 300, 450, 2));
    CHECK(!plan.CanDuck(500, 0, 450, 2));
    CHECK(!plan.CanDuck(500, 450, 450, 2));
    CHECK(!plan.CanDuck(900, 300, 450, 2));
    CHECK(!plan.CanDuck(500, 300, 350, 2));
    CHECK(!plan.CanDuck(500, 300, 450, 0));
    plan.Begin(0);
    CHECK(!plan.CanDuck(500, 300, 450, 2));
    CHECK(plan.Active() && !plan.Holding());
    CHECK(!plan.Wants(10, 20, 0, 10, 500, false, true));
    CHECK(plan.Advance(300, false, false));
    CHECK(plan.Advance(500, true, false) && plan.Holding());
    CHECK(plan.Advance(1799, true, false));
    CHECK(!plan.Advance(1800, true, false));
    CHECK(!plan.Active());
    CHECK(!plan.CanDuck(2000, 1800, 450, 2));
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

    BotCover::Plan peek;
    peek.Begin(0);
    CHECK(peek.Advance(100, true, false));
    CHECK(!peek.CanPeek(449));
    CHECK(peek.CanPeek(450));
    peek.Peek(450);
    CHECK(peek.Exposing() && !peek.Holding());
    CHECK(!peek.Withdraw(1099, 449, false));
    CHECK(peek.Withdraw(1100, 449, false));
    CHECK(peek.Holding() && !peek.CanPeek(1200));
    CHECK(!peek.Advance(1600, true, false));

    for (bool unsafe : {true, false}) {
        BotCover::Plan interrupted;
        interrupted.Begin(0);
        CHECK(interrupted.Advance(50, true, false));
        interrupted.Peek(450);
        CHECK(interrupted.Withdraw(500, unsafe ? -1 : 480, unsafe));
        CHECK(interrupted.Holding());
        CHECK(!interrupted.Advance(550, true, true));
    }

    BotCover::Plan reload;
    reload.Begin(0);
    CHECK(reload.Advance(100, true, false));
    reload.Reload();
    CHECK(reload.Advance(2000, true, false));
    reload.Reload();
    CHECK(!reload.Advance(3600, true, false));
}
