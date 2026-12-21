#include "playerbot_spatial.h"
#include "playerbot_tactical_map.h"
#include "playerbot_learning.h"
#include "playerbot_learning_store.h"
#include "playerbot_observation.h"
#include "playerbot_recording.h"
#include "g_local.h"
#include "gamecvars.h"
#include <algorithm>
#include <numeric>

namespace BotLearn
{
    namespace
    {
        Model                active;
        Learner              learner;
        std::optional<Store> store;
        bool                 frozen = false, dirty = false;
        int                  last = 0, pending = 0;
        uint64_t             failures = 0;

        std::filesystem::path Directory()
        {
            auto home = gi.Cvar_Find("fs_homedatapath");
            if (!home || !*home->string) {
                return {};
            }
            for (auto name : {"fs_game", "fs_basegame", "com_basegame"}) {
                auto value = gi.Cvar_Find(name);
                if (!value || !*value->string) {
                    continue;
                }
                std::filesystem::path dir(value->string);
                if (dir.has_parent_path() || dir == ".." || dir == ".") {
                    return {};
                }
                return std::filesystem::path(home->string) / dir / "bots" / "learning";
            }
            return {};
        }

        bool Publish(Model& model)
        {
            if (!store->Publish(model)) {
                ++failures;
                gi.Printf("botlearn: snapshot rejected or write failed, keeping active generation\n");
                return false;
            }
            active = model;
            dirty  = false;
            return true;
        }

        void Batch()
        {
            learner.Merge(pending);
            pending = 0;
            if (dirty) {
                Publish(learner.candidate);
            }
        }

        void Stats(int weapon)
        {
            for (const auto& [key, a] : active.aiming) {
                if (!weapon || key.first == unsigned(weapon)) {
                    gi.Printf(
                        "botlearn: aim weapon %u band %u %s speed %.1f accel %.1f response %.0f lag %.0f "
                        "scatter %.2f trigger %.2f burst %.0f pause %.0f ms\n",
                        key.first,
                        unsigned(key.second),
                        a.Ready() ? "tracking" : "profile",
                        a.speed.mean,
                        a.acceleration.mean,
                        a.response.mean,
                        a.lag.mean,
                        a.scatter.mean,
                        a.trigger.mean,
                        a.burst.mean,
                        a.pause.mean
                    );
                }
            }
            unsigned count   = 0;
            float    support = 0, confidence = 0, bots = 0, total = 0;
            for (auto& [key, b] : active.buckets) {
                if (weapon && key.weapon != unsigned(weapon)) {
                    continue;
                }
                auto e = active.Query(key);
                ++count;
                support += e.support;
                confidence += e.confidence;
                bots += b.bots;
                total = std::accumulate(b.total.begin(), b.total.end(), total);
            }
            gi.Printf(
                "botlearn: %u buckets, weighted entries %.2f (vs bots %.2f), mean support %.2f confidence %.3f\n",
                count,
                total,
                bots,
                support / std::max(1u, count),
                confidence / std::max(1u, count)
            );
        }
    } // namespace

    uint64_t Rules()
    {
        return active.rules;
    }

    const Model& Active()
    {
        // Bots read the model only through here. Learning and storage keep working on the real one.
        static const Model none;
        return g_bot_use_learning->integer ? active : none;
    }

    bool Frozen()
    {
        return frozen;
    }

    bool Fits(size_t bytes)
    {
        return store && store->Fits(bytes);
    }

    void Observe(const BotCapture::Window& window)
    {
        if (!store || frozen) {
            return;
        }
        auto before = learner.accepted;
        learner.Accumulate(window);
        dirty |= learner.accepted != before;
    }

    void Disconnect(uint64_t key)
    {
        if (key && store) {
            dirty |= learner.Disconnect(key);
        }
    }

    void Shutdown()
    {
        if (store && !frozen) {
            Batch();
        }
        store.reset();
        learner = {};
        active  = {};
        dirty = frozen = false;
        pending = last = 0;
    }

    void Frame(uint64_t rules, int time, bool collecting)
    {
        if (!store || active.rules != rules) {
            Shutdown();
            auto quota = gi.Cvar_Get("g_bot_learning_mb", "250", 0);
            store.emplace(Directory(), rules, uint64_t(std::clamp(quota->integer, 1, 4096)) * 1024 * 1024);
            frozen       = store->Frozen();
            active.rules = rules;
            bool invalid = false;
            store->Load(active, &invalid);
            if (invalid) {
                ++failures;
                gi.Printf(
                    "botlearn: rejected damaged snapshot, using %s model\n", active.generation ? "verified" : "empty"
                );
            }
            learner.candidate = active;
            last              = time;
        }
        if (collecting && !frozen && time > last) {
            pending += time - last;
        }
        last = time;
        if (!frozen && collecting && pending >= 180000) {
            Batch();
        }
    }

