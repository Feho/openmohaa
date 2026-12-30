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
    CHECK(ApproachCost(320, .05f, 1, false) < ApproachCost(192, .45f, 1, false));
    CHECK(ApproachCost(320, 0, 1, true) < ApproachCost(192, 0, 1, false));
    CHECK(ApproachCost(320, .6f, 1, true) > ApproachCost(192, 0, 1, false));
    CHECK(StageApproach(400, 210, 220, .3f, .15f));
    CHECK(!StageApproach(400, 210, 220, .3f, .5f));
    CHECK(!StageApproach(400, 300, 235, .3f, .1f));
    CHECK(!StageApproach(400, 310, 92, .3f, .1f));
    CHECK(!StageApproach(400, 210, 220, .05f, .01f));

    Search exposed;
    exposed.Begin(0, 500, false, false, 4);
    exposed.ConsiderRisk(.3f, 1);
    CHECK(exposed.action == Action::Pursue);
    exposed.ConsiderRisk(.3f, 1.65f);
    CHECK(exposed.action == Action::Flank);
    exposed.Issued(0, 150);
    CHECK(!exposed.Run());
    exposed.risk = .18f;
    CHECK(exposed.Run());
    exposed.viaCover = true;
    CHECK(!exposed.PauseAtCover(300, false));
    CHECK(exposed.PauseAtCover(400, true));
    CHECK(exposed.PauseAtCover(699, true));
    CHECK(!exposed.PauseAtCover(700, true));
    exposed.Blocked();
    CHECK(!exposed.PauseAtCover(750, true));
    CHECK(!exposed.viaCover && exposed.alternate);
    exposed.Advance(3500, Search::Lifetime, 145, true);
    CHECK(exposed.action == Action::Leave);

    Search coordinated;
    coordinated.Begin(100, 450, false, false, 4);
    CHECK(coordinated.CanCoordinate());
    coordinated.Hold(100);
    coordinated.Advance(1599, 1499, 0, false);
    CHECK(coordinated.action == Action::Hold);
    coordinated.Advance(1600, 1500, 0, false);
    CHECK(coordinated.action == Action::Leave);
    coordinated.Begin(2000, 450, false, false, 7);
    coordinated.AvoidUnsupportedFlank(2000, false);
    CHECK(coordinated.action == Action::Flank);
    coordinated.viaCover = true;
    CHECK(!coordinated.CanCoordinate());
    coordinated.AvoidUnsupportedFlank(2100, true);
    CHECK(coordinated.action == Action::Hold && !coordinated.viaCover);
    coordinated.Advance(2150, Search::Lifetime, 0, false);
    CHECK(coordinated.action == Action::Leave);

    Search window;
    window.Begin(100, 700, true, false, 3);
    CHECK(window.CanFlankWithSupport(700, false));
    CHECK(!window.CanFlankWithSupport(700, true));
    CHECK(!window.CanFlankWithSupport(1601, false));
    CHECK(!window.CanFlankWithSupport(100, false));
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
    injured.AvoidUnsupportedFlank(3100, true);
    CHECK(injured.action == Action::Relocate && !injured.CanCoordinate());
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

    Suppression fire;
    CHECK(!fire.ShouldDecide(1200, 1000) && fire.ShouldDecide(1250, 1000) && !fire.ShouldDecide(2100, 1000));
    fire.Decide(1000);
    CHECK(!fire.ShouldDecide(1300, 1000) && fire.ShouldDecide(1800, 1500));
    fire.Begin(1300, 0);
    CHECK(fire.Active() && fire.until == 2500);
    CHECK(fire.Advance(1300, 0) && fire.Advance(1500, 0));
    CHECK(!fire.Advance(1550, 0) && !fire.Advance(1750, 0) && fire.Advance(1800, 0));
    fire.End(2500);
    CHECK(!fire.Active() && !fire.firing && fire.Spent(1000) == 1200 && fire.Spent(3000) == 0);
    fire.End(2600);
    CHECK(fire.nextAt == 7500 && !fire.ShouldDecide(7400, 7000) && fire.ShouldDecide(7500, 7000));
    CHECK(Suppression::Chance(0, 1, true) == 0 && Suppression::Chance(1, 1, true) == 1);
    Repeek peek;
    CHECK(!peek.ShouldCheck(1000, 1000)); // Never saw anybody
    peek.Stand(1000, 0, 0, 0);
    peek.Stand(1100, 10, 0, 0);
    peek.Stand(1200, 20, 0, 0);
    CHECK(peek.previous.at == 1000 && peek.recent.at == 1200 && peek.recent.x == 20);
    CHECK(!Repeek::Usable(peek.recent, 4300));
    CHECK(peek.ShouldCheck(1350, 1300));
    peek.Checked(1350);
    CHECK(!peek.ShouldCheck(1400, 1300) && peek.ShouldCheck(1550, 1300));
    peek.Checked(1550);
    CHECK(!peek.ShouldCheck(3000, 1300));
    CHECK(Repeek::Pause(0, false, 1) == 300 && Repeek::Pause(1, false, 1) == 1000);
    CHECK(Repeek::Pause(.5f, true, 0) >= Repeek::Pause(.5f, false, 0) + 1000);
    peek.Begin(2000, 500, false);
    CHECK(!peek.Leave(2499, false) && !peek.Leave(2600, true) && peek.Leave(2700, false));
    CHECK(peek.Advance(2800, false, false, 0) && peek.Advance(3000, true, false, 0));
    CHECK(peek.stage == Repeek::Stage::Watch && peek.Advance(3999, true, true, 0));
    CHECK(!peek.Advance(4000, true, true, 0));
    peek.End(4000, false);
    CHECK(peek.SearchFrom(1300) == 4000 && !peek.ShouldCheck(4500, 1300) && peek.ShouldCheck(5000, 1300));
    peek.Begin(5000, 300, false);
    CHECK(!peek.Leave(9999, true) && peek.Leave(10000, true)); // A reload cannot hold it forever
    CHECK(!peek.Advance(10100, false, true, 0));                 // Blocked route
    peek.End(10100, false);
    CHECK(!peek.ShouldCheck(12000, 1300)); // Both attempts used
    peek.Seen();
    CHECK(peek.SearchFrom(12000) == 12000 && peek.attempts == 0);
    peek.Stand(12000, 0, 0, 0);
    CHECK(peek.ShouldCheck(12100, 12050));
    peek.Begin(12100, 300, false);
    peek.End(12200, true);
    CHECK(!peek.ShouldCheck(14000, 12050)); // Hit while hidden

    CHECK(Suppression::Chance(.4f, .5f, true) > Suppression::Chance(.4f, .5f, false));
}
