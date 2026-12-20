#include "playerbot_learning_store.h"
#include "playerbot_container.h"
#include <cmath>
#include <fstream>
#include <numeric>

namespace BotLearn
{
    using namespace BotRecording;
    namespace fs = std::filesystem;

    namespace
    {
        constexpr int ModelKind = 3;

        bool Valid(float n)
        {
            return std::isfinite(n) && n >= 0 && n <= 1e10f;
        }
    } // namespace

    std::string Encode(const Model& model)
    {
        if (model.aiming.size() > MaxAimContexts || model.places.size() > MaxPlaces || model.buckets.size() > MaxBuckets
            || model.styles.size() > MaxStyles) {
            return {};
        }
        Writer meta, rows, manifest;
        meta.Put(model.rules, 8);
        meta.Put(1, 1); // human observations only
        manifest.Put(model.generation, 8);
        manifest.Put(model.elapsed, 8);
        manifest.Put(model.styles.size(), 1);
        for (auto& style : model.styles) {
            manifest.Put(style.sessions, 4);
            for (auto v : style.mean) {
                manifest.Float(v);
            }
        }
        for (auto& [k, b] : model.buckets) {
            rows.Put(k.family, 4);
            rows.Put(k.weapon, 4);
            rows.Put(int(k.phase), 1);
            rows.Put(int(k.previous), 1);
            rows.Put(int(k.history), 1);
            rows.Put(k.range, 1);
            rows.Put(k.pressure, 1);
            rows.Put(k.style, 1);
            rows.Put(b.sessions, 4);
            rows.Float(b.squares);
            rows.Float(b.quality);
            rows.Float(b.bots);
            for (auto v : b.total) {
                rows.Float(v);
            }
            for (auto v : b.recent) {
                rows.Float(v);
            }
        }
        if (model.equipment.size() > MaxEquipment || model.switches.size() > MaxSwitches) {
            return {};
        }
        Writer pairs;
        for (const auto& [key, count] : model.switches) {
            auto [from, to, range, ammo, pressure] = key;
            pairs.Put(from, 4);
            pairs.Put(to, 4);
            pairs.Put(range, 1);
            pairs.Put(ammo, 1);
            pairs.Put(pressure, 1);
            pairs.Float(count);
        }
        OutputSection switches {12, uint32_t(model.switches.size()), pairs, true};
        Writer choices;
        for (const auto& [key, count] : model.equipment) {
            choices.Put(std::get<0>(key), 4);
            choices.Put(std::get<1>(key), 4);
            choices.Put(std::get<2>(key), 1);
            choices.Float(count);
        }
        OutputSection equipment {11, uint32_t(model.equipment.size()), choices, true};
        Writer aim;
        for (auto [key, stats] : model.aiming) {
            aim.Put(key.first, 4);
            aim.Put(key.second, 1);
            for (auto metric : stats.Fields()) {
                aim.Float(metric->mean);
                aim.Float(metric->weight);
                aim.Float(metric->variance);
            }
        }
        OutputSection aiming {10, uint32_t(model.aiming.size()), aim, true};
        Writer        pace;
        for (const auto& p : model.pace) {
            pace.Float(p.walk);
            pace.Float(p.run);
            pace.Float(p.recentWalk);
            pace.Float(p.recentRun);
            pace.Put(p.sessions, 4);
        }
        OutputSection contexts {5, uint32_t(model.pace.size()), pace, true};
        Writer        spatial;
        for (auto& [cell, p] : model.places) {
            spatial.Put(std::get<0>(cell), 8);
            for (float v : {p.spot.x, p.spot.y, p.spot.z}) {
                spatial.Float(v);
            }
            for (auto n : {p.visits, p.samples, p.exposed, p.pauses, p.crouched, p.jumps}) {
                spatial.Put(n, 2);
            }
            for (auto n : p.arrivals) {
                spatial.Put(n, 2);
            }
            for (auto n : p.gaze) {
                spatial.Put(n, 2);
            }
        }
        OutputSection metadata {1, 1, meta};
        OutputSection distributions {7, uint32_t(model.buckets.size()), rows};
        OutputSection cells {8, uint32_t(model.places.size()), spatial};
        OutputSection info {9, 1, manifest};
        if (model.gestures.Count()) {
            Writer library {model.gestures.Encode(model.rules)};
            if (library.bytes.empty()) {
                return {};
            }
            return WriteContainer(
                ModelKind,
                {
                    metadata, contexts, {6, 1, library},
                      distributions, cells, info, aiming, equipment, switches
            }
            );
        }
        return WriteContainer(ModelKind, {metadata, contexts, distributions, cells, info, aiming, equipment, switches});
    }

