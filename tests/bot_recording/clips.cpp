#include "playerbot_learning_store.h"
#include "playerbot_container.h"
#include <iostream>
#include <limits>
#include <chrono>
#include <cstdlib>

using namespace BotCapture;
using namespace BotLearn;
#define CHECK(test)                                                      \
    do {                                                                 \
        if (!(test)) {                                                   \
            std::cerr << "Gesture failure at " << __LINE__ << std::endl; \
            std::exit(1);                                                \
        }                                                                \
    } while (false)

static Window Human()
{
    Window w;
    w.session       = {81, Source::Human};
    w.context.rules = 42;
    w.actors        = {Source::Human, Source::Bot};
    Record r;
    r.source            = 1;
    r.state.weapon      = 19;
    r.state.weaponClass = 2;
    r.state.health      = 95;
    r.state.grounded    = true;
    r.owned             = false;
    w.records.push_back(r);
    r.owned       = true;
    r.kind        = Kind::Contact;
    r.target      = 2;
    r.relation    = Relation::Enemy;
    r.cue.range   = 400;
    r.cue.bearing = 10;
    r.cue.visible = r.cue.checked = 1;
    w.records.push_back(r);
    r.target        = 0;
    r.kind          = Kind::Command;
    r.time          = 10;
    r.state.buttons = r.state.pressed = 16;
    w.records.push_back(r);
    r.kind           = Kind::Sample;
    r.time           = 50;
    r.state.lean     = -5;
    r.state.origin.y = 10;
    w.records.push_back(r);
    r.kind          = Kind::Command;
    r.time          = 60;
    r.state.buttons = r.state.pressed = 0;
    r.state.released                  = 16;
    w.records.push_back(r);
    r.kind       = Kind::Sample;
    r.time       = 100;
    r.state.lean = 0;
    w.records.push_back(r);
    return w;
}

