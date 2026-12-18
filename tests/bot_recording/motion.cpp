#include "playerbot_combat_motion.h"
#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace BotLearn;
#define CHECK(test)                                                     \
    do {                                                                \
        if (!(test)) {                                                  \
            std::cerr << "Motion failure at " << __LINE__ << std::endl; \
            std::exit(1);                                               \
        }                                                               \
    } while (false)

struct Fixture {
    Model       model;
    Motion      motion;
    Query       query;
    MotionFrame frame {0, 50, 0, 0, 0, 0, 320, true};
    uint32_t    seed    = 1;
    bool        blocked = false;
    int         traces  = 0;
    Sight       sight;

    Fixture(Action action, Phase phase = Phase::Exposure, bool clip = true)
    {
        model.rules = 42;
        Key   key {4, 123, phase};
        auto& b                 = model.buckets[key];
        b.total[size_t(action)] = b.squares = b.quality = 1000;
        b.sessions                                      = 50;
        Gesture g;
        g.target         = true;
        g.key            = {action, phase, key.family};
        g.weapon         = key.weapon;
        g.features.known = Features::Range | Features::Bearing;
        g.features.range = 400;
        g.steps.resize(5);
        for (int i = 0; i < 5; i++) {
            auto& s = g.steps[i];
            s.ms    = i * 50;
            if (action == Action::Retreat) {
                s.along = -8 * i;
            }
            if (action == Action::Strafe) {
                s.lateral = 8 * i;
            }
        }
        if (action == Action::Reload) {
            g.steps[2].reloading = true;
        }
        if (action == Action::Strafe || action == Action::Fire) {
            auto& s = g.steps[1];
            s.yaw   = 5;
            s.lean  = 8;
            s.held = s.pressed  = 33;
            g.steps[2].held     = 33;
            g.steps[3].released = 33;
        }
        query        = {g.key, g.features, model.rules, g.weapon};
        query.target = true;
        if (clip) {
            CHECK(model.gestures.Insert(42, g));
        }
    }

    MotionRequest Tick(int now, MotionControl control = {true, false, false, false, false, false})
    {
        frame.now = now;
        if (!control.Permitted()) {
            motion.Interrupt();
            return {};
        }
        return motion.Advance(
            model,
            query,
            frame,
            seed,
            [&](const Step&, const Step&, bool)
            {
                ++traces;
                return !blocked;
            },
            sight
        );
    }
};

static void Interruptions()
{
    for (auto control : {
             MotionControl {false, false, false, false, false, false}, // death
             MotionControl {true,  true,  false, false, false, false}, // grenade
             MotionControl {true,  false, false, false, true,  false}, // script
             MotionControl {true,  false, true,  false, false, false}
    }) {
        Fixture f(Action::Strafe);
        CHECK(f.Tick(0).id);
        auto moving = f.Tick(50);
        CHECK(moving.id && moving.step.lateral * moving.step.yaw > 0 && moving.step.lean * moving.step.lateral > 0);
        CHECK(moving.step.held == (moving.step.lateral > 0 ? 33 : 17));
        auto released = f.Tick(100, control);
        CHECK(!released.id && !released.step.held && !released.step.lateral && !f.motion.Active());
        CHECK(!f.Tick(150).id);
    }
    Fixture blocked(Action::Retreat);
    CHECK(blocked.Tick(0).id && blocked.Tick(50).step.along < 0);
    blocked.blocked = true;
    CHECK(!blocked.Tick(100).id && !blocked.motion.Active());
    CHECK(blocked.traces == 7);
    Fixture stale(Action::Strafe);
    CHECK(stale.Tick(0).id);
    stale.frame.visible = false;
    CHECK(!stale.Tick(50).id);
    Fixture empty(Action::Retreat, Phase::Exposure, false);
    CHECK(!empty.Tick(0).id && !empty.traces);
}

