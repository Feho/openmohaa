#include "playerbot_combat_model.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    using namespace BotCapture;

    void Learner::LearnAim(const Window& window, Session& session)
    {
        if (window.actors.empty() || window.actors.front() != Source::Human || window.records.size() > MaxRecords) {
            return;
        }

        const Record *pose = nullptr, *contact = nullptr;
        int           noticed = -1, pressed = -1, released = -1;
        float         velocity = 0, previousBearing = 0;
        bool          responded = false, haveVelocity = false;
        for (const auto& r : window.records) {
            if (r.source != 1 || r.time < 0) {
                continue;
            }
            const auto& s   = r.state;
            const int   now = r.time;
            if (r.kind == Kind::Switch || r.kind == Kind::Death || r.kind == Kind::Reload
                || (contact && (now < contact->time || now - contact->time > 200))) {
                contact = nullptr;
            }
            // Only the owner of the ending edge contributes. Overlap is useful
            // for reconstructing the start of a turn or a burst across windows.
            auto add = [&](Measurement AimStats::*field, float value)
            {
                if (!r.owned || !contact || !pose || !pose->state.weapon || !std::isfinite(value) || value < 0) {
                    return;
                }
                auto key = AimContext(pose->state.weapon, contact->cue.range);
                if (candidate.aiming.size() >= MaxAimContexts && !candidate.aiming.contains(key)) {
                    return;
                }
                float& used = (session.aimSamples[key].*field).weight;
                if (used >= 64) {
                    return;
                }
                ++used;
                float weight =
                    (window.incomplete ? .5f : 1.f) * (window.actors[contact->target - 1] == Source::Bot ? .5f : 1.f);
                auto& metric         = candidate.aiming[key].*field;
                metric.weight        = std::min(512.f, metric.weight + weight);
                const float fraction = weight / metric.weight;
                const float diff     = value - metric.mean;
                metric.mean += diff * fraction;
                metric.variance = (1 - fraction) * (metric.variance + fraction * diff * diff);
                ++accepted;
            };
            if (r.kind == Kind::Contact) {
                const auto& c = r.cue;
                if (!pose || pose->time != now || r.relation != Relation::Enemy || !r.target
                    || r.target > window.actors.size() || !(c.visible & c.checked) || !(c.range > 0 && c.range <= 4096)
                    || !std::isfinite(c.bearing) || !std::isfinite(c.elevation)) {
                    contact = nullptr;
                    continue;
                }
                float bearing = pose->state.yaw + c.bearing;
                if (!contact || contact->target != r.target) {
                    noticed      = now;
                    responded    = false;
                    haveVelocity = false;
                    pressed = released = -1;
                } else if (now > contact->time) {
                    // Estimate the delay only during established lateral tracking.
                    float rate = std::remainder(bearing - previousBearing, 360.f) * 1000 / (now - contact->time);
                    contact    = &r;
                    if (now - noticed >= 200 && std::abs(c.bearing) < 6 && std::abs(c.elevation) < 8) {
                        if (std::abs(rate) > 8 && std::abs(rate) < 100 && c.bearing * rate >= 0) {
                            add(&AimStats::lag, std::min(150.f, 1000 * c.bearing / rate));
                        } else if (std::abs(rate) < 5) {
                            // Normalize by apparent half width, not raw degrees.
                            float radius = std::atan2(16.f, c.range) * 57.29578f;
                            add(&AimStats::scatter, std::min(1.f, std::abs(c.bearing) / radius));
                        }
                    }
                }
                previousBearing = bearing;
                contact         = &r;
            } else if (r.kind == Kind::Sample) {
                if (pose && (pose->state.weapon != s.weapon || s.reloading)) {
                    contact = nullptr;
                }
                if (pose && contact && now > pose->time && now - pose->time <= 150) {
                    const float dt    = (now - pose->time) * .001f;
                    float       turn  = std::remainder(s.yaw - pose->state.yaw, 360.f);
                    float       error = std::remainder(previousBearing - pose->state.yaw, 360.f);
                    float       rate  = turn / dt;
                    if (std::abs(error) >= 5 && turn * error > 0 && std::abs(rate) >= 35 && std::abs(rate) <= 720) {
                        add(&AimStats::speed, std::abs(rate));
                        if (haveVelocity && std::abs(rate) > std::abs(velocity)) {
                            add(&AimStats::acceleration, std::min(8000.f, std::abs(rate - velocity) / dt));
                        }
                    }
                    velocity     = rate;
                    haveVelocity = true;
                }
                pose = &r;
            } else if (r.kind == Kind::Command && contact && pose && s.weapon == pose->state.weapon) {
                if (r.state.pressed & 1u) {
                    // Time to first press already includes acquisition. This replaces
                    // part of the reaction deadline rather than extending it.
                    if (!responded && now - noticed <= 1000) {
                        add(&AimStats::response, now - noticed);
                        responded = true;
                    }
                    if (released >= 0 && now - released <= 1500) {
                        add(&AimStats::pause, now - released);
                    }
                    pressed      = now;
                    float error  = std::abs(std::remainder(previousBearing - s.yaw, 360.f));
                    float radius = std::atan2(16.f, contact->cue.range) * 57.29578f;
                    if (error <= 2 * radius) {
                        add(&AimStats::trigger, error / radius);
                    }
                }
                if ((r.state.released & 1u) && pressed >= 0) {
                    if (now > pressed && now - pressed <= 3000) {
                        add(&AimStats::burst, now - pressed);
                    }
                    released = now;
                    pressed  = -1;
                }
            }
        }
    }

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
            bool   lost     = contact && !visible
                     && (recent(contact->time, 1800)
                         || (r.fragLaunch && action == Action::Fire && RecentFragContact(now, contact->time)));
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
                if (action == Action::Switch) {
                    result.back().outgoingClip = pose->clip;
                }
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
                // Preserve the last observed range for a throw without granting
                // a visible focus to gesture extraction or ordinary gunfire.
                if (action == Action::Fire && r.fragLaunch && RecentFragContact(now, contact->time)
                    && (contested < 0 || contact->time - contested > 200)) {
                    key.range = AimContext(key.weapon, contact->cue.range).second;
                    against = window.actors[contact->target - 1];
                }
                emit(Phase::Lost);
                key.range = 0;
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
