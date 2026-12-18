#include "playerbot_tactics.h"
#include <iostream>

using namespace BotTactics;
#define CHECK(test)                                                      \
    do {                                                                 \
        if (!(test)) {                                                   \
            std::cerr << "Tactics failure at " << __LINE__ << std::endl; \
            return 1;                                                    \
        }                                                                \
    } while (false)

int main()
{
    Search window;
    window.Begin(100, 700, true, false, 3);
    window.Advance(1450, 1400, 0, false);
    CHECK(window.action == Action::Hold);
    window.Advance(1500, 1450, 0, false);
    CHECK(window.action == Action::Leave);

    Search flank;
    flank.Begin(0, 700, false, false, 7);
    CHECK(flank.action == Action::Flank && flank.side == -1);
    flank.Blocked();
    CHECK(flank.side == 1 && flank.alternate);
    flank.Issued(0, 300);
    flank.Advance(500, 500, 250, true);
    flank.Advance(1300, 1300, 248, true);
    CHECK(flank.action == Action::Flank);
    flank.Advance(1400, 1400, 248, true);
    CHECK(flank.action == Action::Leave);

    Search chase;
    chase.Begin(0, 350, false, false, 4);
    CHECK(chase.action == Action::Pursue);
    chase.Issued(0, 350);
    chase.Advance(500, 500, 180, false);
    CHECK(chase.action == Action::Flank && chase.alternate);
    chase.Issued(500, 240);
    chase.Advance(800, 800, 45, false);
    CHECK(chase.action == Action::Hold);
    chase.Advance(1450, 1450, 45, false);
    CHECK(chase.action == Action::Leave);

    Search injured;
    injured.Begin(3100, 800, true, true, 0);
    CHECK(injured.action == Action::Relocate);
    injured.Issued(3100, 500);
    injured.Advance(3500, 3500, 300, true);
    CHECK(injured.action == Action::Leave);

    Search bait;
    bait.Begin(100, 300, false, false, 1);
    CHECK(bait.action == Action::Feint);
    bait.Issued(100, 96);
    bait.Advance(600, 550, 60, true);
    CHECK(bait.action == Action::Hold);
    bait.Advance(1250, 1200, 60, false);
    CHECK(bait.action == Action::Leave);

    CHECK(RunToSound(false, false, 600));
    CHECK(!RunToSound(true, false, 400));
    CHECK(!RunToSound(true, true, 250));
    CHECK(RunToSound(true, true, 400));
}
