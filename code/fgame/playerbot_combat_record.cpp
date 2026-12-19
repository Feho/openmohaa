#include "playerbot_combat_record.h"
#include <algorithm>
#include <cstddef>
#include <utility>

namespace BotCapture
{
    float Weight(Source source, Source target, Relation relation)
    {
        if (source != Source::Human || relation != Relation::Enemy) {
            return 0;
        }
        return target == Source::Human ? 1.f : target == Source::Bot ? .5f : 0.f;
    }

    Actor Recorder::Bind(size_t slot, Source source)
    {
        if (slot >= MaxActors) {
            return {};
        }
        Disconnect(slot);
        // The slot is only used to locate a live track. Reuse always gets a fresh generation.
        return tracks[slot].actor = {++generation * MaxActors + slot, source};
    }

    Actor Recorder::Current(size_t slot) const
    {
        return slot < MaxActors ? tracks[slot].actor : Actor {};
    }

    void Recorder::Disconnect(size_t slot)
    {
        if (slot >= MaxActors) {
            return;
        }
        Finish(tracks[slot].actor, End::Disconnect);
        tracks[slot].actor = {};
    }

    void Recorder::SetContext(const Context& next)
    {
        if (context == next) {
            return;
        }
        for (auto& track : tracks) {
            Close(track, End::Discontinuity, false);
        }
        context = next;
    }

    void Recorder::Reset(bool keepBindings)
    {
        for (auto& track : tracks) {
            auto actor = track.actor;
            track      = Track {};
            if (keepBindings) {
                track.actor = actor;
            }
        }
        ready.clear();
        context = {};
        stats   = {};
        tick    = -1;
    }

    Record Recorder::New(int time, Kind kind)
    {
        if (tick != time) {
            tick  = time;
            order = 0;
        }
        Record record;
        record.time  = time;
        record.order = order++;
        record.kind  = kind;
        return record;
    }

    void Recorder::Observe(Actor observer, Record record, Actor source, Actor target, bool trigger)
    {
        auto& track = tracks[observer.key % MaxActors];
        if (observer.source != Source::Human || observer != track.actor) {
            ++stats.skipped;
            return;
        }
        Tick(track, record.time);
        if (track.entries.size() >= MaxRecords) {
            ++stats.overflows;
            track.incomplete = true;
            Close(track, End::Split, false);
        }
        if (track.entries.empty() || track.nextRoutine < 0) {
            track.nextRoutine = record.time + PreMs;
        }
        if (trigger) {
            track.until = record.time + TailMs;
        }
        if (record.owned) {
            stats.shots += record.kind == Kind::Shot;
            stats.damage += record.kind == Kind::Damage;
            stats.deaths += record.kind == Kind::Death;
        }
        track.entries.push_back({record, source, target});
    }

    Shot Recorder::Fire(int time, Actor self, int weapon, bool projectile, bool fragLaunch)
    {
        if (!Live(self)) {
            return {};
        }
        Shot shot {self, ++nextAttack, weapon};
        if (self.source == Source::Human) {
            auto record         = New(time, Kind::Shot);
            record.fragLaunch = projectile && fragLaunch;
            record.attack       = shot.id;
            record.state.weapon = shot.weapon;
            Observe(self, record, self, {}, true);
            if (projectile) {
                auto launch         = New(time, Kind::Projectile);
                launch.attack       = shot.id;
                launch.state.weapon = shot.weapon;
                Observe(self, launch, self, {}, true);
            }
        }
        return shot;
    }

    void Recorder::Outcome(
        int time, Kind kind, Actor source, Actor target, Relation relation, const Shot& shot, float damage, int cause
    )
    {
        // A delayed projectile can outlive its owner. Never credit the new occupant of that slot.
        if (!Live(source) || (shot.id && shot.owner != source)) {
            source   = {};
            relation = Relation::Unknown;
        }
        if (!Live(target)) {
            return;
        }
        if (source.source != Source::Human && target.source != Source::Human) {
            return;
        }
        Record event       = New(time, kind);
        event.damage       = damage;
        event.cause        = cause;
        event.attack       = shot.id;
        event.state.weapon = shot.weapon;
        event.relation     = relation;
        if (source.source == Source::Human) {
            Observe(source, event, source, target, true);
            event.owned = false;
        }
        if (target.source == Source::Human && target != source) {
            Observe(target, event, source, target, true);
        }
        if (kind == Kind::Death) {
            Finish(target, End::Death);
        }
    }

    void Recorder::Tick(Track& track, int time)
    {
        if (track.entries.empty()) {
            return;
        }
        if (time < track.entries.back().record.time) {
            Close(track, End::Discontinuity, false);
            return;
        }
        const int age = time - track.entries.front().record.time;
        if (track.until >= 0) {
            if (time > track.until) {
                Close(track, End::Quiet, true);
            } else if (age >= SplitMs) {
                Close(track, End::Split, true);
            }
        } else if (track.nextRoutine >= 0 && time >= track.nextRoutine) {
            Close(track, End::Routine, true);
        }
        if (track.until < 0) {
            while (!track.entries.empty() && time - track.entries.front().record.time > PreMs + HistoryMs) {
                track.entries.pop_front();
                if (track.history) {
                    --track.history;
                }
            }
        }
    }

    void Recorder::Advance(int time)
    {
        for (auto& track : tracks) {
            Tick(track, time);
        }
    }

    void Recorder::Finish(Actor observer, End reason)
    {
        auto& track = tracks[observer.key % MaxActors];
        if (observer == track.actor) {
            Close(track, reason, false);
        }
    }

    void Recorder::Close(Track& track, End reason, bool retain)
    {
        if (reason != End::Split || !retain) {
            track.until = -1;
        }
        track.nextRoutine = -1;
        if (!track.entries.empty() && track.entries.size() > track.history) {
            Window window;
            window.session    = track.actor;
            window.context    = context;
            window.end        = reason;
            window.incomplete = track.incomplete || reason == End::Discontinuity || reason == End::Disconnect;
            std::vector<Actor> participants;
            auto               local = [&](Actor actor) -> uint16_t
            {
                if (!actor.key) {
                    return 0;
                }
                auto it = std::find(participants.begin(), participants.end(), actor);
                if (it != participants.end()) {
                    return static_cast<uint16_t>(it - participants.begin() + 1);
                }
                participants.push_back(actor);
                window.actors.push_back(actor.source);
                return static_cast<uint16_t>(participants.size());
            };
            local(track.actor);
            window.records.reserve(track.entries.size());
            for (auto& entry : track.entries) {
                auto record   = entry.record;
                record.source = local(entry.source);
                record.target = local(entry.target);
                if (record.owned) {
                    record.interactionWeight = Weight(entry.source.source, entry.target.source, record.relation);
                }
                window.records.push_back(record);
                entry.record.owned = false;
            }
            if (ready.size() == MaxWindows) {
                ready.pop_front();
                ++stats.evicted;
            }
            ready.push_back(std::move(window));
            ++stats.windows;
            if (retain) {
                track.nextRoutine = track.entries.back().record.time + PreMs;
                const int cutoff  = track.entries.back().record.time - HistoryMs;
                while (track.entries.front().record.time < cutoff) {
                    track.entries.pop_front();
                }
            }
        }
        if (!retain) {
            track.entries.clear();
        }
        track.history    = track.entries.size();
        track.incomplete = false;
    }
} // namespace BotCapture
