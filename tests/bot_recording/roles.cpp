#include "playerbot_roles.h"
#include <iostream>

using namespace BotTeam;
#define CHECK(test)                                              \
    do {                                                         \
        if (!(test)) {                                           \
            std::cerr << "Role failure at " << __LINE__ << '\n'; \
            return 1;                                            \
        }                                                        \
    } while (false)

int main()
{
    Board       board;
    Roles       roles;
    const Point seen {390, 51, 10};
    CHECK(board.Share(0, 1, seen, 100));
    CHECK(!board.Hear(1, 1, 0, 999));
    const auto heard = board.Hear(1, 1, 0, 1000);
    CHECK(heard);
    Inbox inbox;
    inbox.Receive(*heard);
    inbox.Receive({
        {1024, 1024, 64},
        1100
    });
    CHECK(inbox.Latest(seen, 1200).ready == 1000);
    CHECK(!inbox.Latest(seen, 4000).ready);
    CHECK(!inbox.Latest(seen, 999).ready);
    Roles covering;
    CHECK(covering.ClaimSearch(0, 1, board.Sent(0), seen, 999, false) == Role::None);
    CHECK(covering.ClaimSearch(0, 1, board.Sent(0), seen, 1000, false) == Role::Hold);
    CHECK(covering.ClaimSearch(1, 1, inbox.Latest(seen, 1200), seen, 1200, true) == Role::Flank);
    CHECK(roles.ClaimSearch(1, 1, *heard, seen, 999, true) == Role::None);
    CHECK(roles.ClaimSearch(1, 1, *heard, seen, 4000, true) == Role::None);
    CHECK(roles.ClaimSearch(1, 1, {}, seen, 1200, true) == Role::None);
    CHECK(roles.ClaimSearch(1, 0, *heard, seen, 1200, true) == Role::None);
    CHECK(roles.ClaimSearch(64, 1, *heard, seen, 1200, true) == Role::None);
    CHECK(roles.ClaimSearch(1, 1, *heard, {10, 51, 10}, 1200, true) == Role::None);
    CHECK(roles.ClaimSearch(1, 1, *heard, {390, 51, 180}, 1200, true) == Role::None);
    CHECK(roles.ClaimSearch(1, 1, *heard, seen, 1200, true) == Role::Hold);
    CHECK(roles.ClaimSearch(2, 1, *heard, seen, 1250, false) == Role::None);
    CHECK(roles.ClaimSearch(2, 1, *heard, seen, 1300, true) == Role::Flank);
    CHECK(roles.ClaimSearch(3, 1, *heard, seen, 1300, true) == Role::None);
    CHECK(roles.ClaimSearch(4, 2, *heard, seen, 1300, true) == Role::Hold);
    roles.Leave(2);
    CHECK(roles.ClaimSearch(3, 1, *heard, seen, 1350, true) == Role::Flank);
    CHECK(roles.ClaimSearch(1, 1, *heard, seen, 2699, true) == Role::Hold);
    CHECK(roles.ClaimSearch(5, 1, *heard, seen, 2700, true) == Role::Hold);
    roles.Leave(3);
    roles.Leave(5);
    CHECK(roles.ClaimSearch(6, 1, *heard, seen, 2750, false) == Role::Hold);
    return 0;
}