int main()
{
    auto w    = Human();
    auto obs  = ExtractEpisodes(w).front();
    auto clip = ExtractGesture(w, obs);
    CHECK(clip && clip->versusBot && clip->target && clip->steps.size() == 5);
    CHECK(clip->steps[2].lateral < 0 && clip->steps[2].yaw == -10);
    auto sameTick            = w;
    sameTick.records[2].time = 50;
    auto aligned             = ExtractGesture(sameTick, obs);
    CHECK(aligned && aligned->steps[1].pressed == 16 && aligned->steps[1].lateral == aligned->steps[2].lateral);
    auto bad                      = w;
    bad.records[obs.record].owned = false;
    CHECK(!ExtractGesture(bad, obs));
    bad                = w;
    bad.session.source = Source::Bot;
    CHECK(!ExtractGesture(bad, obs));
    bad = w;
    bad.records.pop_back();
    CHECK(!ExtractGesture(bad, obs));
    Learner learner;
    learner.candidate.rules = 42;
    for (int i = 0; i < 8; i++) {
        learner.Accumulate(w);
        learner.Merge(0);
    }
    auto& lib = learner.candidate.gestures;
    CHECK(lib.Count() == 4);
    Query q {clip->key, clip->features, 42, 19};
    q.target = q.mirror = true;
    q.scale             = 1.1f;
    uint32_t seed = 123, other = seed;
    auto     clear = [](const Step&, const Step&, bool)
    {
        return true;
    };
    auto plan = lib.Adapt(q, seed, clear);
    CHECK(plan && plan->gesture.id == lib.Adapt(q, other, clear)->gesture.id && seed == other);
    auto mirrored = plan->gesture.steps[2];
    CHECK(mirrored.lean == 5 && mirrored.lateral > 0 && mirrored.yaw == 10 && mirrored.held == 32);
    CHECK(!lib.Adapt(q, seed, [](auto&, auto& b, bool) { return b.lean <= 0; }));
    int attempts = 0;
    CHECK(!lib.Adapt(
        q,
        seed,
        [&](auto&, auto&, bool last)
        {
            attempts += last;
            return !last;
        }
    ));
    CHECK(attempts == 2);
    CHECK(!lib.Adapt(q, seed, [](auto&, auto& b, bool) { return !b.grounded; }));
    auto missing           = q;
    missing.features.known = 0;
    CHECK(!lib.Adapt(missing, seed, clear));
    missing.features.known = Features::Bearing;
    CHECK(lib.Adapt(missing, seed, clear));
    for (auto invalid : {0, 1, 2, 3, 4, 5}) {
        auto x = q;
        switch (invalid) {
        case 0:
            x.rules++;
            break;
        case 1:
            x.weapon++;
            break;
        case 2:
            x.stance++;
            break;
        case 3:
            x.availableMs = 90;
            break;
        case 4:
            x.temperature = 0;
            break;
        case 5:
            x.scale = 1.2f;
            break;
        }
        CHECK(!lib.Adapt(x, seed, clear));
    }
    auto  encoded = Encode(learner.candidate);
    Model restored;
    CHECK(Decode(encoded, 42, restored) && Encode(restored) == encoded);
    auto data = lib.Encode(42);
    CHECK(!lib.Decode(data, 43));
    CHECK(!lib.Decode(data.substr(0, data.size() - 1), 42));
    BotRecording::Sections sections {};
    CHECK(BotRecording::OpenContainer(data, 2, 66, sections));
    BotRecording::Writer meta {std::string(sections[1].bytes)}, rows {std::string(sections[6].bytes)};
    rows.bytes[3] = 127;
    CHECK(!lib.Decode(
        BotRecording::WriteContainer(
            2,
            {
                {1, 1, meta},
                {6, 4, rows}
    }
        ),
        42
    ));
    CHECK(lib.Encode(42) == data);
    auto jump              = *clip;
    jump.key.action        = Action::Jump;
    jump.steps[2].grounded = jump.steps[3].grounded = false;
    jump.steps[2].jump                              = true;
    CHECK(lib.Insert(42, jump));
    auto jumpQuery             = q;
    jumpQuery.key              = jump.key;
    auto              jumpPlan = lib.Adapt(jumpQuery, seed, clear);
    std::vector<Step> transitions;
    CHECK(jumpPlan && jumpPlan->Advance(120, transitions));
    CHECK(transitions.size() == 4 && transitions[1].jump && !transitions[1].grounded && transitions.back().grounded);
    jump.steps.back().grounded = false;
    CHECK(!lib.Insert(42, jump));
    jump.steps.back().grounded = true;
    jump.steps.back().yaw      = std::numeric_limits<float>::quiet_NaN();
    CHECK(!lib.Insert(42, jump));
    for (int i = 0; i < 80; i++) {
        CHECK(lib.Insert(42, *clip));
    }
    CHECK(lib.Count() == 65 && lib.Adapt(q, seed, clear)->gesture.id > 4);
    lib = {};
    std::vector<Step> edges;
    CHECK(plan->Advance(90, edges) && edges.size() == 2 && edges[0].pressed == 32 && edges[1].released == 32);
    CHECK(plan->Advance(90, edges) && edges.empty());
    CHECK(plan->Advance(111, edges) && !plan->Advance(112, edges));
    // Exercise both global caps independently and a full model in the same envelope.
    Gesture small = *clip;
    small.steps   = {clip->steps.front(), clip->steps.back()};
    for (int i = 0; i < 2200; ++i) {
        small.key.family = i % 40 + 1;
        CHECK(lib.Insert(42, small));
    }
    CHECK(lib.Count() == Library::MaxCount);
    for (int i = 0; i < 2300; ++i) {
        clip->key.family = i % 40 + 1;
        lib.Insert(42, *clip);
    }
    CHECK(lib.Count() < Library::MaxCount && lib.Bytes() <= Library::MaxPayload);
    auto& m      = learner.candidate;
    auto  bucket = m.buckets.begin()->second;
    for (unsigned i = 1; m.buckets.size() < MaxBuckets; ++i) {
        m.buckets[Key {i}] = bucket;
    }
    for (unsigned i = 1; i <= MaxPlaces; ++i) {
        auto& p = m.places[*Locate(i, {})];
        p.visits = p.samples = p.gaze[0] = 1;
    }
    encoded = Encode(m);
    CHECK(!encoded.empty() && Decode(encoded, 42, restored) && Encode(restored) == encoded);
    std::cout << lib.Count() << " gestures, " << lib.Bytes() << " payload, " << encoded.size() << " snapshot bytes\n";
    namespace fs = std::filesystem;
    auto dir     = fs::temp_directory_path()
             / ("gesture-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Store store(dir, 42, 8000000);
    CHECK(store.Publish(m) && store.Export(m));
    fs::rename(dir / "export.bhi", dir / "import.bhi");
    CHECK(store.Import(restored) && restored.gestures.Count() == lib.Count());
    lib = {};
    CHECK(store.Publish(m) && store.Previous(restored) && restored.gestures.Count() > 0);
    fs::remove_all(dir);
}
