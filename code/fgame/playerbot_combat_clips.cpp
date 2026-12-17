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

    std::optional<Gesture> ExtractGesture(const BotCapture::Window& w, const Observation& o)
    {
        using namespace BotCapture;
        if (w.session.source != Source::Human || w.actors.empty() || w.actors.front() != Source::Human || w.incomplete
            || o.record >= w.records.size() || o.focus > o.record || !o.key.family || !o.key.weapon) {
            return {};
        }
        const auto& anchor = w.records[o.record];
        if (!anchor.owned || anchor.source != 1) {
            return {};
        }
        // Include the pose before the action, including edges between that pose and the label.
        size_t start = o.record;
        while (start && w.records[--start].kind != Kind::Sample) {}
        const auto& entry = w.records[start];
        const auto& a     = entry.state;
        if (entry.kind != Kind::Sample || entry.source != 1 || entry.time < 0 || !a.grounded || a.up > 0 || a.lean
            || a.reloading || (uint32_t(a.weapon) != o.key.weapon && o.action != Action::Switch)) {
            return {};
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
        float    basis = a.yaw, pitch = a.pitch;
        uint16_t focus = 0;
        if (o.focus) {
            const auto& c = w.records[o.focus - 1];
            focus         = c.target;
            if (!focus || focus > w.actors.size() || !(c.cue.visible & c.cue.checked)) {
                return {};
            }
            g.target = true;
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
        int    seen       = o.focus ? w.records[o.focus - 1].time : 0;
        bool   airborne   = false;
        size_t lastSample = 0;
        bool   included   = false;
        int    duration   = o.action == Action::Turn    ? 250
                          : o.action == Action::Retreat ? 1000
                          : o.action == Action::Strafe  ? 600
                                                        : 400;
        for (size_t i = start; i < w.records.size() && g.steps.size() < Library::MaxSteps; ++i) {
            const auto& r = w.records[i];
            if (r.time < entry.time || r.time - entry.time > 2000 || (i >= o.record && !r.owned)) {
                break;
            }
            if (r.source != 1) {
                continue;
            }
            if (g.target && r.kind == Kind::Contact && i >= o.record && (r.cue.visible & r.cue.checked)) {
                if (r.target != focus) {
                    break;
                }
                aim   = viewYaw + r.cue.bearing;
                pitch = viewPitch + r.cue.elevation;
                seen  = r.time;
            }
            if (i == o.record) {
                included = true;
            }
            if (r.kind != Kind::Sample && r.kind != Kind::Command) {
                continue;
            }
            if (g.target && r.time - seen > 200) {
                break;
            }
            const auto& a2 = r.state;
            if (uint32_t(a2.weapon) != g.weapon && o.action != Action::Switch) {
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
                airborne |= !s.grounded;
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
            if (i >= o.record && r.kind == Kind::Sample && s.ms >= 100 && s.grounded && !s.reloading && !s.lean
                && !(s.held & (Left | Right))
                && (airborne || s.ms >= duration || s.stance != a.stance || a2.right * a.right < 0
                    || a2.forward * a.forward < 0 || o.action == Action::Lean || o.action == Action::Reload)) {
                break;
            }
        }
        g.steps.resize(lastSample);
        if (!included || g.steps.empty() || g.steps.back().ms < anchor.time - entry.time || !Valid(g)) {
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

        std::vector<Match> pool;
        for (const auto& e : it->second) {
            const auto& g = *e;
            if (g.weapon != q.weapon || g.target != q.target || g.steps.front().stance != q.stance
                || g.steps.back().ms * q.scale > q.availableMs) {
                continue;
            }
            auto& a     = g.features;
            auto& b     = q.features;
            int   known = a.known & b.known;
            if (!known || (g.target && !(known & Features::Bearing))) {
                continue;
            }
            float sum = 0;
            int   n   = 0;
            auto  add = [&](int bit, float diff, float range)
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
            for (size_t i = 0; i < steps.size(); ++i) {
                auto& s = steps[i];
                if (q.mirror) {
                    s.lateral  = -s.lateral;
                    s.yaw      = -s.yaw;
                    s.lean     = -s.lean;
                    s.held     = Flip(s.held);
                    s.pressed  = Flip(s.pressed);
                    s.released = Flip(s.released);
                }
                if (i && !clear(steps[i - 1], s, i + 1 == steps.size())) {
                    safe = false;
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
