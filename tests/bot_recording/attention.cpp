#include "playerbot_attention.h"
#include "playerbot_combat_model.h"
#include "playerbot_container.h"
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace BotCapture;
using namespace BotLearn;
#define CHECK(x)                                            \
    do {                                                    \
        if (!(x)) {                                         \
            std::cerr << "Failure at " << __LINE__ << '\n'; \
            std::exit(1);                                   \
        }                                                   \
    } while (false)

static Window Travel(bool run, bool sound)
{
    Window w;
    w.session       = {1, Source::Human};
    w.context.rules = 42;
    w.actors        = {Source::Human, Source::Human};
    for (int i = 0; i < 80; ++i) {
        Record r;
        r.time = i * 250;
        if (sound && i % 4 == 0) {
            r.kind     = Kind::Sound;
            r.source   = 2;
            r.relation = Relation::Enemy;
            w.records.push_back(r);
        }
        r.source           = 1;
        r.kind             = Kind::Sample;
        r.state.forward    = 127;
        r.state.grounded   = true;
        r.state.buttons    = run ? 4 : 0;
        r.state.velocity.x = r.state.expectedSpeed = run ? 250 : 150;
        r.state.origin.x                           = i * r.state.velocity.x * .25f;
        w.records.push_back(r);
    }
    return w;
}

static Model Train(bool run)
{
    Learner learner;
    learner.candidate.rules = 42;
    auto patrol = Travel(run, false), sound = Travel(!run, true);
    for (int i = 1; i <= 4; ++i) {
        patrol.session.key = sound.session.key = i;
        learner.Accumulate(patrol);
        learner.Merge(0);
        learner.Accumulate(patrol);
        learner.Accumulate(sound);
        learner.Disconnect(i);
        auto& p = learner.candidate.pace[0];
        CHECK(p.sessions == unsigned(i) && p.walk + p.run == i * 64);
        if (i == 1) {
            CHECK(p.Confidence() < .25f);
        }
    }
    Model m;
    CHECK(Decode(Encode(learner.candidate), 42, m));
    CHECK(m.pace[0].WalkShare() == !run && m.pace[1].WalkShare() == run);
    CHECK(m.pace[0].Confidence() > .85f);
    m.Decay(86400000);
    CHECK(m.pace[0].recentWalk + m.pace[0].recentRun == 128);
    return m;
}

int main()
{
    auto a = Personality::Build("Scout", 1), b = Personality::Build("Scout", 1);
    CHECK(
        a.profile == b.profile && a.initiative == b.initiative && a.caution == b.caution
        && a.concentration == b.concentration
    );
    CHECK(a.profile != Personality::Build("Scout", 2).profile);
    CHECK(a.initiative != Personality::Build("Ranger", 1).initiative);
    Attention attention;
    CHECK(attention.Hesitation(0, false, false) == 0);
    CHECK(attention.SpotScale(true, a.concentration) < attention.SpotScale(false, a.concentration));
    CHECK(attention.Hesitation(100, true, true) > 100 && attention.TrackingLag(100) > 35);
    attention.Stimulus(100, 1);
    CHECK(attention.stress == 1);
    attention.Advance(2100);
    CHECK(attention.stress > .7f && attention.stress < .8f);
    attention.Advance(10000);
    CHECK(attention.stress == 0 && !attention.TrackingLag(10000));
    attention.Hesitation(11000, true, true);
    attention.Advance(0);
    CHECK(!attention.stress && !attention.TrackingLag(0));

    auto w = Travel(false, false);
    auto s = w.records[0].state;
    CHECK(ObservedPace(s) == Pace::Walk);
    s.buttons       = 4;
    s.expectedSpeed = 250;
    CHECK(ObservedPace(s) == Pace::Generic);
    s.velocity.x = 250;
    CHECK(ObservedPace(s) == Pace::Run);
    for (int i = 0; i < 9; ++i) {
        State t = s;
        switch (i) {
        case 0:
            t.stance = 1;
            break;
        case 1:
            t.forward = 0;
            break;
        case 2:
            t.grounded = false;
            break;
        case 3:
            t.up = 127;
            break;
        case 4:
            t.velocity.x = 0;
            break;
        case 5:
            t.expectedSpeed = 0;
            break;
        case 6:
            t.velocity.x = std::numeric_limits<float>::quiet_NaN();
            break;
        case 7:
            t.buttons |= 1;
            break;
        case 8:
            t.reloading = true;
            break;
        }
        CHECK(ObservedPace(t) == Pace::Generic);
    }
    w.records[0].owned = false;
    w.records.resize(1);
    CHECK(ExtractEpisodes(w).empty());
    auto walking = Train(false), running = Train(true);
    int  walks = 0, runs = 0;
    for (int i = 0; i < 100; ++i) {
        PaceChoice choice;
        choice.Choose(0, false, walking.pace[0], a.caution, i / 100.f, .5f);
        walks += choice.value == Pace::Walk;
        CHECK(!choice.Due(2399, false) && choice.Due(2400, false) && choice.Due(1, true));
        choice.Choose(0, false, running.pace[0], a.caution, i / 100.f, .5f);
        runs += choice.value == Pace::Run;
    }
    CHECK(walks == runs && walks > 85);
    PaceChoice empty;
    empty.Choose(0, false, {}, a.caution, 0, 0);
    CHECK(empty.value == Pace::Generic);
    // A pre-pace model has only the required metadata, distributions and manifest.
    BotRecording::Writer meta, rows, manifest;
    meta.Put(42, 8);
    meta.Put(1, 1);
    manifest.Put(9, 8);
    manifest.Put(0, 8);
    manifest.Put(0, 1);
    auto legacy = BotRecording::WriteContainer(
        3,
        {
            {1, 1, meta    },
            {7, 0, rows    },
            {9, 1, manifest}
    }
    );
    CHECK(Decode(legacy, 42, running) && !running.pace[0].Confidence() && !running.pace[1].Confidence());
    auto malformed = BotRecording::WriteContainer(
        3,
        {
            {1, 1, meta},
            {5, 2, rows, true},
            {7, 0, rows},
            {9, 1, manifest}
    }
    );
    CHECK(!Decode(malformed, 42, running));

    walking.pace[0].recentWalk = 999;
    CHECK(!Decode(Encode(walking), 42, running));
    walking.pace[0].walk = std::numeric_limits<float>::infinity();
    CHECK(!Decode(Encode(walking), 42, running));
    std::cout << walks << " walks and " << runs << " runs per 100 matched choices\n";
}
