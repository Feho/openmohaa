#include "playerbot_combat_model.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace BotLearn
{
    namespace
    {
        float Sum(const Histogram& h)
        {
            return std::accumulate(h.begin(), h.end(), 0.f);
        }

        // Broadest first, so sparse estimates can use the preceding distribution as prior.
        std::vector<Key> Levels(Key k)
        {
            std::vector<Key> keys {k};
            auto             add = [&]
            {
                if (keys.back() != k) {
                    keys.push_back(k);
                }
            };
            k.history = Action::None;
            add();
            k.previous = Action::None;
            k.range = k.pressure = k.style = 0;
            add();
            if (k.family) {
                k.weapon = 0;
            }
            add();
            std::reverse(keys.begin(), keys.end());
            return keys;
        }

        size_t Nearest(const std::vector<Cluster>& styles, const Traits& traits, bool create)
        {
            float  best  = create && styles.size() < MaxStyles ? .35f : 100.f;
            size_t index = styles.size();
            for (size_t i = 0; i < styles.size(); ++i) {
                float distance = 0;
                for (size_t j = 0; j < traits.size(); ++j) {
                    float delta = styles[i].mean[j] - traits[j];
                    distance += delta * delta;
                }
                if (distance < best) {
                    best  = distance;
                    index = i;
                }
            }
            return index;
        }
    } // namespace

    float Measurement::Blend(float fallback, float deviation) const
    {
        // Sparse measurements stay close to the individual bot's profile.
        if (weight < 3) {
            return fallback;
        }
        const float spread = std::min(.5f * mean, std::sqrt(variance));
        return std::lerp(fallback, mean + deviation * spread, std::min(.85f, weight / (weight + 8.f)));
    }

    AimStats Model::AimFor(uint32_t weapon, float range) const
    {
        auto it = aiming.find(AimContext(weapon, range));
        return it == aiming.end() ? AimStats {} : it->second;
    }

    float Model::EquipmentWeight(uint32_t from, uint32_t to, float range) const
    {
        auto it = equipment.find({from, to, AimContext(to, range).second});
        return it == equipment.end() ? 0.f : it->second;
    }

    float Model::SwitchWeight(uint32_t from, uint32_t to, float range, int clip, bool hit) const
    {
        const auto  band  = AimContext(from, range).second;
        const float total = EquipmentWeight(from, to, range);
        auto        it    = switches.lower_bound({from, to, band, 0, 0});
        float       score = 0, contextual = 0;
        for (; it != switches.end(); ++it) {
            const auto [source, dest, distance, ammo, pressure] = it->first;
            if (source != from || dest != to || distance != band) {
                break;
            }
            contextual += it->second;
            if (ammo == ClipBand(clip) || !ammo) {
                score += it->second * (pressure == (hit ? 2 : 1) ? 1.f : .25f);
            }
        }
        // Snapshots from before contextual learning retain their observed pairs.
        return score + std::max(0.f, total - contextual);
    }

    float Model::SwitchChance(Key key, float evidence) const
    {
        auto  estimate = Query(key);
        float rate     = estimate.confidence * estimate.probability[size_t(Action::Switch)];
        // Exact pairs also apply while engaging, even when the phase has no switch clips.
        return std::min(.35f, std::max(rate, .04f * evidence));
    }

    void Learner::Accumulate(const BotCapture::Window& window)
    {
        if (!window.session.key || window.session.source != BotCapture::Source::Human || !candidate.rules
            || window.context.rules != candidate.rules
            || (sessions.size() >= BotCapture::MaxActors && !sessions.contains(window.session.key))) {
            ++skipped;
            return;
        }
        auto& session = sessions[window.session.key];
        if (session.weight < 4096) {
            LearnAim(window, session);
        }
        if (session.weight < 4096 && session.places.Observe(window, candidate.places)) {
            ++accepted;
        }
        std::set<std::tuple<Phase, Action, size_t, bool>> extracted;
        for (auto obs : ExtractEpisodes(window)) {
            const float weight = obs.quality * (obs.versusBot ? .5f : 1.f);
            if (session.weight + weight > 4096 || weight <= 0) {
                ++skipped;
                continue;
            }
            session.weight += weight;
            // Count a launch once, even when it also emits Engage or Cover.
            if ((obs.focus && obs.key.phase == Phase::Exposure)
                || (obs.key.phase == Phase::Lost && obs.key.range && obs.action == Action::Fire)) {
                const auto&    r    = window.records[obs.record];
                const uint32_t from = obs.action == Action::Switch ? obs.key.weapon : 0;
                if ((from || (obs.action == Action::Fire && r.fragLaunch)) && r.state.weapon) {
                    EquipmentKey key {from, r.state.weapon, obs.key.range};
                    if ((candidate.equipment.size() < MaxEquipment || candidate.equipment.contains(key))
                        && session.equipmentSamples[key] < 8) {
                        ++session.equipmentSamples[key];
                        auto& count = candidate.equipment[key];
                        const float increment = std::min(weight, 4096.f - count);
                        count += increment;
                        if (from && increment > 0) {
                            SwitchKey detail {
                                from, r.state.weapon, obs.key.range, ClipBand(obs.outgoingClip), obs.key.pressure
                            };
                            if (candidate.switches.size() < MaxSwitches || candidate.switches.contains(detail)) {
                                candidate.switches[detail] += increment;
                            }
                        }
                        ++accepted;
                    }
                }
            }
            if (obs.pace != Pace::Generic) {
                const size_t context = obs.key.phase == Phase::Investigate;
                auto&        samples = session.paceSamples[context];
                if (samples < 64) {
                    auto& stats = candidate.pace[context];
                    if (!samples++) {
                        ++stats.sessions;
                    }
                    if (obs.pace == Pace::Walk) {
                        stats.walk += weight;
                        stats.recentWalk += weight;
                    } else {
                        stats.run += weight;
                        stats.recentRun += weight;
                    }
                    ++accepted;
                }
            }
            for (size_t i = 0; i < obs.traits.size(); ++i) {
                session.traits[i] += (obs.traits[i] - session.traits[i]) * weight / session.weight;
            }
            if (!candidate.styles.empty()) {
                auto index = Nearest(candidate.styles, session.traits, false);
                if (candidate.styles[index].sessions >= 3) {
                    obs.key.style = index + 1;
                }
            }
            for (auto key : Levels(obs.key)) {
                // Reserve the last quarter for transferable contexts on long connections.
                size_t limit = key.pressure ? 768 : 1024;
                if (session.pending.size() >= limit && !session.pending.contains(key)) {
                    ++skipped;
                    continue;
                }
                auto& p = session.pending[key];
                if (p.used >= 4) {
                    ++skipped;
                    continue;
                }
                if (key == obs.key && p.gestures < 4) {
                    size_t entry   = 0;
                    auto   gesture = ExtractGesture(window, obs, &entry);
                    if (gesture && extracted.emplace(obs.key.phase, obs.action, entry, gesture->target).second
                        && candidate.gestures.Insert(candidate.rules, std::move(*gesture))) {
                        ++p.gestures;
                    }
                }
                p.counts[size_t(obs.action)] += weight;
                ++p.observations;
                p.squares += weight * weight;
                p.weight += weight;
                p.quality += weight * obs.quality;
                if (obs.versusBot) {
                    p.bots += weight;
                }
                ++accepted;
            }
        }
    }

    bool Learner::Disconnect(uint64_t id)
    {
        auto it = sessions.find(id);
        if (it == sessions.end()) {
            return false;
        }
        auto& session = it->second;
        Flush(session);
        bool changed = false;
        if (session.weight) {
            size_t index   = Nearest(candidate.styles, session.traits, true);
            bool   pending = index == candidate.styles.size();
            auto&  styles  = pending ? provisional : candidate.styles;
            if (pending) {
                index = Nearest(styles, session.traits, true);
            }
            if (index == styles.size()) {
                styles.emplace_back();
            }
            auto& cluster = styles[index];
            ++cluster.sessions;
            for (size_t i = 0; i < cluster.mean.size(); ++i) {
                cluster.mean[i] += (session.traits[i] - cluster.mean[i]) / cluster.sessions;
            }
            // Never serialize the vector of a single session.
            if (pending && cluster.sessions >= 3) {
                candidate.styles.push_back(cluster);
                provisional.erase(provisional.begin() + index);
                changed = true;
            } else {
                changed = !pending;
            }
        }
        sessions.erase(it);
        return changed;
    }

    void Learner::Merge(uint64_t ms)
    {
        candidate.Decay(ms);
        for (auto& entry : sessions) {
            Flush(entry.second);
        }
    }

    void Learner::Flush(Session& session)
    {
        for (auto& [key, p] : session.pending) {
            if (!p.weight) {
                continue;
            }
            if (candidate.buckets.size() >= (key.pressure ? MaxBuckets * 3 / 4 : MaxBuckets)
                && !candidate.buckets.contains(key)) {
                ++skipped;
                continue;
            }
            auto& b = candidate.buckets[key];
            if (!p.used) {
                ++b.sessions;
            }
            // Exact weighted bin sums avoid sampling error for discrete actions.
            float scale = std::min(1.f / p.observations, (4.f - p.used) / p.weight);
            for (size_t i = 1; i < Actions; ++i) {
                b.total[i] += p.counts[i] * scale;
                b.recent[i] += p.counts[i] * scale;
            }
            b.squares += p.squares * scale * scale;
            b.quality += p.quality * scale;
            b.bots += p.bots * scale;
            float used     = p.used + p.weight * scale;
            auto  retained = p.gestures;
            p              = {};
            p.used         = used;
            p.gestures     = retained;
        }
    }

    void Model::Decay(uint64_t ms)
    {
        elapsed += ms;
        float factor = std::exp2(-double(ms) / 86400000.);
        for (auto& p : pace) {
            p.recentWalk *= factor;
            p.recentRun *= factor;
        }
        for (auto& [key, b] : buckets) {
            for (auto& count : b.recent) {
                count *= factor;
            }
        }
    }

    Estimate Model::Query(Key key) const
    {
        Estimate result;
        for (auto level : Levels(key)) {
            auto it = buckets.find(level);
            if (it == buckets.end()) {
                continue;
            }
            const auto& b     = it->second;
            float       total = Sum(b.total), recent = Sum(b.recent);
            if (total <= 0 || b.squares <= 0) {
                continue;
            }
            float prior = result.support ? 8 : 0;
            float mix   = std::min(.25f, recent / total);
            for (size_t i = 1; i < Actions; ++i) {
                float count = (1 - mix) * b.total[i];
                if (recent) {
                    count += mix * total * b.recent[i] / recent;
                }
                result.probability[i] = (count + prior * result.probability[i]) / (total + prior);
            }
            result.support = total * total / b.squares;
            // The broader level is this estimate's prior. Sparse detail must not discard its confidence.
            result.confidence = std::max(
                result.confidence,
                result.support / (result.support + 30) * std::min(1.f, b.quality / total)
                    * std::min(1.f, b.sessions / 3.f)
            );
        }
        return result;
    }

    Action Model::SampleTransition(Key key, float gate, float draw, uint32_t wanted, uint32_t usable) const
    {
        auto estimate = Query(key);
        if (!(gate >= 0 && gate < estimate.confidence && draw >= 0 && draw < 1)) {
            return Action::None;
        }
        usable &= wanted;
        float lost = 0, kept = 0;
        for (size_t i = 1; i < Actions; ++i) {
            lost += wanted & ~usable & (1u << i) ? estimate.probability[i] : 0;
            kept += usable & (1u << i) ? estimate.probability[i] : 0;
        }
        if (kept > 0) {
            for (size_t i = 1; i < Actions; ++i) {
                if (wanted & (1u << i)) {
                    estimate.probability[i] *= usable & (1u << i) ? 1 + lost / kept : 0;
                }
            }
        }
        for (size_t i = 1; i < Actions; ++i) {
            if ((draw -= estimate.probability[i]) < 0) {
                return Action(i);
            }
        }
        return Action::None;
    }

    std::optional<Traits> Model::SampleStyle(float draw) const
    {
        float total = 0;
        for (auto& c : styles) {
            if (c.sessions >= 3) {
                total += c.sessions;
            }
        }
        if (draw >= 0 && draw < 1) {
            draw *= total;
            for (auto& c : styles) {
                if (c.sessions >= 3 && (draw -= c.sessions) < 0) {
                    return c.mean;
                }
            }
        }
        return {};
    }
} // namespace BotLearn