    void Command()
    {
        if (!store) {
            gi.Printf("botlearn: no multiplayer map active\n");
            return;
        }
        const std::string_view cmd = gi.Argv(1);
        if (cmd == "status") {
            gi.Printf(
                "botlearn: generation %llu rules %llu %s, buckets %u, places %u, gestures %u (%u payload bytes), snapshot %u "
                "bytes, accepted %llu skipped %llu "
                "failures %llu, bots %s\n",
                (unsigned long long)active.generation,
                (unsigned long long)active.rules,
                frozen                                                               ? "frozen"
                : (g_bot_autorecord->integer >= 1 && g_bot_autorecord->integer <= 3) ? "collecting"
                                                                                     : "off",
                unsigned(active.buckets.size()),
                unsigned(active.places.size()),
                unsigned(active.gestures.Count()),
                unsigned(active.gestures.Bytes()),
                unsigned(Encode(active).size()),
                (unsigned long long)learner.accepted,
                (unsigned long long)learner.skipped,
                (unsigned long long)failures,
                g_bot_use_learning->integer ? "using it" : "ignoring it"
            );
            const auto stats = BotSpatial::GetStats();
            gi.Printf(
                "botlearn: tactical map %d candidates complete %d, spatial traces %llu peak %u paths %llu peak %u "
                "optional reserved %llu deferred %llu\n",
                BotTacticalMap::Count(), int(BotTacticalMap::Complete()), stats.traces, stats.peakTraces,
                stats.paths, stats.peakPaths, stats.reserved, stats.deferred
            );
        } else if (cmd == "stats") {
            Stats(atoi(gi.Argv(2)));
            if (gi.Argc() == 2) {
                for (size_t i = 0; i < active.pace.size(); ++i) {
                    const auto& p = active.pace[i];
                    gi.Printf(
                        "botlearn: pace %s walk %.2f run %.2f sessions %u walk share %.3f confidence %.3f\n",
                        i ? "investigation" : "patrol",
                        p.walk,
                        p.run,
                        p.sessions,
                        p.WalkShare(),
                        p.Confidence()
                    );
                }
            }
        } else if (cmd == "profiles") {
            unsigned count = 0;
            for (auto& c : active.styles) {
                if (c.sessions < 3) {
                    continue;
                }
                ++count;
                auto& m = c.mean;
                gi.Printf(
                    "botlearn: sessions %u lean %.2f push %.2f burst %.2f turn %.2f exposed %.2f moving %.2f pistol "
                    "%.2f retreat %.2f\n",
                    c.sessions,
                    m[0],
                    m[1],
                    m[2],
                    m[3],
                    m[4],
                    m[5],
                    m[6],
                    m[7]
                );
            }
            gi.Printf("botlearn: %u supported styles\n", count);
        } else if (cmd == "freeze" || cmd == "resume") {
            bool value = cmd == "freeze";
            if (frozen == value) {
                gi.Printf("botlearn: policy unchanged\n");
                return;
            }
            if (!store->Freeze(value)) {
                gi.Printf("botlearn: policy write failed\n");
                return;
            }
            frozen = value;
            BotCapture::Reset();

            gi.Printf("botlearn: %s\n", frozen ? "frozen" : "resumed");
        } else if (cmd == "save" && !frozen) {
            Batch();
            gi.Printf("botlearn: %s\n", dirty ? "pending" : "batch complete");
        } else if (cmd == "export") {
            gi.Printf("botlearn: export %s\n", store->Export(active) ? "complete" : "failed");
        } else if (cmd == "validate") {
            Model check;
            auto  copy  = *store;
            bool  valid = active.generation ? copy.Load(check) && Encode(check) == Encode(active)
                                            : Decode(Encode(active), active.rules, check);
            gi.Printf("botlearn: %s\n", valid ? "valid" : "invalid snapshot");
        } else if (cmd == "import" || cmd == "rollback" || (cmd == "reset" && !Q_stricmp(gi.Argv(2), "confirm"))) {
            Model staged;
            staged.rules = active.rules;
            if ((cmd == "import" && !store->Import(staged)) || (cmd == "rollback" && !store->Previous(staged))) {
                gi.Printf("botlearn: missing, invalid or incompatible generation\n");
                return;
            }
            if (Publish(staged)) {
                BotCapture::Reset();
                learner           = {};
                learner.candidate = active;
                pending           = 0;
                gi.Printf("botlearn: generation published\n");
            }
        } else {
            gi.Printf(
                "botlearn status | stats [weapon ID] | profiles | freeze | resume | save | validate | export | import "
                "| rollback | reset confirm\n"
            );
        }
    }
} // namespace BotLearn
