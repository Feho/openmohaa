#include "playerbot_combat_motion.h"
#include "playerbot_posture.h"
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
        CHECK(moving.id && !moving.step.yaw && !moving.step.pitch && moving.step.lean * moving.step.lateral > 0);
        CHECK(moving.step.held == (moving.step.lateral > 0 ? 32 : 16));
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
        CHECK(swap.Tick(0).equipment == Action::None && !swap.motion.Active());
        CHECK(swap.Tick(50).equipment == Action::None);
    }
    Fixture fire(Action::Fire);
    CHECK(fire.Tick(0).AllowsFire(true, false, true));
    auto press = fire.Tick(50);
    CHECK(press.AllowsFire(true, false, true));
    CHECK(!press.AllowsFire(true, true, true)); // friendly crossing
    CHECK(!press.AllowsFire(false, false, true));
    CHECK(!fire.Tick(100).AllowsFire(true, false, false)); // engine cooldown
    CHECK(fire.Tick(150).AllowsFire(true, false, true));
    CHECK(fire.Tick(200).AllowsFire(true, false, true));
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
        r.state.clip        = 4;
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
            r.state.clip        = 8;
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
        if (action == Action::Switch) {
            Learner learner;
            learner.candidate.rules = 42;
            r.kind                  = Kind::Shot;
            r.attack                = 1;
            r.fragLaunch            = true;
            w.records.push_back(r);
            learner.Accumulate(w);
            const auto& model = learner.candidate;
            CHECK(model.EquipmentWeight(123, 456, 400) == .5f);
            CHECK(model.EquipmentWeight(456, 123, 400) == 0);
            CHECK(model.SwitchWeight(123, 456, 400, 4, false) == .5f);
            CHECK(model.SwitchWeight(123, 456, 400, 4, true) == .125f);
            CHECK(model.SwitchWeight(123, 456, 400, 8, false) == 0);
            CHECK(model.SwitchWeight(123, 456, 400, 0, false) == 0);
            CHECK(model.SwitchWeight(123, 456, 1500, 4, false) == 0);
            CHECK(model.SwitchChance({4, 123, Phase::Engage}, .5f) > 0);
            CHECK(model.SwitchChance({4, 123, Phase::Engage}, 24) == .35f);
            SwitchRequest pending {123, 456, 100};
            CHECK(pending.CanIssue(123, 100, true, false));
            CHECK(!pending.CanIssue(123, 100, false, true));
            CHECK(pending.CanIssue(123, 150, false, true));
            CHECK(!pending.CanIssue(123, 150, false, false));
            CHECK(!pending.CanIssue(456, 150, true, false));
            CHECK(!pending.CanIssue(123, 600, true, false));
            CHECK(pending.Active(123, 599) && !pending.Active(456, 599) && !pending.Active(123, 600));
            Model legacy;
            legacy.rules     = 42;
            legacy.equipment = model.equipment;
            CHECK(legacy.SwitchWeight(123, 456, 400, 0, true) == .5f);
            CHECK(model.EquipmentWeight(123, 456, 1200) == 0);
            CHECK(model.EquipmentWeight(0, 456, 400) == .5f);
            // Lost contact can teach throws, never a new visible focus.
            auto hidden = w;
            hidden.records.back().time = FragMemoryMs;
            Learner memory;
            memory.candidate.rules = 42;
            memory.Accumulate(hidden);
            CHECK(memory.candidate.EquipmentWeight(0, 456, 400) == .25f);
            for (auto& o : ExtractEpisodes(hidden)) {
                if (o.action == Action::Fire) {
                    CHECK(!o.focus && o.key.phase != Phase::Exposure);
                }
            }
            hidden.records.back().fragLaunch = false;
            for (const auto& o : ExtractEpisodes(hidden)) {
                CHECK(o.action != Action::Fire || o.key.phase != Phase::Lost);
            }
            hidden.records.back().fragLaunch = true;
            hidden.records.back().time++;
            memory.Accumulate(hidden);
            CHECK(memory.candidate.EquipmentWeight(0, 456, 400) == .25f);
            hidden.records.back().time = 700;
            hidden.records[1].cue.visible = 0;
            memory.Accumulate(hidden);
            CHECK(memory.candidate.EquipmentWeight(0, 456, 400) == .25f);
            w.records.back().fragLaunch = false;
            learner.Accumulate(w);
            CHECK(model.EquipmentWeight(0, 456, 400) == .5f);
            for (auto& entry : w.records) {
                entry.owned = false;
            }
            learner.Accumulate(w);
            CHECK(model.EquipmentWeight(123, 456, 400) == 1);
            Model restored;
            CHECK(Decode(Encode(model), 42, restored));
            CHECK(restored.equipment == model.equipment && restored.switches == model.switches);
            legacy.switches[{123, 456, 2, 2, 2}] = 10;
            CHECK(!Decode(Encode(legacy), 42, restored));
            learner.candidate.equipment[{123, 123, 2}] = 1;
            CHECK(!Decode(Encode(model), 42, restored));
        }
    }
}

