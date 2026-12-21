#include "playerbot_spatial_budget.h"
#include <iostream>
#include <limits>

using namespace BotSpatial;
#define CHECK(test)                                                 \
    do {                                                            \
        if (!(test)) {                                              \
            std::cerr << "Spatial failure at " << __LINE__ << '\n'; \
            return 1;                                               \
        }                                                           \
    } while (false)

int main()
{
    QueryBudget budget;
    CHECK(budget.TryReserve(1, TraceBudget - 8));
    CHECK(!budget.TryReserve(1, 9));
    CHECK(!budget.TryReserve(1, std::numeric_limits<unsigned>::max()));
    CHECK(budget.TryReserve(1, 8));
    CHECK(!budget.TryReserve(1, 1));
    for (unsigned i = 0; i <= TraceBudget; ++i) {
        budget.RecordTrace(1);
    }
    budget.RecordPath(1);
    CHECK(budget.GetStats().deferred == 3);
    CHECK(budget.GetStats().reserved == TraceBudget);

    // A movement query can be the first call of a new frame.
    budget.RecordPath(2);
    budget.RecordPath(2);
    budget.RecordTrace(2);
    CHECK(budget.TryReserve(2, TraceBudget));
    CHECK(!budget.TryReserve(2, 1));
    auto stats = budget.GetStats();
    CHECK(stats.traces == TraceBudget + 2 && stats.peakTraces == TraceBudget + 1);
    CHECK(stats.paths == 3 && stats.peakPaths == 2);
    CHECK(stats.reserved == 2 * TraceBudget && stats.deferred == 4);

    budget = {};
    CHECK(budget.GetStats().traces == 0 && budget.GetStats().paths == 0);
    CHECK(budget.TryReserve(2, TraceBudget));
    return 0;
}
