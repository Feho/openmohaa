#include "playerbot_cover_query.h"
#include "playerbot_spatial_budget.h"
#include <iostream>

using namespace BotCover;
#define CHECK(test)                                               \
    do {                                                          \
        if (!(test)) {                                            \
            std::cerr << "Cover failure at " << __LINE__ << '\n'; \
            return 1;                                             \
        }                                                         \
    } while (false)

struct Geometry {
    BotSpatial::QueryBudget budget;
    int                     frame = 1, calls = 0;
    bool                    clear = true, standingHead = true, standingTorso = true, lowHead = true, lowTorso = true;

    bool canStand = true, left = true, right = true, over = true;

    bool CanStand()
    {
        ++calls;
        return canStand;
    }

    bool CanLook(int side)
    {
        calls += side ? 2 : 1;
        return side ? (side > 0 ? right : left) : over;
    }

    bool Reserve(unsigned n) { return budget.TryReserve(frame, n); }

    bool Reachable()
    {
        ++calls;
        return clear;
    }

    bool Hidden(bool duck, bool head)
    {
        ++calls;
        return duck ? (head ? lowHead : lowTorso) : (head ? standingHead : standingTorso);
    }
};

int main()
{
    Geometry probe;
    bool     duck = true;
    CHECK(Evaluate(probe, duck) == Result::Found && !duck);
    probe.standingHead = false;
    CHECK(Evaluate(probe, duck) == Result::Found && duck);
    probe.lowTorso = false;
    CHECK(!Protected(probe, duck));
    CHECK(Evaluate(probe, duck) == Result::None);
    probe.standingHead  = true;
    probe.standingTorso = false;
    CHECK(Evaluate(probe, duck) == Result::None);
    probe.standingTorso = true;
    probe.clear         = false;
    CHECK(Evaluate(probe, duck) == Result::None);
    ++probe.frame;
    CHECK(probe.Reserve(BotSpatial::TraceBudget - 7));
    probe.clear = true;
    probe.calls = 0;
    CHECK(Evaluate(probe, duck) == Result::Deferred && !probe.calls);
    ++probe.frame;
    CHECK(Evaluate(probe, duck) == Result::Found && !duck);
    Geometry peek;
    int      lean = -1;
    CHECK(EvaluatePeek(peek, false, lean) == Result::Found && lean == -1);
    peek.left  = false;
    peek.calls = 0;
    CHECK(EvaluatePeek(peek, false, lean) == Result::Found && lean == 1);
    CHECK(peek.calls == 7);
    peek.right = false;
    CHECK(EvaluatePeek(peek, false, lean) == Result::None && lean == 1);
    peek.calls = 0;
    CHECK(EvaluatePeek(peek, true, lean) == Result::Found && lean == 0);
    CHECK(peek.calls == 4);
    peek.over = false;
    CHECK(EvaluatePeek(peek, true, lean) == Result::None);
    peek.over     = true;
    peek.canStand = false;
    CHECK(EvaluatePeek(peek, true, lean) == Result::None);
    peek.canStand = true;
    peek.lowTorso = false;
    CHECK(EvaluatePeek(peek, true, lean) == Result::None);
    ++peek.frame;
    CHECK(peek.Reserve(BotSpatial::TraceBudget - 6));
    peek.calls = 0;
    CHECK(EvaluatePeek(peek, false, lean) == Result::Deferred && !peek.calls);
    return 0;
}
