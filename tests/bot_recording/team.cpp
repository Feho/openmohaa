#include "playerbot_team.h"
#include <iostream>

using namespace BotTeam;
#define CHECK(test)                                                   \
    do {                                                              \
        if (!(test)) {                                                \
            std::cerr << "Team failure at " << __LINE__ << std::endl; \
            return 1;                                                 \
        }                                                             \
    } while (false)

int main()
{
    CHECK(StrengthCaution({}, 3, 3) == 1);
    CHECK(StrengthCaution({}, 3, 4) > 1);
    CHECK(StrengthCaution({}, 5, 3) < 1);
    CHECK(StrengthCaution({Task::None, 1.65f}, 1, 4) == 1.65f);
    CHECK(StrengthCaution({Task::Defuse, 1, true}, 2, 4) == 1);
    Board board;
    Point enemy {-1, 770, 98};
    CHECK(!board.Share(1, 0, enemy, 100));
    CHECK(!board.Share(64, 1, enemy, 100));
    CHECK(board.Share(0, 1, enemy, 100));
    CHECK(!board.Share(0, 1, {}, 800));
    CHECK(!board.Hear(2, 1, 0, 999));
    CHECK(!board.Hear(0, 1, 0, 1000));
    CHECK(!board.Hear(2, 2, 0, 1000));
    CHECK(!board.Hear(2, 0, 0, 1000));
    auto report = board.Hear(2, 1, 0, 1000);
    CHECK(report && report->area.x == -192 && report->area.y == 960 && report->area.z == 64);
    CHECK(!board.Hear(2, 1, 1000, 1300));
    CHECK(!board.Hear(2, 1, 0, 4000));
    CHECK(board.Share(0, 1, enemy, 6000));
    board.Reserve(0, 1, enemy, true, 6000);
    auto count = [&](int slot, int team, int now)
    {
        int n = 0;
        board.Routes(slot, team, now, [&](const Member& m) { n += m.objective ? 2 : 1; });
        return n;
    };
    CHECK(count(0, 1, 6100) == 0 && count(2, 2, 6100) == 0 && count(2, 0, 6100) == 0);
    CHECK(count(1, 1, 6100) == 2 && count(1, 1, 7500) == 0);
    board.Release(0);
    CHECK(count(1, 1, 6300) == 0);
    CHECK(board.Hear(2, 1, 0, 7000));
    board.Reserve(0, 1, {}, false, 7100);
    CHECK(count(1, 1, 7200) == 1);
    board.Renew(0, 8000);
    CHECK(count(1, 1, 9000) == 1);
    board.Renew(0, 9500);
    CHECK(count(1, 1, 9501) == 0);
    board.Reserve(0, 1, {}, false, 9600);
    board.Leave(0);
    CHECK(!board.Hear(2, 1, 0, 9700) && count(1, 1, 9700) == 0);

    const Point east {1, 0, 0}, north {0, 1, 0};
    board.Reserve(0, 1, {}, false, 10000, east);
    CHECK(board.Spacing(1, 1, 10000, {}) == .7f);
    CHECK(board.Spacing(1, 1, 10000, {128, 0, 0}) < .7f);
    CHECK(board.Spacing(1, 1, 10000, {128, 0, 0}) > 0);
    CHECK(board.Spacing(1, 1, 10000, {256, 0, 0}) == 0);
    CHECK(board.Spacing(1, 1, 10000, {0, 0, 96}) == 0);
    CHECK(board.Spacing(1, 0, 10000, {}) == 0 && board.Spacing(0, 1, 10000, {}) == 0);
    CHECK(board.SectorTaken(1, 1, 10000, {64, 0, 0}, north));
    CHECK(board.SectorTaken(1, 1, 10000, {128, 0, 0}, {2, .5f, 1}));
    CHECK(!board.SectorTaken(1, 1, 10000, {128, 0, 0}, north));
    CHECK(!board.SectorTaken(1, 1, 10000, {128, 0, 0}, {-1, 0, 0}));
    CHECK(!board.SectorTaken(1, 1, 10000, {320, 0, 0}, east));
    CHECK(!board.SectorTaken(1, 1, 10000, {0, 0, 96}, east));
    CHECK(!board.SectorTaken(0, 1, 10000, {}, east));
    CHECK(!board.SectorTaken(1, 2, 10000, {}, east));
    CHECK(!board.SectorTaken(1, 0, 10000, {}, east));
    CHECK(!board.SectorTaken(1, 1, 11500, {}, east));
    board.Reserve(0, 1, {}, false, 12000); // Switching to patrol clears the previous sector.
    CHECK(!board.SectorTaken(1, 1, 12000, {128, 0, 0}, east));
    CHECK(board.SectorTaken(1, 1, 12000, {}, east));
    board.Release(0);
    CHECK(!board.SectorTaken(1, 1, 12000, {}, east) && board.Spacing(1, 1, 12000, {}) == 0);

    auto policy = [](Mode mode, bool attacker, bool planted, Task order = Task::None)
    {
        return Decide(mode, false, false, 4, true, true, attacker, planted, order);
    };
    CHECK(policy(Mode::Solo, true, true, Task::Guard).task == Task::None);
    CHECK(policy(Mode::Team, true, true).task == Task::None);
    CHECK(policy(Mode::Team, true, false, Task::Plant).task == Task::Plant);
    CHECK(policy(Mode::Team, false, true, Task::Defuse).urgent);
    CHECK(policy(Mode::Round, false, false, Task::Guard).task == Task::Guard);
    CHECK(Decide(Mode::Team, false, false, 3, false, false, false, false, Task::Plant).task == Task::None);
    CHECK(policy(Mode::Round, false, false).caution > 1);
    CHECK(
        Decide(Mode::Round, false, false, 1, false, false, false, false, Task::None).caution
        > policy(Mode::Round, false, false).caution
    );
    CHECK(Decide(Mode::Team, true, true, 3, false, false, false, false, Task::None).caution < 1);
    CHECK(Decide(Mode::Objective, false, true, 2, false, true, true, false, Task::None).task == Task::None);
    CHECK(policy(Mode::Objective, true, false).task == Task::Plant);
    CHECK(policy(Mode::Objective, true, true).task == Task::Guard);
    CHECK(policy(Mode::Objective, false, false).task == Task::Guard);
    CHECK(policy(Mode::Objective, false, true).task == Task::Defuse && policy(Mode::Objective, false, true).urgent);
    CHECK(policy(Mode::Tow, false, false).task == Task::Advance);
    CHECK(policy(Mode::Liberation, false, false).task == Task::Rescue);
    CHECK(policy(Mode::Liberation, false, false, Task::Guard).task == Task::Guard);
    std::cout << sizeof(Board) << " bytes shared\n";
}