    bool Decode(std::string_view bytes, uint64_t rules, Model& result)
    {
        Sections sections {};
        if (!rules
            || !OpenContainer(
                bytes,
                ModelKind,
                (1 << 1) | (1 << 7) | (1 << 9),
                sections,
                (1 << 5) | (1 << 6) | (1 << 8) | (1 << 10) | (1 << 11) | (1 << 12)
            )
            || sections[1].count != 1 || sections[9].count != 1 || sections[7].count > MaxBuckets) {
            return false;
        }
        Reader meta {sections[1].bytes}, rows {sections[7].bytes}, manifest {sections[9].bytes};
        if (meta.Get(8) != rules || meta.Get(1) != 1 || !meta.Done()) {
            return false;
        }
        Model model;
        if (sections[6].bytes.data() && (sections[6].count != 1 || !model.gestures.Decode(sections[6].bytes, rules))) {
            return false;
        }
        if (sections[11].bytes.data()) {
            Reader choices {sections[11].bytes};
            if (sections[11].count > MaxEquipment) {
                return false;
            }
            for (unsigned i = 0; i < sections[11].count; ++i) {
                EquipmentKey key {choices.Get(4), choices.Get(4), choices.Get(1)};
                auto [from, to, band] = key;
                float count           = choices.Float();
                if (!to || from == to || !band || band > 3 || !(count > 0 && count <= 4096)
                    || !model.equipment.emplace(key, count).second) {
                    return false;
                }
            }
            if (!choices.Done()) {
                return false;
            }
        }
        if (sections[12].bytes.data()) {
            Reader pairs {sections[12].bytes};
            if (sections[12].count > MaxSwitches) {
                return false;
            }
            auto remaining = model.equipment;
            for (unsigned i = 0; i < sections[12].count; ++i) {
                SwitchKey key {pairs.Get(4), pairs.Get(4), pairs.Get(1), pairs.Get(1), pairs.Get(1)};
                auto [from, to, range, ammo, pressure] = key;
                float count                            = pairs.Float();
                auto  parent                           = remaining.find({from, to, range});
                if (!from || ammo > 3 || !pressure || pressure > 2 || parent == remaining.end()
                    || !(count > 0 && count <= parent->second) || !model.switches.emplace(key, count).second) {
                    return false;
                }
                parent->second -= count;
            }
            if (!pairs.Done()) {
                return false;
            }
        }
        if (sections[10].bytes.data()) {
            Reader aim {sections[10].bytes};
            if (sections[10].count > MaxAimContexts) {
                return false;
            }
            for (unsigned i = 0; i < sections[10].count; ++i) {
                AimKey key {aim.Get(4), aim.Get(1)};
                if (!key.first || !key.second || key.second > 3 || model.aiming.contains(key)) {
                    return false;
                }
                for (auto metric : model.aiming[key].Fields()) {
                    metric->mean     = aim.Float();
                    metric->weight   = aim.Float();
                    metric->variance = aim.Float();
                    if (!Valid(metric->variance) || !Valid(metric->mean) || metric->mean > 8000
                        || !Valid(metric->weight) || metric->weight > 512) {
                        return false;
                    }
                }
            }
            if (!aim.Done()) {
                return false;
            }
        }
        if (sections[5].bytes.data()) {
            Reader pace {sections[5].bytes};
            if (sections[5].count != model.pace.size()) {
                return false;
            }
            for (auto& p : model.pace) {
                p.walk       = pace.Float();
                p.run        = pace.Float();
                p.recentWalk = pace.Float();
                p.recentRun  = pace.Float();
                p.sessions   = pace.Get(4);
                if (!Valid(p.walk) || !Valid(p.run) || !Valid(p.recentWalk) || !Valid(p.recentRun)
                    || p.recentWalk > p.walk || p.recentRun > p.run || p.walk + p.run > 64.f * p.sessions
                    || p.walk + p.run < .25f * p.sessions) {
                    return false;
                }
            }
            if (!pace.Done()) {
                return false;
            }
        }
        Reader spatial {sections[8].bytes};
        if (sections[8].count > MaxPlaces) {
            return false;
        }
        for (size_t i = 0; i < sections[8].count; ++i) {
            auto  map = spatial.Get(8);
            Place p;
            p.spot    = {spatial.Float(), spatial.Float(), spatial.Float()};
            auto cell = Locate(map, p.spot);
            for (auto n : {&p.visits, &p.samples, &p.exposed, &p.pauses, &p.crouched, &p.jumps}) {
                *n = spatial.Get(2);
            }
            for (auto& n : p.arrivals) {
                n = spatial.Get(2);
            }
            for (auto& n : p.gaze) {
                n = spatial.Get(2);
            }
            if (!cell || !spatial.ok || !p.samples || p.visits > p.samples || p.exposed > p.samples
                || p.pauses > p.samples || p.crouched > p.samples || p.jumps > p.samples
                || std::accumulate(p.arrivals.begin(), p.arrivals.end(), 0) > p.visits
                || std::accumulate(p.gaze.begin(), p.gaze.end(), 0) != p.samples
                || !model.places.emplace(*cell, p).second) {
                return false;
            }
        }
        if (!spatial.Done()) {
            return false;
        }
        model.rules      = rules;
        model.generation = manifest.Get(8);
        model.elapsed    = manifest.Get(8);
        size_t styles    = manifest.Get(1);
        if (styles > MaxStyles || model.generation >= (1ull << 62) || model.elapsed >= (1ull << 62)) {
            return false;
        }
        model.styles.resize(styles);
        for (auto& c : model.styles) {
            c.sessions = manifest.Get(4);
            if (c.sessions < 3 || c.sessions > 1000000000) {
                return false;
            }
            for (auto& v : c.mean) {
                v = manifest.Float();
                if (!Valid(v) || v > 1) {
                    return false;
                }
            }
        }
        if (!manifest.Done()) {
            return false;
        }
        for (size_t i = 0; i < sections[7].count; ++i) {
            Key k;
            k.family   = rows.Get(4);
            k.weapon   = rows.Get(4);
            k.phase    = Phase(rows.Get(1));
            k.previous = Action(rows.Get(1));
            k.history  = Action(rows.Get(1));
            k.range    = rows.Get(1);
            k.pressure = rows.Get(1);
            k.style    = rows.Get(1);
            if (k.phase >= Phase::Count || k.previous >= Action::Count || k.history >= Action::Count || k.range > 3
                || k.pressure > 2 || k.style > styles || (k.style && model.styles[k.style - 1].sessions < 3)
                || model.buckets.contains(k)) {
                return false;
            }
            auto& b    = model.buckets[k];
            b.sessions = rows.Get(4);
            b.squares  = rows.Float();
            b.quality  = rows.Float();
            b.bots     = rows.Float();
            for (auto& v : b.total) {
                v = rows.Float();
            }
            for (auto& v : b.recent) {
                v = rows.Float();
            }
            for (size_t j = 0; j < Actions; ++j) {
                if (!Valid(b.total[j]) || !Valid(b.recent[j]) || b.recent[j] > b.total[j]) {
                    return false;
                }
            }
            float sum = std::accumulate(b.total.begin(), b.total.end(), 0.f);
            if (!rows.ok || b.total[0] || !b.sessions || b.sessions > 1000000000 || !Valid(b.squares)
                || !Valid(b.quality) || !Valid(b.bots) || sum <= 0 || sum > b.sessions * 4.001f
                || b.squares < sum / 100000.f || b.squares > sum * 1.001f || b.quality > sum * 1.001f
                || b.bots > sum * 1.001f) {
                return false;
            }
        }
        if (!rows.Done()) {
            return false;
        }
        result = std::move(model);
        return true;
    }