// A player who holds long right leans must not become a bot that flicks from side to side.
static void SustainedPosture()
{
    Model model;
    model.rules = 42;
    Key   key {8, 123, Phase::Engage};
    auto& b                        = model.buckets[key];
    b.total[size_t(Action::Lean)]   = 600;
    b.total[size_t(Action::Hold)]   = 300;
    b.total[size_t(Action::Strafe)] = 100;
    b.squares = b.quality = 1000;
    b.sessions            = 50;
    auto add = [&](Action action, int ms, int lateral, bool target)
    {
        Gesture g;
        g.target         = target;
        g.key            = {action, key.phase, key.family};
        g.weapon         = key.weapon;
        g.features.known = Features::Health | (target ? Features::Range | Features::Bearing : 0);
        const uint32_t lean = action == Action::Lean ? target ? 16 : 32 : 0;
        for (int at = 0; at <= ms; at += 50) {
            Step s;
            s.ms       = at;
            s.lateral  = float(lateral) * at / ms;
            s.held     = at && at < ms ? lean : 0;
            s.lean     = s.held & 16 ? -10 : s.held ? 10 : 0;
            s.pressed  = at == 50 ? lean : 0;
            s.released = at == ms ? lean : 0;
            g.steps.push_back(s);
        }
        CHECK(model.gestures.Insert(42, g));
    };
    uint32_t seed = 1;
    Posture  thin;
    CHECK(!thin.Advance(model, key, 0, seed) && !thin.Lean());
    for (int i = 0; i < 5; ++i) {
        add(Action::Lean, i < 2 ? 1950 : 1200, 0, false);
        add(Action::Lean, 150, 0, true); // Cut by the target leaving sight, and on the other side.
        add(Action::Strafe, 500, 100, true);
        add(Action::Hold, 600, 0, true);
    }
    Posture posture;
    int     leaned = 0, sideways = 0, frames = 0, run = 0, runs = 0;
    for (int now = 0; now < 600000; now += 50, ++frames) {
        CHECK(posture.Advance(model, key, now, seed));
        CHECK(posture.Lean() >= 0 && posture.Strafe() >= 0 && !(posture.Lean() && posture.Strafe()));
        CHECK(posture.Leaning(now) == (posture.Lean() != 0));
        sideways += posture.Strafe() != 0;
        if (posture.Lean()) {
            ++leaned;
            ++run;
        } else if (run) {
            CHECK(run * 50 >= 1200);
            ++runs;
            run = 0;
        }
    }
    CHECK(leaned > .5f * frames && leaned < .7f * frames && sideways > .05f * frames && sideways < .15f * frames);
    CHECK(runs > 50);
    // A lapsed posture is not resumed, and a blocked lean stays upright until the next choice.
    Posture blocked;
    int     now = 0;
    while (blocked.Advance(model, key, now, seed) && !blocked.Lean()) {
        now += 50;
    }
    CHECK(blocked.Leaning(now) && !blocked.Leaning(now + 250));
    blocked.Straighten();
    CHECK(blocked.Advance(model, key, now + 50, seed) && !blocked.Lean());

    // Movement waits for the lean, and leaves leaning to the posture.
    Fixture f(Action::Strafe);
    f.frame.leaning = true;
    CHECK(!f.Tick(0).id);
    f.frame.leaning = false;
    CHECK(f.Tick(50).id);
    Fixture brief(Action::Strafe);
    brief.query.minimumMs = 400;
    CHECK(!brief.Tick(0).id);
}

