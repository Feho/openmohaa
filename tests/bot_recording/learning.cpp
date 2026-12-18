#include "playerbot_learning_store.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#ifdef __linux__
#    include <csignal>
#    include <sys/resource.h>
#endif
#include <fstream>
#include <iostream>
#include <limits>

using namespace BotCapture;
using namespace BotLearn;
namespace fs = std::filesystem;
#define CHECK(x)                                                     \
    do {                                                             \
        if (!(x)) {                                                  \
            std::cerr << "Learning failure at " << __LINE__ << '\n'; \
            std::exit(1);                                            \
        }                                                            \
    } while (false)

static Window Duel(uint64_t id, Source other = Source::Human)
{
    Window w;
    w.session       = {id, Source::Human};
    w.context.rules = 42;
    w.actors        = {Source::Human, other};
    Record contact;
    contact.kind        = Kind::Contact;
    contact.source      = 1;
    contact.target      = 2;
    contact.relation    = Relation::Enemy;
    contact.cue.checked = contact.cue.visible = 3;
    contact.cue.range                         = 400;
    Record sample;
    sample.source            = 1;
    sample.state.weapon      = 19;
    sample.state.weaponClass = 2;
    sample.state.right       = 127;
    Record shot              = sample;
    shot.kind                = Kind::Shot;
    shot.attack              = 1;
    w.records                = {contact, sample, shot};
    return w;
}

static void Backoff()
{
    Model m;
    Key   key {2, 19, Phase::Travel};
    auto& broad                          = m.buckets[Key {2, 0, Phase::Travel}];
    broad.total[size_t(Action::Advance)] = 60;
    broad.total[size_t(Action::Lean)]    = 60;
    broad.squares = broad.quality = 120;
    broad.sessions                = 6;
    const float prior             = m.Query(key).confidence;
    CHECK(std::abs(prior - .8f) < .001f);
    // One connection with a new weapon adds detail without discarding the family evidence.
    auto& fine                       = m.buckets[key];
    fine.total[size_t(Action::Lean)] = fine.squares = fine.quality = 1;
    fine.sessions                                                  = 1;
    CHECK(m.Query(key).confidence == prior);
    const auto wanted = Mask(Action::Advance, Action::Lean), usable = Mask(Action::Advance);
    CHECK(m.SampleTransition(key, 0, .99f) == Action::Lean);
    CHECK(m.SampleTransition(key, 0, .99f, wanted, usable) == Action::Advance);
    CHECK(m.SampleTransition(key, 0, .99f, wanted, 0) == Action::Lean);
    CHECK(m.SampleTransition(key, .9f, .1f, wanted, usable) == Action::None);
    // Actions outside the request keep their learned rate.
    broad.total[size_t(Action::Switch)] = 120;
    const float share                   = m.Query(key).probability[size_t(Action::Switch)];
    CHECK(m.SampleTransition(key, 0, 1 - share + .01f, wanted, usable) == Action::Switch);
    CHECK(m.SampleTransition(key, 0, 1 - share - .01f, wanted, usable) == Action::Advance);
}

static Model Training()
{
    Learner learner;
    learner.candidate.rules = 42;
    auto& m                 = learner.candidate;
    auto  duel              = Duel(1, Source::Bot);
    auto  events            = ExtractEpisodes(duel);
    CHECK(events.size() == 3 && events.back().versusBot && events.back().key.phase == Phase::Engage);
    auto key = events.back().key;
    CHECK(!m.Query(key).support && m.SampleTransition(key, 0, 0) == Action::None);
    learner.Accumulate(duel);
    learner.Merge(0);
    CHECK(m.buckets.at(key).bots == .5f && m.buckets.at(key).sessions == 1);
    CHECK(m.Query(key).support == 1 && m.Query(key).confidence < .02f);
    CHECK(m.SampleTransition(key, 0, .4f) == Action::Fire);
    CHECK(m.SampleTransition(key, 1, 0) == Action::None);
    auto broad   = key;
    broad.weapon = 20;
    CHECK(m.Query(broad).support == 1);
    broad.family = 4;
    CHECK(m.Query(broad).support == 0);
    for (int i = 0; i < 10; ++i) {
        learner.Accumulate(duel);
        learner.Accumulate(duel);
        learner.Merge(0);
    }
    CHECK(m.buckets.at(key).sessions == 1 && m.buckets.at(key).total[size_t(Action::Fire)] == 4);
    learner.Disconnect(1);
    learner.Merge(0);
    CHECK(!m.SampleStyle(0) && m.styles.empty());
    for (int id : {2, 3}) {
        learner.Accumulate(Duel(id));
        learner.Disconnect(id);
        learner.Merge(0);
    }
    CHECK(m.SampleStyle(.5f) && m.styles.size() == 1);
    auto   friendly = Duel(4);
    Record damage;
    damage.kind     = Kind::Damage;
    damage.source   = 1;
    damage.target   = 2;
    damage.relation = Relation::Ally;
    damage.attack   = 1;
    friendly.records.push_back(damage);
    for (auto& event : ExtractEpisodes(friendly)) {
        CHECK(event.action != Action::Fire);
    }

    auto old            = Encode(m);
    duel.session.source = Source::Bot;
    learner.Accumulate(duel);
    duel = Duel(4);
    duel.context.rules++;
    learner.Accumulate(duel);
    duel = Duel(5);
    for (auto& r : duel.records) {
        r.owned = false;
    }
    learner.Accumulate(duel);
    learner.Merge(0);
    CHECK(old == Encode(m));
    float total = m.buckets.at(key).total[size_t(Action::Fire)];
    m.Decay(86400000);
    CHECK(m.buckets.at(key).recent[size_t(Action::Fire)] == total * .5f);
    CHECK(m.buckets.at(key).total[size_t(Action::Fire)] == total);
    Learner split, together;
    split.candidate.rules = together.candidate.rules = 42;
    for (int i : {1, 2}) {
        split.Accumulate(Duel(i));
        together.Accumulate(Duel(i));
        split.Merge(0);
    }
    together.Merge(0);
    CHECK(Encode(split.candidate) == Encode(together.candidate));
    return m;
}