    Store::Store(fs::path directory, uint64_t key, uint64_t bytes)
        : root(std::move(directory))
        , prefix("model-" + std::to_string(key) + "-")
        , rules(key)
        , quota(bytes)
    {}

    bool Store::Fits(uint64_t bytes) const
    {
        std::error_code ec;
        if (root.empty() || bytes > quota || fs::is_symlink(root, ec) || fs::is_symlink(root.parent_path(), ec)) {
            return false;
        }
        if (!fs::exists(root, ec)) {
            return !ec;
        }
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_symlink(ec) || ec) {
                return false;
            }
            if (it->is_directory(ec)) {
                continue;
            }
            auto size = it->file_size(ec);
            if (ec || size > quota - bytes) {
                return false;
            }
            bytes += size;
        }
        return !ec;
    }

    std::string Store::Read(std::string name) const
    {
        std::error_code ec;
        auto            path = root / name;
        if (root.empty() || fs::is_symlink(root.parent_path(), ec) || fs::is_symlink(root, ec)
            || fs::is_symlink(path, ec) || !fs::is_regular_file(path, ec)) {
            return {};
        }
        auto size = fs::file_size(path, ec);
        if (ec || !size || size > MaxBytes) {
            return {};
        }
        std::ifstream file(path, std::ios::binary);
        std::string   bytes(size, 0);
        if (!file.read(bytes.data(), size) || file.peek() != EOF) {
            return {};
        }
        return bytes;
    }

    bool Store::Write(std::string name, std::string_view data) const
    {
        if (data.empty() || !Fits(data.size())) {
            return false;
        }
        std::error_code ec;
        fs::create_directories(root, ec);
        if (ec) {
            return false;
        }
        auto temp = name + ".new";
        fs::remove(root / temp, ec);
        if (ec) {
            return false;
        }
        std::ofstream out(root / temp, std::ios::binary);
        out.write(data.data(), data.size());
        out.close();
        if (!out || Read(temp) != data) {
            fs::remove(root / temp, ec);
            return false;
        }
        fs::rename(root / temp, root / name, ec);
        return !ec;
    }

    bool Store::LoadSlot(int index, Model& model) const
    {
        auto name  = prefix + std::to_string(index);
        auto bytes = Read(name + ".bhi");
        if (bytes.size() < 24 || Read(name + ".commit") != bytes.substr(0, 24)) {
            return false;
        }
        return Decode(bytes, rules, model) && model.generation;
    }

    bool Store::Load(Model& model, bool *invalid)
    {
        Model a, b;
        bool  first = LoadSlot(0, a), second = LoadSlot(1, b);
        if (invalid) {
            std::error_code ec;
            *invalid = !root.empty()
                    && ((!first && fs::exists(root / (prefix + "0.commit"), ec))
                        || (!second && fs::exists(root / (prefix + "1.commit"), ec)));
        }
        if (!first && !second) {
            return false;
        }
        slot       = first && (!second || a.generation > b.generation) ? 0 : 1;
        model      = std::move(slot ? b : a);
        generation = model.generation;
        return true;
    }

    bool Store::Previous(Model& model) const
    {
        return slot >= 0 && LoadSlot(1 - slot, model) && model.generation < generation;
    }

    bool Store::Publish(Model& model)
    {
        if (model.rules != rules) {
            return false;
        }
        int   next = slot == 0 ? 1 : 0;
        auto  name = prefix + std::to_string(next);
        Model verified;
        auto  original   = model.generation;
        model.generation = generation + 1;
        auto bytes       = Encode(model);
        model.generation = original;
        if (!Decode(bytes, rules, verified)) {
            return false;
        }
        if (!Fits(bytes.size() + 24) || !Write(name + ".bhi", bytes) || !Decode(Read(name + ".bhi"), rules, verified)
            || !Write(name + ".commit", bytes.substr(0, 24))) {
            return false;
        }
        slot       = next;
        generation = model.generation = verified.generation;
        return true;
    }

    bool Store::Export(const Model& model) const
    {
        return model.rules == rules && Write("export.bhi", Encode(model));
    }

    bool Store::Import(Model& model) const
    {
        return Decode(Read("import.bhi"), rules, model);
    }

    bool Store::Frozen() const
    {
        std::error_code ec;
        return !root.empty() && (fs::exists(root / "frozen", ec) || ec);
    }

    bool Store::Freeze(bool value) const
    {
        if (value) {
            return Write("frozen", "1");
        }
        std::error_code ec;
        if (root.empty() || fs::is_symlink(root, ec) || fs::is_symlink(root.parent_path(), ec)) {
            return false;
        }
        fs::remove(root / "frozen", ec);
        return !ec;
    }
} // namespace BotLearn