// A player who runs diagonally looks to the side while following the same route.
static void Diagonals()
{
    Model model;
    model.rules = 42;
    Key   key {8, 123, Phase::Travel};
    auto& b                         = model.buckets[key];
    b.total[size_t(Action::Advance)] = 700;
    b.total[size_t(Action::Strafe)]  = 300;
    b.squares = b.quality = 1000;
    b.sessions            = 50;
    auto add = [&](Action action, int ms, float along, float lateral, float yaw)
    {
        Gesture g;
        g.key            = {action, key.phase, key.family};
        g.weapon         = key.weapon;
        g.features.known = Features::Health;
        for (int at = 0; at <= ms; at += 50) {
            Step s;
            s.ms      = at;
            s.along   = along * at / ms;
            s.lateral = lateral * at / ms;
            s.yaw     = yaw;
            s.held    = action == Action::Lean && at && at < ms ? 32 : 0;
            s.lean    = s.held ? 10 : 0;
            s.pressed = at == 50 ? s.held : 0;
            s.released = action == Action::Lean && at == ms ? 32 : 0;
            g.steps.push_back(s);
        }
        CHECK(model.gestures.Insert(42, g));
    };
    for (int i = 0; i < 5; ++i) {
        add(Action::Lean, 1000, 0, 0, 0);
        add(Action::Hold, 1000, 0, 0, 0);
        add(Action::Strafe, 1000, 200, 0, 45);   // Recorded along the diagonal.
        add(Action::Strafe, 1000, 140, 140, 0);  // Same thing, recorded along the view.
    }
    uint32_t seed = 3;
    Posture  posture;
    int      frames = 0, gliding = 0;
    for (int now = 0; now < 600000; now += 50, ++frames) {
        CHECK(posture.Advance(model, key, now, seed, true) && !posture.Strafe());
        CHECK(!posture.Glide() || std::abs(posture.Glide() - 45) < 1);
        CHECK(posture.Busy(now) == (posture.Glide() != 0));
        gliding += posture.Glide() != 0;
    }
    CHECK(gliding > .25f * frames && gliding < .35f * frames);
    // An enemy turns the next sidestep into a real one.
    while (!posture.Glide()) {
        CHECK(posture.Advance(model, key, frames++ * 50, seed, true));
    }
    CHECK(posture.Advance(model, key, frames * 50, seed, false) && !posture.Glide());

    GlideView view;
    int       now = 0;
    float     at  = 0;
    for (; now <= 600; now += 50) {
        const float next = view.Advance(45, 10, now);
        CHECK(next >= at && next - at <= 7.6f);
        at = next;
    }
    CHECK(at == 45);
    // The path turns 60 degrees towards the view. The view does not swing beyond it and back.
    for (float path : {30.f, 50.f, 70.f, 70.f, 70.f}) {
        at = view.Advance(45, path, now += 50);
        CHECK(path + at >= 54 && path + at <= 71);
    }
    CHECK(at == 0);
    // Turning away keeps the diagonal, and a break starts again from the path.
    GlideView away;
    for (now = 0; now <= 600; now += 50) {
        at = away.Advance(-45, 0, now);
    }
    CHECK(away.Advance(-45, 10, now) == -45 && away.Advance(-45, 10, now + 1000) == 0);
}

static void Frags()
{
    CHECK(!RecentFragContact(100, -1) && !RecentFragContact(100, 101));
    CHECK(RecentFragContact(8100, 100) && !RecentFragContact(8101, 100));
    FragMemory memory;
    CHECK(!memory.Confidence(100));
    memory.seen = 100;
    CHECK(!memory.Confidence(99) && memory.Confidence(2100) == 1);
    CHECK(memory.Confidence(2101) == .8f && memory.Confidence(4100) == .8f);
    CHECK(memory.Confidence(4101) == .5f && memory.Confidence(6100) == .5f);
    CHECK(memory.Confidence(6101) == .25f && memory.Confidence(8100) == .25f);
    CHECK(!memory.Confidence(8101));
    memory.running = true;
    CHECK(memory.Confidence(4100) == .25f && !memory.Confidence(4101));
    memory.heard = 3900;
    CHECK(memory.Confidence(4101) == .8f && !memory.Confidence(8101));
    memory.running = false;
    memory.covered = true;
    CHECK(memory.Confidence(12100) == .25f && !memory.Confidence(12101));
    memory.heard = 12099;
    CHECK(memory.Confidence(12100) == .8f && !memory.Confidence(12101));
    const FragPhysics stock {900, 250, .8f, 3};
    const FragPhysics pn {1000, 250, .8f, 4};
    CHECK(!FragArc::Solve(450, 0, 800, stock));
    CHECK(!FragArc::Solve(900, 0, 800, {}));
    CHECK(!stock.InFlight(2.5f) && pn.InFlight(2.5f));
    CHECK(FragArc::Recovery(false) < FragArc::Recovery(true));
    auto modArc   = FragArc::Solve(900, 0, 800, pn);
    auto stockArc = FragArc::Solve(900, 0, 800, stock);
    CHECK(modArc && stockArc && modArc->duration < stockArc->duration);
    CHECK(std::abs(FragArc::Height(modArc->elevation, modArc->duration, 800, pn)) < .1f);
    CHECK(!FragArc::Solve(1800, 0, 800, stock));
    CHECK(!FragArc::Solve(1500, 240, 1500, stock));
    CHECK(!FragArc::Solve(800, 0, 0, stock));
    for (float height : {-100.f, 0.f, 100.f}) {
        auto arc = FragArc::Solve(900, height, 800, stock);
        CHECK(arc && arc->duration < 2.4f);
        CHECK(std::abs(FragArc::Height(arc->elevation, arc->duration, 800, stock) - height) < .1f);
        CHECK(std::abs(900 * std::cos(arc->elevation) * arc->duration - 900) < .1f);
    }
}

int main()
{
    Frags();
    Diagonals();
    SustainedPosture();
    EquipmentObservations();
    Interruptions();
    Equipment();
    Cover(true);
    Cover(false);
}
