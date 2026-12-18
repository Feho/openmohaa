#include "playerbot_combat_model.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    using namespace BotCapture;

    std::vector<Observation> ExtractEpisodes(const Window& window)
    {
        std::vector<Observation> result;
        if (window.actors.empty() || window.actors[0] != Source::Human || window.records.size() > MaxRecords) {
            return result;
        }

        // Outcome labels only determine provenance. Never use a later hit to infer earlier visibility.
        std::map<uint64_t, Source> hits;
        for (const auto& r : window.records) {
            if (r.source == 1 && r.kind == Kind::Damage && r.target && r.target <= window.actors.size() && r.attack) {
                auto source         = r.relation == Relation::Enemy ? window.actors[r.target - 1] : Source::Unknown;
                auto [it, inserted] = hits.emplace(r.attack, source);
                if (!inserted && it->second != source) {
                    it->second = Source::Unknown;
                }
            }
        }

        const Record *sample = nullptr, *contact = nullptr, *armed = nullptr;
        Action        previous = Action::None, history = Action::None;
        int           underFire = -1, sound = -1, resolved = -1, fired = -1, next = -1, contested = -1, reentry = -1;
        Source        opponent = Source::Unknown;
        int           burst    = 0;
        for (const auto& r : window.records) {
            if (r.time < 0 || r.source > window.actors.size() || r.target > window.actors.size()) {
                continue;
            }
            int now = r.time;
            if (r.kind == Kind::Contact && r.source == 1 && r.relation == Relation::Enemy && r.target
                && (r.cue.visible & r.cue.checked) && std::isfinite(r.cue.range) && std::isfinite(r.cue.bearing)) {
                if (contact && contact->target != r.target && now - contact->time <= 200) {
                    contested = now;
                }
                if (contact && now - contact->time > 300 && contact->target == r.target) {
                    reentry = now;
                }
                contact  = &r;
                opponent = window.actors[r.target - 1];
                continue;
            }
            if (r.kind == Kind::Damage && r.target == 1 && r.relation == Relation::Enemy) {
                underFire = now;
                if (r.source) {
                    opponent = window.actors[r.source - 1];
                }
            }
            if (r.kind == Kind::Sound && r.relation == Relation::Enemy && r.source) {
                sound    = now;
                opponent = window.actors[r.source - 1];
            }
            if (r.source != 1) {
                continue;
            }
            if (r.kind == Kind::Damage && r.relation != Relation::Enemy && r.attack) {
                history = previous = Action::None;
                fired              = -1;
            }
            if (r.kind == Kind::Death && r.relation == Relation::Enemy && r.target != 1) {
                resolved = now;
                if (r.target) {
                    opponent = window.actors[r.target - 1];
                }
                if (contact && contact->target == r.target) {
                    contact = nullptr;
                }
            }
            const State& s    = r.state;
            const State *pose = &s;
            Action       action;
            float        turn = 0, climb = 0;
            bool         arrival = false;
            if (r.kind == Kind::Shot) {
                if (!r.attack || (hits.contains(r.attack) && hits.at(r.attack) == Source::Unknown)) {
                    continue;
                }
                burst  = fired >= 0 && now - fired <= 350 ? burst + 1 : 1;
                fired  = now;
                action = Action::Fire;
                if (sample) {
                    pose = &sample->state;
                }
            } else if (r.kind == Kind::Switch) {
                // Holstering can leave a short interval without an active weapon.
                if (!armed || !s.weapon || armed->state.weapon == s.weapon || now - armed->time > 1000) {
                    continue;
                }
                pose   = &armed->state;
                action = Action::Switch;
            } else if (r.kind == Kind::Reload && s.reloading) {
                action = Action::Reload;
            } else if (r.kind == Kind::Sample) {
                if (sample) {
                    turn    = std::remainder(s.yaw - sample->state.yaw, 360.f);
                    climb   = s.origin.z - sample->state.origin.z;
                    arrival = (sample->state.forward || sample->state.right) && !s.forward && !s.right;
                }
                sample = &r;
                if (s.weapon) {
                    armed = sample;
                }
                if (!std::isfinite(turn) || !std::isfinite(climb)) {
                    continue;
                }
                action = s.up > 0           ? Action::Jump
                       : s.lean             ? Action::Lean
                       : s.stance           ? Action::Duck
                       : s.right            ? Action::Strafe
                       : s.forward > 0      ? Action::Advance
                       : s.forward < 0      ? Action::Retreat
                       : std::abs(turn) > 2 ? Action::Turn
                                            : Action::Hold;
                if (now < next && action == previous) {
                    continue;
                }
                next = now + 250;
            } else {
                continue;
            }

            auto recent = [now](int time, int duration)
            {
                return time >= 0 && now >= time && now - time <= duration;
            };
            bool   visible  = contact && recent(contact->time, 200);
            bool   focused  = visible && !recent(contested, 200);
            bool   pressure = recent(underFire, 600);
            bool   lost     = contact && !visible && recent(contact->time, 1800);
            bool   combat   = visible || lost || pressure || recent(fired, 600);
            Source against  = combat || recent(sound, 1200) || recent(resolved, 2000) ? opponent : Source::Unknown;
            if (action == Action::Fire && hits.contains(r.attack)) {
                against = hits.at(r.attack);
            }
            Key key;
            key.weapon = action == Action::Fire ? s.weapon : pose->weapon;
            if (pose->weapon == int(key.weapon)) {
                key.family = pose->weaponClass;
            }
            key.previous = previous;
            key.history  = history;
            key.pressure = pressure ? 2 : 1;
            if (focused) {
                key.range = contact->cue.range < 256 ? 1 : contact->cue.range < 1024 ? 2 : 3;
            }
            history  = previous;
            previous = action;
            if (!r.owned) {
                continue;
            }
            bool   moving  = pose->forward || pose->right;
            float  quality = (window.incomplete ? .5f : 1.f) * (combat && !focused ? .5f : 1.f);
            Traits traits {
                float(pose->lean != 0),
                float(combat && pose->forward > 0),
                action == Action::Fire ? std::min(burst, 10) / 10.f : 0.f,
                float(std::abs(turn) > 2),
                float(visible),
                float(moving),
                float((key.family & 1) != 0),
                float(pose->forward < 0)
            };
            auto emit = [&](Phase phase)
            {
                key.phase = phase;
                result.push_back(
                    {key,
                     action,
                     quality,
                     against == Source::Bot,
                     traits,
                     size_t(&r - window.records.data()),
                     focused ? size_t(contact - window.records.data()) + 1 : 0}
                );
                if (!combat && r.kind == Kind::Sample && (phase == Phase::Travel || phase == Phase::Investigate)) {
                    result.back().pace = ObservedPace(s);
                }
            };
            if (visible) {
                emit(Phase::Exposure);
                if (focused && pose->forward > 0 && std::abs(contact->cue.bearing) < 30) {
                    emit(Phase::Approach);
                }
                if (focused && turn * contact->cue.bearing > 0 && std::abs(turn) > 1) {
                    emit(Phase::Acquire);
                }
                if (focused && contact->cue.coverChecked && contact->cue.cover) {
                    emit(Phase::Cover);
                }
                if (recent(reentry, 300)) {
                    emit(Phase::Reengage);
                }
            }
            if (recent(fired, 600)) {
                emit(Phase::Engage);
            }
            if (pressure && (moving || pose->stance)) {
                emit(Phase::Evade);
            }
            if (lost) {
                emit(Phase::Lost);
            }
            if (recent(resolved, 2000)) {
                emit(recent(resolved, 300) ? Phase::Resolve : Phase::Recovery);
            }
            if (!combat || (pressure && !moving && !pose->stance)) {
                emit(
                    recent(sound, 1200)                               ? Phase::Investigate
                    : arrival                                         ? Phase::Arrival
                    : moving && pose->grounded && std::abs(climb) > 2 ? Phase::Stairs
                    : std::abs(turn) > 8                              ? Phase::Check
                    : moving                                          ? Phase::Travel
                                                                      : Phase::Wait
                );
            }
        }
        return result;
    }
} // namespace BotLearn
