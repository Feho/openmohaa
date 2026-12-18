#include "playerbot_combat_model.h"
#include "playerbot_container.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    namespace
    {
        constexpr uint32_t Left = 1u << 4, Right = 1u << 5;
        constexpr float    Rad = .01745329252f;

        constexpr size_t Size(size_t steps)
        {
            return 44 + 40 * steps;
        }

        bool Valid(const Features& f)
        {
            return f.known < 16 && f.previous < Action::Count && f.health >= 0 && f.health <= 100000 && f.ammo >= 0
                && f.ammo <= 100000 && f.range >= 0 && f.range <= 65536 && std::abs(f.bearing) <= 180;
        }

        bool Valid(const Gesture& g)
        {
            if (!g.weapon || !g.key.family || g.key.phase >= Phase::Count || g.key.action == Action::None
                || g.key.action >= Action::Count || !Valid(g.features) || !g.features.known
                || !(g.quality > 0 && g.quality <= 1) || g.steps.size() < 2 || g.steps.size() > Library::MaxSteps) {
                return false;
            }
            const auto& first = g.steps.front();
            const auto& last  = g.steps.back();
            if (first.ms || first.along || first.lateral || first.height || first.pressed || first.released
                || first.jump || !first.grounded || first.reloading || first.lean || last.ms < 100 || last.ms > 2000
                || !last.grounded || last.reloading || last.lean || ((first.held | last.held) & (Left | Right))) {
                return false;
            }
            auto prev     = &first;
            bool airborne = false, jumped = false;
            for (const auto& s : g.steps) {
                int dt = s.ms - prev->ms;
                if (dt < 0 || dt > BotRecording::MaxGap || s.stance > 2
                    || !(std::abs(s.lean) <= 90 && std::abs(s.yaw) <= 180 && std::abs(s.pitch) <= 180)
                    || (s.pressed != (s.held & ~prev->held)) || (s.released != (prev->held & ~s.held))
                    || !(
                        std::hypot(s.along - prev->along, s.lateral - prev->lateral, s.height - prev->height)
                        <= (dt ? BotRecording::MaxStep(dt) : 0)
                    )) {
                    return false;
                }
                airborne |= !s.grounded;
                jumped |= s.jump;
                prev = &s;
            }
            return g.key.action != Action::Jump || (jumped && airborne);
        }

        uint32_t Flip(uint32_t buttons)
        {
            return (buttons & ~(Left | Right)) | ((buttons & Left) << 1) | ((buttons & Right) >> 1);
        }
    } // namespace

    namespace
    {
        constexpr int      Flicker = 100, Longest = 2000;
        constexpr uint32_t Trigger = 3;

        int Sign(int value)
        {
            return (value > 0) - (value < 0);
        }

        // End a lean with its release, so that any gesture leaves a neutral pose.
        void CloseLean(std::vector<Step>& steps)
        {
            if (steps.size() < 2 || (!steps.back().lean && !(steps.back().held & (Left | Right)))) {
                return;
            }
            while (steps.size() > 2 && (steps.size() >= Library::MaxSteps || steps.back().ms > Longest - 50)) {
                steps.pop_back();
            }
            Step end     = steps.back();
            end.ms       = end.ms + 50;
            end.pressed  = 0;
            end.released = end.held & (Left | Right);
            end.held &= ~(Left | Right);
            end.lean = 0;
            steps.push_back(end);
        }

        // Drop poses that interpolation reproduces. Keep every control edge and short enough segments for route checks.
        void Compact(std::vector<Step>& steps)
        {
            std::vector<Step> kept;
            for (size_t i = 0; i < steps.size();) {
                kept.push_back(steps[i]);
                const Step& a    = steps[i];
                size_t      best = i + 1;
                for (size_t j = i + 2; j < steps.size(); ++j) {
                    const Step& b = steps[j];
                    const Step& m = steps[j - 1];
                    if (b.ms - a.ms > 250 || std::abs(b.height - a.height) > 12 || m.pressed || m.released
                        || m.stance != a.stance || m.grounded != a.grounded || m.jump != a.jump
                        || m.reloading != a.reloading || m.held != a.held) {
                        break;
                    }
                    bool straight = true;
                    for (size_t k = i + 1; k < j; ++k) {
                        const Step& c    = steps[k];
                        const float t    = float(c.ms - a.ms) / (b.ms - a.ms);
                        auto        near = [t](float from, float to, float value, float limit)
                        {
                            return std::abs(std::lerp(from, to, t) - value) <= limit;
                        };
                        const float turn = a.yaw + t * std::remainder(b.yaw - a.yaw, 360.f);
                        if (!near(a.along, b.along, c.along, 1) || !near(a.lateral, b.lateral, c.lateral, 1)
                            || !near(a.height, b.height, c.height, 2) || !near(a.pitch, b.pitch, c.pitch, 1)
                            || !near(a.lean, b.lean, c.lean, .5f)
                            || std::abs(std::remainder(turn - c.yaw, 360.f)) > 1) {
                            straight = false;
                            break;
                        }
                    }
                    if (!straight) {
                        break;
                    }
                    best = j;
                }
                i = best;
            }
            steps = std::move(kept);
        }
    } // namespace

    bool Shorten(Gesture& g, size_t count)
    {
        auto& steps = g.steps;
        if (g.key.action == Action::Jump || g.key.action >= Action::Fire || count < 2 || count > steps.size()
            || !steps[count - 1].grounded || steps[count - 1].reloading) {
            return false;
        }
        steps.resize(count);
        CloseLean(steps);
        return true;
    }

    std::optional<Gesture> ExtractGesture(const BotCapture::Window& w, const Observation& o, size_t *first)
    {
        using namespace BotCapture;
        if (w.session.source != Source::Human || w.actors.empty() || w.actors.front() != Source::Human || w.incomplete
            || o.record >= w.records.size() || o.focus > o.record || !o.key.family || !o.key.weapon) {
            return {};
        }
        const auto& records = w.records;
        const auto& anchor  = records[o.record];
        if (!anchor.owned || anchor.source != 1) {
            return {};
        }
        auto sampleBefore = [&](size_t i)
        {
            while (i-- && (records[i].kind != Kind::Sample || records[i].source != 1)) {}
            return i; // SIZE_MAX when there is none
        };
        // A shot carries no pose. Judge it by the trigger instead.
        const State& ref  = anchor.state;
        auto         same = [&](size_t i)
        {
            const State& s     = records[i].state;
            const bool   plain = s.stance == ref.stance && s.up <= 0;
            switch (o.action) {
            case Action::Hold:
                return plain && !s.forward && !s.right;
            case Action::Advance:
            case Action::Retreat:
                return plain && Sign(s.forward) == Sign(ref.forward) && !s.right;
            case Action::Strafe:
                return plain && Sign(s.right) == Sign(ref.right);
            case Action::Turn:
                {
                    const size_t before = sampleBefore(i);
                    return plain && !s.forward && !s.right && before < i
                        && std::abs(std::remainder(s.yaw - records[before].state.yaw, 360.f)) > 2;
                }
            case Action::Duck:
                return s.stance != 0;
            case Action::Lean:
                return s.lean * ref.lean > 0;
            case Action::Jump:
                return s.up > 0 || !s.grounded;
            case Action::Fire:
                return (s.buttons & Trigger) != 0;
            case Action::Reload:
                return s.reloading;
            default:
                return true;
            }
        };
        // Automatic and tapped shots both read as one burst.
        const int pause = o.action == Action::Fire ? 250 : Flicker;

        // Find the pose before the action began, which can be in the history of this window.
        size_t start = sampleBefore(o.record);
        if (o.action != Action::Switch) {
            int onset = anchor.time, gap = -1;
            while (start < o.record) {
                const int time = records[start].time;
                if (same(start)) {
                    onset = time;
                    gap   = -1;
                } else {
                    gap = gap < 0 ? time : std::min(gap, time);
                    if (onset - time >= pause) {
                        break;
                    }
                }
                const size_t before = sampleBefore(start);
                if (before > start) {
                    // Without an earlier pose the beginning of the action is unknown.
                    if (gap < 0) {
                        return {};
                    }
                    break;
                }
                start = before;
            }
            // Back to the last pose before the onset.
            while (start < o.record) {
                size_t next = start + 1;
                while (next < o.record && (records[next].kind != Kind::Sample || records[next].source != 1)) {
                    ++next;
                }
                if (next >= o.record || records[next].time >= onset) {
                    break;
                }
                start = next;
            }
        }
        if (start >= o.record) {
            return {};
        }

        // A targeted gesture cannot begin before its target was in sight.
        uint16_t focus = 0;
        size_t   cue   = 0;
        auto     sees  = [&](size_t i)
        {
            const auto& r = records[i];
            return r.kind == Kind::Contact && r.target == focus && (r.cue.visible & r.cue.checked);
        };
        if (o.focus) {
            cue   = o.focus - 1;
            focus = records[cue].target;
            if (!focus || focus > w.actors.size() || !sees(cue)) {
                return {};
            }
            for (size_t i = cue; i-- && records[cue].time - records[i].time <= 200;) {
                if (records[cue].time <= records[start].time) {
                    break;
                }
                if (records[i].kind == Kind::Contact && records[i].target != focus) {
                    break;
                }
                if (sees(i)) {
                    cue = i;
                }
            }
            while (records[start].time < records[cue].time) {
                size_t next = start + 1;
                while (next < o.record && (records[next].kind != Kind::Sample || records[next].source != 1)) {
                    ++next;
                }
                if (next >= o.record || records[next].time > records[cue].time) {
                    break;
                }
                start = next;
            }
            if (std::abs(records[start].time - records[cue].time) > 200) {
                return {};
            }
        }

        const auto& entry = records[start];
        const auto& a     = entry.state;
        if (entry.time < 0 || !a.grounded || a.up > 0 || a.lean || a.reloading
            || (uint32_t(a.weapon) != o.key.weapon && o.action != Action::Switch)) {
            return {};
        }
        if (first) {
            *first = start;
        }
        Gesture g;
        g.key       = {o.action, o.key.phase, uint32_t(a.weaponClass)};
        g.weapon    = a.weapon;
        g.quality   = o.quality;
        g.versusBot = o.versusBot;
        auto& f     = g.features;
        f.previous  = o.key.previous;
        f.known     = Features::Health;
        f.health    = a.health;
        if (a.clip >= 0) {
            f.known |= Features::Ammo;
            f.ammo = a.clip;
        }
        float basis = a.yaw, pitch = a.pitch;
        if (focus) {
            const auto& c = records[cue];
            g.target      = true;
            f.known |= Features::Range | Features::Bearing;
            f.range   = c.cue.range;
            f.bearing = c.cue.bearing;
            basis += f.bearing;
            pitch += c.cue.elevation;
        } else if (a.forward || a.right) {
            basis -= std::atan2(float(a.right), float(a.forward)) / Rad;
        }
        float  x = std::cos(basis * Rad), y = std::sin(basis * Rad);
        float  aim = basis, viewYaw = a.yaw, viewPitch = a.pitch;
        int    seen       = focus ? records[cue].time : 0;
        size_t lastSample = 0, changed = 0;
        int    changedAt = -1;
        bool   included = false, ended = false, begun = false;
        for (size_t i = start; i < records.size() && !ended; ++i) {
            const auto& r = records[i];
            if (r.time < entry.time || r.time - entry.time > Longest || g.steps.size() >= 2 * Library::MaxSteps) {
                ended = true;
                break;
            }
            if (r.source != 1) {
                continue;
            }
            if (focus && r.kind == Kind::Contact && i > cue && (r.cue.visible & r.cue.checked)) {
                if (r.target != focus) {
                    ended = i > o.record;
                    if (ended) {
                        break;
                    }
                    continue;
                }
                aim   = viewYaw + r.cue.bearing;
                pitch = viewPitch + r.cue.elevation;
                seen  = r.time;
            }
            included |= i == o.record;
            if (r.kind != Kind::Sample && r.kind != Kind::Command) {
                continue;
            }
            const auto& a2 = r.state;
            if ((focus && r.time - seen > 200) || (uint32_t(a2.weapon) != g.weapon && o.action != Action::Switch)) {
                ended = true;
                break;
            }
            Step s     = g.steps.empty() ? Step {} : g.steps.back();
            s.ms       = r.time - entry.time;
            s.pressed  = a2.buttons & ~s.held;
            s.released = s.held & ~a2.buttons;
            s.held     = a2.buttons;
            if (i == start) {
                s.pressed = 0;
            }
            if (r.kind == Kind::Sample) {
                if (a2.stance < 0 || a2.stance > 2) {
                    return {};
                }
                lastSample = g.steps.size() + 1;
                float dx = a2.origin.x - a.origin.x, dy = a2.origin.y - a.origin.y;
                s.along     = x * dx + y * dy;
                s.lateral   = y * dx - x * dy;
                s.height    = a2.origin.z - a.origin.z;
                viewYaw     = a2.yaw;
                viewPitch   = a2.pitch;
                s.yaw       = std::remainder(a2.yaw - aim, 360.f);
                s.pitch     = std::remainder(a2.pitch - pitch, 360.f);
                s.lean      = a2.lean;
                s.stance    = a2.stance;
                s.jump      = a2.up > 0;
                s.grounded  = a2.grounded;
                s.reloading = a2.reloading;
            }
            // A command may share its tick with the following authoritative pose.
            // Keep each edge, and use that pose for all edges on the tick.
            if (r.kind == Kind::Sample) {
                for (auto it = g.steps.rbegin(); it != g.steps.rend() && it->ms == s.ms; ++it) {
                    auto buttons = it->held, pressed = it->pressed, released = it->released;
                    *it          = s;
                    it->held     = buttons;
                    it->pressed  = pressed;
                    it->released = released;
                }
            }
            g.steps.push_back(s);
            if (r.kind != Kind::Sample || i == start) {
                continue;
            }
            if (o.action == Action::Switch) {
                ended =
                    i >= o.record && s.ms >= 100 && s.grounded && !s.reloading && !s.lean && !(s.held & (Left | Right));
                continue;
            }
            if (same(i)) {
                begun     = true;
                changedAt = -1;
            } else if (begun) {
                if (changedAt < 0) {
                    changedAt = r.time;
                    changed   = g.steps.size();
                }
                ended = i >= o.record && r.time - changedAt >= pause;
            }
        }
        // An action still under way belongs to the window that sees its end. Death is an end.
        if (!included || (!ended && changedAt < 0 && w.end != End::Death)) {
            return {};
        }
        auto& steps = g.steps;
        steps.resize(changedAt >= 0 ? changed : lastSample);
        const bool movement = o.action < Action::Jump;
        while (steps.size() > 1
               && ((movement && (steps.back().jump || steps.back().stance != steps[steps.size() - 2].stance))
                   || (o.action != Action::Reload && (!steps.back().grounded || steps.back().reloading)))) {
            steps.pop_back();
        }
        // Less than the shortest valid gesture. Do not pad it with a release.
        if (steps.empty() || steps.back().ms < 100) {
            return {};
        }
        Compact(steps);
        if (steps.size() > Library::MaxSteps) {
            steps.resize(Library::MaxSteps);
        }
        CloseLean(steps);
        if (!Valid(g)) {
            return {};
        }
        return g;
    }

    void Library::Add(Gesture g)
    {
        auto& group = groups[g.key];
        sizes.erase({group.size(), g.key});
        sizes.emplace(group.size() + 1, g.key);
        ++count;
        bytes += Size(g.steps.size());
        group.push_back(std::make_shared<const Gesture>(std::move(g)));
    }

    bool Library::Insert(uint64_t key, Gesture g)
    {
        if (!key || (rules && key != rules) || !Valid(g) || serial >= UINT32_MAX - 1) {
            return false;
        }
        rules         = key;
        g.id          = ++serial;
        auto incoming = g.key;
        Add(std::move(g));
        // Rotate within the most represented stratum. Never scan the library.
        while (count > MaxCount || bytes > MaxPayload || groups.at(incoming).size() > 64) {
            auto [n, k] = *sizes.rbegin();
            auto& group = groups.at(k);
            // Prefer replacing an older example of the same variant and entry pose.
            auto victim = group.begin();
            if (k == incoming && n > 1) {
                const auto& newest    = *group.back();
                auto        duplicate = std::find_if(
                    group.begin(),
                    group.end() - 1,
                    [&](const Entry& e)
                    {
                        return e->weapon == newest.weapon && e->target == newest.target
                            && e->steps.front().stance == newest.steps.front().stance
                            && std::signbit(e->steps.back().lateral) == std::signbit(newest.steps.back().lateral);
                    }
                );
                if (duplicate != group.end() - 1) {
                    victim = duplicate;
                }
            }
            bytes -= Size((*victim)->steps.size());
            group.erase(victim);
            --count;
            sizes.erase({n, k});
            if (n > 1) {
                sizes.emplace(n - 1, k);
            } else {
                groups.erase(k);
                if (k == incoming) {
                    return false;
                }
            }
        }
        return true;
    }

    namespace
    {
        bool Fits(const Gesture& g, const Query& q)
        {
            const int known = g.features.known & q.features.known;
            // Cadence and equipment edges belong to one weapon. Movement and view carry over within its class.
            return (g.weapon == q.weapon || g.key.action < Action::Fire) && g.target == q.target
                && g.steps.front().stance == q.stance && g.steps.back().ms * q.scale <= q.availableMs && known
                && (g.key.action >= Action::Jump || g.steps.back().ms >= q.minimumMs)
                && (!g.target || (known & Features::Bearing));
        }
    } // namespace

    std::vector<Library::Entry> Library::Examples(Action action, uint32_t family, bool untargeted) const
    {
        std::vector<Entry> result;
        for (auto it = groups.lower_bound({action, Phase {}, 0}); it != groups.end() && it->first.action == action;
             ++it) {
            if (family && it->first.family != family) {
                continue;
            }
            for (const auto& e : it->second) {
                if (!untargeted || !e->target) {
                    result.push_back(e);
                }
            }
        }
        return result;
    }

    uint32_t Library::Usable(Query q) const
    {
        uint32_t result = 0;
        if (rules != q.rules) {
            return result;
        }
        for (size_t i = 1; i < Actions; ++i) {
            q.key.action = Action(i);
            auto it      = groups.find(q.key);
            if (it != groups.end()
                && std::any_of(it->second.begin(), it->second.end(), [&](const Entry& e) { return Fits(*e, q); })) {
                result |= 1u << i;
            }
        }
        return result;
    }

    std::optional<Plan> Library::Adapt(const Query& q, uint32_t& seed, const Clearance& clear) const
    {
        auto it = groups.find(q.key);
        if (it == groups.end() || rules != q.rules || !clear || !Valid(q.features) || !(q.temperature > 0)
            || !std::isfinite(q.temperature) || !(q.scale >= .85f && q.scale <= 1.15f)) {
            return {};
        }

        struct Match {
            float          distance, weight;
            const Gesture *g;
        };

        // Borrow from the weapon class only when the exact variant has no example for this pose.
        const bool exact = std::any_of(
            it->second.begin(), it->second.end(), [&](const Entry& e) { return e->weapon == q.weapon && Fits(*e, q); }
        );
        std::vector<Match> pool;
        for (const auto& e : it->second) {
            const auto& g = *e;
            if (!Fits(g, q) || (exact && g.weapon != q.weapon)) {
                continue;
            }
            auto& a     = g.features;
            auto& b     = q.features;
            int   known = a.known & b.known;
            float sum   = 0;
            int   n     = 0;
            auto  add   = [&](int bit, float diff, float range)
            {
                if (known & bit) {
                    sum += std::min(1.f, std::abs(diff) / range);
                    ++n;
                }
            };
            add(Features::Health, a.health - b.health, 100);
            add(Features::Ammo, a.ammo - b.ammo, 30);
            add(Features::Range, a.range - b.range, 1024);
            add(Features::Bearing, std::remainder((q.mirror ? -a.bearing : a.bearing) - b.bearing, 360.f), 90);
            float d =
                sum / n + .15f * (4 - n) + .2f * (a.previous != b.previous) + std::abs(q.scale - 1) + .1f * q.mirror;
            bool repeat = g.id == q.lastId;
            pool.push_back({d + .5f * repeat, g.quality * (g.versusBot ? .5f : 1.f) * (repeat ? .25f : 1.f), &g});
        }
        std::sort(
            pool.begin(),
            pool.end(),
            [](auto& a, auto& b) { return std::tie(a.distance, a.g->id) < std::tie(b.distance, b.g->id); }
        );
        if (pool.size() > 8) {
            pool.resize(8);
        }
        for (int attempt = 0; attempt < 2 && !pool.empty(); ++attempt) {
            double total = 0;
            for (auto& m : pool) {
                if (!attempt) {
                    m.weight *= std::exp(-m.distance / q.temperature);
                }
                total += m.weight;
            }
            if (!(total > 0)) {
                return {};
            }
            seed          = 1664525u * seed + 1013904223u;
            double draw   = total * (double(seed) / 4294967296.);
            auto   chosen = std::find_if(pool.begin(), pool.end(), [&](auto& m) { return (draw -= m.weight) < 0; });
            if (chosen == pool.end()) {
                return {};
            }
            Plan plan {*chosen->g, q.scale};
            pool.erase(chosen);
            auto& steps = plan.gesture.steps;
            bool  safe  = true;
            // Interruption checks compare against the weapon in hand. Never borrow another trigger rhythm.
            const uint32_t trigger = plan.gesture.weapon == q.weapon ? 0 : 3;
            plan.gesture.weapon    = q.weapon;
            for (size_t i = 0; i < steps.size(); ++i) {
                auto& s = steps[i];
                s.held &= ~trigger;
                s.pressed &= ~trigger;
                s.released &= ~trigger;
                if (q.mirror) {
                    s.lateral  = -s.lateral;
                    s.yaw      = -s.yaw;
                    s.lean     = -s.lean;
                    s.held     = Flip(s.held);
                    s.pressed  = Flip(s.pressed);
                    s.released = Flip(s.released);
                }
                if (i && !clear(steps[i - 1], s, i + 1 == steps.size())) {
                    // A player also stops short of an obstacle. Keep a useful beginning if it ends well.
                    safe = i >= 2 && steps[i - 1].ms >= 300 && Shorten(plan.gesture, i)
                        && clear(steps[i - 2], steps[i - 1], true);
                    break;
                }
            }
            if (safe) {
                return plan;
            }
        }
        return {};
    }

    std::optional<Step> Plan::Advance(unsigned ms, std::vector<Step>& edges)
    {
        edges.clear();
        auto& steps = gesture.steps;
        if (ms < elapsed || next >= steps.size()) {
            return {};
        }
        elapsed = ms;
        while (next < steps.size() && steps[next].ms * scale <= ms) {
            auto& s = steps[next++];
            if (s.pressed || s.released
                || (next > 1
                    && (s.jump != steps[next - 2].jump || s.stance != steps[next - 2].stance
                        || s.reloading != steps[next - 2].reloading || s.grounded != steps[next - 2].grounded))) {
                edges.push_back(s);
            }
        }
        if (!next) {
            return {};
        }
        Step out    = steps[next - 1];
        out.pressed = out.released = 0;
        if (next < steps.size()) {
            auto& b     = steps[next];
            float t     = (ms / scale - out.ms) / (b.ms - out.ms);
            out.along   = std::lerp(out.along, b.along, t);
            out.lateral = std::lerp(out.lateral, b.lateral, t);
            out.height  = std::lerp(out.height, b.height, t);
            out.yaw     = std::remainder(out.yaw + t * std::remainder(b.yaw - out.yaw, 360.f), 360.f);
            out.pitch   = std::lerp(out.pitch, b.pitch, t);
            out.lean    = std::lerp(out.lean, b.lean, t);
        }
        return out;
    }

    std::string Library::Encode(uint64_t key) const
    {
        using namespace BotRecording;
        if (!key || key != rules) {
            return {};
        }
        Writer meta, rows;
        meta.Put(key, 8);
        meta.Put(1, 1); // human actors
        meta.Put(serial, 4);
        rows.bytes.reserve(bytes);
        for (auto& [k, group] : groups) {
            for (auto& e : group) {
                auto& g = *e;
                rows.Put(Size(g.steps.size()) - 4, 4);
                rows.Put(int(k.action), 1);
                rows.Put(int(k.phase), 1);
                rows.Put(k.family, 4);
                auto& f = g.features;
                rows.Put(f.known, 1);
                rows.Float(f.health);
                rows.Float(f.ammo);
                rows.Float(f.range);
                rows.Float(f.bearing);
                rows.Put(int(f.previous), 1);
                rows.Put(g.id, 4);
                rows.Put(g.weapon, 4);
                rows.Float(g.quality);
                rows.Put(g.target, 1);
                rows.Put(g.versusBot, 1);
                rows.Put(g.steps.size(), 2);
                for (auto& s : g.steps) {
                    rows.Put(s.ms, 2);
                    for (float v : {s.along, s.lateral, s.height, s.yaw, s.pitch, s.lean}) {
                        rows.Float(v);
                    }
                    rows.Put(s.held, 4);
                    rows.Put(s.pressed, 4);
                    rows.Put(s.released, 4);
                    rows.Put(s.stance, 1);
                    rows.Put(s.grounded | s.jump << 1 | s.reloading << 2, 1);
                }
            }
        }
        return WriteContainer(
            2,
            {
                {1, 1,               meta},
                {6, uint32_t(count), rows}
        }
        );
    }

    bool Library::Decode(std::string_view data, uint64_t key)
    {
        using namespace BotRecording;
        Sections sections {};
        if (!key || !OpenContainer(data, 2, (1 << 1) | (1 << 6), sections) || sections[1].count != 1
            || !sections[6].count || sections[6].count > MaxCount || sections[6].bytes.size() > MaxPayload) {
            return false;
        }
        Reader meta {sections[1].bytes}, rows {sections[6].bytes};
        if (meta.Get(8) != key || meta.Get(1) != 1) {
            return false;
        }
        Library lib;
        lib.rules  = key;
        lib.serial = meta.Get(4);
        if (!meta.Done() || lib.serial == UINT32_MAX) {
            return false;
        }
        std::set<uint32_t> ids;
        for (unsigned i = 0; i < sections[6].count; ++i) {
            Reader  r {rows.Read(rows.Get(4))};
            Gesture g;
            g.key.action = Action(r.Get(1));
            g.key.phase  = Phase(r.Get(1));
            g.key.family = r.Get(4);
            auto& f      = g.features;
            f.known      = r.Get(1);
            f.health     = r.Float();
            f.ammo       = r.Float();
            f.range      = r.Float();
            f.bearing    = r.Float();
            f.previous   = Action(r.Get(1));
            g.id         = r.Get(4);
            g.weapon     = r.Get(4);
            g.quality    = r.Float();
            auto target = r.Get(1), bot = r.Get(1), n = r.Get(2);
            if (!g.id || g.id > lib.serial || !ids.insert(g.id).second || target > 1 || bot > 1 || n > MaxSteps
                || lib.groups[g.key].size() >= 64) {
                return false;
            }
            g.target    = target;
            g.versusBot = bot;
            g.steps.resize(n);
            for (auto& s : g.steps) {
                s.ms       = r.Get(2);
                s.along    = r.Float();
                s.lateral  = r.Float();
                s.height   = r.Float();
                s.yaw      = r.Float();
                s.pitch    = r.Float();
                s.lean     = r.Float();
                s.held     = r.Get(4);
                s.pressed  = r.Get(4);
                s.released = r.Get(4);
                s.stance   = r.Get(1);
                auto flags = r.Get(1);
                if (flags > 7) {
                    return false;
                }
                s.grounded  = flags & 1;
                s.jump      = flags & 2;
                s.reloading = flags & 4;
            }
            if (!r.Done() || !Valid(g)) {
                return false;
            }
            lib.Add(std::move(g));
        }
        if (!rows.Done()) {
            return false;
        }
        *this = std::move(lib);
        return true;
    }
} // namespace BotLearn