static void Rotation(const fs::path& root, Model model)
{
    // Allow two committed slots, one staged generation and a protected manual take.
    const auto slot = Encode(model).size() + 24;
    const auto take = root / "dm" / "manual.bhi";
    CHECK(fs::create_directories(take.parent_path()));
    std::ofstream(take, std::ios::binary) << "keep";
    const auto quota = 3 * slot + 4;
    for (unsigned generation = 1; generation <= 1024; ++generation) {
        Store store(root, model.rules, quota);
        Model current;
        CHECK(store.Load(current) == (generation > 1));
        CHECK(current.generation == generation - 1);
        model.Decay(180000);
        CHECK(store.Publish(model) && model.generation == generation);
        if (generation < 2) {
            continue;
        }
        CHECK(store.Fits(slot) && !store.Fits(slot + 1));
        CHECK(store.Previous(current) && current.generation == generation - 1);
        if (generation % 16 == 0) {
            // A single extra byte must prevent staging without damaging either slot.
            CHECK(store.Freeze(true) && !store.Publish(model));
            CHECK(model.generation == generation);
            CHECK(store.Load(current) && Encode(current) == Encode(model));
            CHECK(store.Previous(current) && current.generation == generation - 1);
            CHECK(store.Freeze(false));
        }
    }
    std::string contents;
    std::ifstream(take, std::ios::binary) >> contents;
    CHECK(contents == "keep");
}

int main()
{
    Backoff();
    auto  m = Training();
    Model check;
    auto  bytes = Encode(m);
    CHECK(Decode(bytes, 42, check) && Encode(check) == bytes);
    CHECK(!Decode(bytes, 43, check));
    CHECK(!Decode(bytes.substr(0, bytes.size() - 1), 42, check));
    auto broken                            = m;
    broken.buckets.begin()->second.quality = std::numeric_limits<float>::quiet_NaN();
    CHECK(!Decode(Encode(broken), 42, check));
    CHECK(Encode(check) == bytes);

    auto root = fs::temp_directory_path()
              / ("botlearn-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(root));
    Store store(root, 42, 1000000);
    CHECK(!store.Load(check) && !store.Frozen());
    CHECK(store.Publish(m) && m.generation == 1);
    CHECK(store.Freeze(true));
    Store restart(root, 42, 1000000);
    CHECK(restart.Frozen() && restart.Load(check) && Encode(check) == Encode(m));
    CHECK(restart.Freeze(false) && !store.Frozen());
    CHECK(restart.Export(check));
    fs::copy_file(root / "export.bhi", root / "import.bhi");
    Store wrong(root, 99, 1000000);
    CHECK(!wrong.Import(check) && !wrong.Load(check));
    CHECK(restart.Import(check));
    m.Decay(500);
    CHECK(restart.Publish(m) && m.generation == 2);
    CHECK(restart.Previous(check) && check.generation == 1);
    // Fail during creation of the temporary file, after the quota check.
    fs::create_directories(root / "model-42-0.bhi.new" / "blocked");
    CHECK(!restart.Publish(m) && m.generation == 2 && restart.Load(check) && check.generation == 2);
    fs::remove_all(root / "model-42-0.bhi.new");
#ifdef __linux__
    // Exercise a real short write without filling the machine's filesystem.
    struct rlimit original;
    CHECK(getrlimit(RLIMIT_FSIZE, &original) == 0);
    auto limit     = original;
    limit.rlim_cur = 32;
    auto handler   = std::signal(SIGXFSZ, SIG_IGN);
    CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
    bool wrote = restart.Publish(m);
    CHECK(setrlimit(RLIMIT_FSIZE, &original) == 0);
    std::signal(SIGXFSZ, handler);
    CHECK(!wrote && restart.Load(check) && check.generation == 2);
    CHECK(restart.Previous(check) && check.generation == 1);
#endif
    Store full(root, 42, 1);
    CHECK(full.Load(check) && !full.Publish(check) && check.generation == 2);
    fs::resize_file(root / "model-42-1.bhi", 14);
    bool invalid = false;
    CHECK(restart.Load(check, &invalid) && invalid && check.generation == 1);
    CHECK(restart.Publish(m) && restart.Previous(check));
    CHECK(restart.Publish(check) && check.generation == 3);
    CHECK(restart.Load(m) && Encode(m) == Encode(check));
    Rotation(root / "rotation", m);
    fs::remove_all(root);
}