static void Equipment()
{
    Fixture interrupted(Action::Reload);
    CHECK(interrupted.Tick(0).id);
    interrupted.query.weapon++;
    CHECK(interrupted.Tick(100).equipment == Action::None);
    interrupted.query.weapon--;
    CHECK(interrupted.Tick(150).equipment == Action::None);
    Fixture reload(Action::Reload);
    CHECK(reload.Tick(0).pauseFire);
    CHECK(reload.Tick(120).equipment == Action::Reload);
    CHECK(reload.Tick(150).equipment == Action::None);
    for (bool clip : {true, false}) {
        Fixture swap(Action::Switch, Phase::Exposure, clip);
        CHECK(swap.Tick(0).equipment == Action::Switch);
        CHECK(swap.Tick(50).equipment == Action::None);
    }
    Fixture fire(Action::Fire);
    CHECK(!fire.Tick(0).AllowsFire(true, false, true));
    auto press = fire.Tick(50);
    CHECK(press.AllowsFire(true, false, true));
    CHECK(!press.AllowsFire(true, true, true)); // friendly crossing
    CHECK(!press.AllowsFire(false, false, true));
    CHECK(!fire.Tick(100).AllowsFire(true, false, false)); // engine cooldown
    CHECK(!fire.Tick(150).AllowsFire(true, false, true));
    CHECK(!fire.Tick(200).AllowsFire(true, false, true));
}

static void Cover(bool obstructed)
{
    Fixture f(Action::Retreat, Phase::Evade);
    f.frame.hit = true;
    f.sight     = [&](const Step& step)
    {
        return f.frame.x + step.along > -20;
    };
    CHECK(f.Tick(0).id);
    for (int i = 1; i <= 4; i++) {
        f.frame.x = -8 * (i - 1);
        CHECK(f.Tick(50 * i).step.along < 0);
    }
    f.frame.visible = false;
    f.frame.x       = -32;
    CHECK(f.Tick(250).step.along > 0);
    f.frame.x       = 0;
    f.frame.visible = true;
    CHECK(f.Tick(350).id);
    CHECK(f.Tick(550).id);
    CHECK(f.Tick(600).step.along < 0);
    if (obstructed) {
        f.blocked = true;
        CHECK(!f.Tick(650).id && !f.motion.Active());
        CHECK(!f.motion.ExhaustedPeeks());
        f.blocked = false;
        f.seed = 1;
        CHECK(f.Tick(1100).id);
        f.blocked = true;
        CHECK(!f.Tick(1150).id && f.motion.ExhaustedPeeks());
        f.motion.Interrupt();
        CHECK(f.motion.ExhaustedPeeks());
        f.motion.ResetPeeks();
        CHECK(!f.motion.ExhaustedPeeks());
    } else {
        f.frame.x       = -32;
        f.frame.visible = false;
        CHECK(f.Tick(700).pauseFire);
        CHECK(f.Tick(850).pauseFire);
        CHECK(f.Tick(950).pauseFire && !f.motion.Active());
        CHECK(!f.Tick(1000).id);
    }
}

static void EquipmentObservations()
{
    using namespace BotCapture;
    for (auto action : {Action::Switch, Action::Reload}) {
        Window w;
        w.actors        = {Source::Human, Source::Bot};
        w.session       = {1, Source::Human};
        w.context.rules = 42;
        Record r;
        r.source            = 1;
        r.state.grounded    = true;
        r.state.weapon      = 123;
        r.state.weaponClass = 4;
        w.records.push_back(r);
        r.kind        = Kind::Contact;
        r.target      = 2;
        r.relation    = Relation::Enemy;
        r.cue.checked = r.cue.visible = 1;
        r.cue.range                   = 400;
        w.records.push_back(r);
        r.target = 0;
        r.time   = 50;
        if (action == Action::Switch) {
            r.kind              = Kind::Switch;
            r.state.weapon      = 456;
            r.state.weaponClass = 1;
        } else {
            r.kind            = Kind::Reload;
            r.state.reloading = true;
        }
        w.records.push_back(r);
        r.kind = Kind::Sample;
        w.records.push_back(r);
        r.time            = 150;
        r.state.reloading = false;
        w.records.push_back(r);
        bool observed = false;
        for (auto& o : ExtractEpisodes(w)) {
            if (o.action != action || o.key.phase != Phase::Exposure) {
                continue;
            }
            CHECK(o.key.weapon == 123 && o.key.family == 4);
            auto gesture = ExtractGesture(w, o);
            CHECK(gesture && gesture->weapon == 123 && gesture->target);
            CHECK(gesture->steps[1].reloading == (action == Action::Reload));
            observed = true;
        }
        CHECK(observed);
    }
}

int main()
{
    EquipmentObservations();
    Interruptions();
    Equipment();
    Cover(true);
    Cover(false);
}
