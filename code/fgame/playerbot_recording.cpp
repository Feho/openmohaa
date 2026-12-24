#include "playerbot_container.h"
#include "playerbot_recording.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>

namespace BotRecording
{
    namespace
    {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        constexpr size_t   HeaderSize = 24;
        constexpr size_t   SampleSize = 46;
        constexpr uint16_t Sequence   = 1;
        constexpr uint16_t Metadata = 1, Participants = 2, Samples = 3, Throws = 4, Events = 5;

        uint32_t Checksum(std::string_view bytes)
        {
            static constexpr auto table = []
            {
                std::array<uint32_t, 256> entries {};
                for (uint32_t i = 0; i < entries.size(); ++i) {
                    uint32_t c = i;
                    for (int bit = 0; bit < 8; ++bit) {
                        c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
                    }
                    entries[i] = c;
                }
                return entries;
            }();
            uint32_t crc = 0xffffffff;
            for (size_t i = 0; i < bytes.size(); ++i) {
                if (i < 20 || i >= 24) {
                    crc ^= static_cast<unsigned char>(bytes[i]);
                }
                crc = (crc >> 8) ^ table[crc & 255];
            }
            return ~crc;
        }

    } // namespace

    std::string WriteContainer(uint16_t kind, const std::vector<OutputSection>& sections)
    {
        size_t total = HeaderSize;
        for (const auto& section : sections) {
            total += 12 + section.payload.bytes.size();
            if (total > MaxBytes) {
                return {};
            }
        }
        Writer file {"BHI1"};
        file.bytes.reserve(total);
        file.Put(1, 2);
        file.Put(kind, 2);
        file.Put(sections.size(), 4);
        file.Put(total, 8);
        file.Put(0, 4);
        for (const auto& section : sections) {
            file.Section(section.type, section.count, section.payload, section.optional);
        }
        Writer crc;
        crc.Put(Checksum(file.bytes), 4);
        file.bytes.replace(20, 4, crc.bytes);
        return file.bytes;
    }

    // Bit positions match section IDs. Only sections understood by this decoder are required.
    bool OpenContainer(std::string_view bytes, uint16_t kind, unsigned required, Sections& sections, unsigned accepted)
    {
        if (bytes.size() < HeaderSize || bytes.size() > MaxBytes) {
            return false;
        }
        Reader file {bytes};
        if (file.Read(4) != "BHI1" || file.Get(2) != 1 || file.Get(2) != kind) {
            return false;
        }
        const auto count = file.Get(4);
        if (count > 64 || file.Get(8) != bytes.size() || file.Get(4) != Checksum(bytes)) {
            return false;
        }
        unsigned seen = 0;
        for (size_t i = 0; i < count; ++i) {
            const auto type    = file.Get(2);
            const auto flags   = file.Get(2);
            const auto length  = file.Get(4);
            const auto records = file.Get(4);
            const auto data    = file.Read(length);
            if (!file.ok || flags > 1) {
                return false;
            }
            if (type >= sections.size() || !((required | accepted) & (1u << type))) {
                if (!flags) {
                    return false;
                }
                continue;
            }
            if (seen & (1u << type)) {
                return false;
            }
            seen |= 1u << type;
            sections[type] = {data, static_cast<uint32_t>(records)};
        }
        return file.Done() && (seen & required) == required;
    }

    namespace
    {
        bool ValidWeapon(const std::string& weapon)
        {
            return weapon.size() <= 128
                && std::all_of(
                       weapon.begin(),
                       weapon.end(),
                       [](unsigned char c) { return c >= 32 && c < 127 && c != '"' && c != ';'; }
                );
        }

        bool Valid(const Take& take)
        {
            if (!ValidMap(take.map) || take.interval < 1 || take.interval > MaxGap
                || (take.team != "ffa" && take.team != "axis" && take.team != "allies") || !ValidWeapon(take.weapon)
                || take.samples.size() < 2 || take.samples.size() > MaxSamples || take.samples.front().time != 0) {
                return false;
            }
            const Sample *prev = nullptr;
            for (const auto& s : take.samples) {
                auto bounded = [](float v, float limit)
                {
                    return std::isfinite(v) && std::abs(v) <= limit;
                };
                auto key = [](int v)
                {
                    return v >= -127 && v <= 127;
                };
                if (!bounded(s.x, 16384) || !bounded(s.y, 16384) || !bounded(s.z, 16384) || !bounded(s.pitch, 90)
                    || !bounded(s.yaw, 360) || !key(s.forwardmove) || !key(s.rightmove) || !key(s.upmove) || s.lean < -1
                    || s.lean > 1 || s.stance < BotSequenceStance::Stand || s.stance > BotSequenceStance::Prone
                    || s.grenade > BotThrow::Secondary || (s.marks & ~(BOT_SEQ_MARK_FIRE | BOT_SEQ_MARK_HURT))
                    || s.time < 0 || s.time > MaxDuration + MaxGap) {
                    return false;
                }
                if (prev) {
                    const int   dt = s.time - prev->time;
                    const float dx = s.x - prev->x, dy = s.y - prev->y, dz = s.z - prev->z;
                    const float limit = MaxStep(dt);
                    if (dt <= 0 || dt > MaxGap || dx * dx + dy * dy + dz * dz > limit * limit) {
                        return false;
                    }
                }
                prev = &s;
            }
            if (take.events.size() > MaxEvents) {
                return false;
            }
            int time = 0;
            for (const auto& event : take.events) {
                if (!ValidEvent(event) || event.time < time || event.time > take.samples.back().time) {
                    return false;
                }
                time = event.time;
            }
            return true;
        }
    } // namespace

    bool ValidMap(std::string_view map)
    {
        return !map.empty() && map.size() < 64 && map.front() != '/' && map.back() != '/' && map.find("//") == map.npos
            && std::all_of(
                map.begin(),
                map.end(),
                [](unsigned char c)
                {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/'
                        || c == '_' || c == '-';
                }
            );
    }

    bool ValidEvent(const BotTakeEvent& event)
    {
        const auto bounded = [](float v)
        {
            return std::isfinite(v) && std::abs(v) <= 16384;
        };
        return event.kind <= BotTakeEventKind::Reload && event.time >= 0 && ValidWeapon(event.weapon)
            && bounded(event.x) && bounded(event.y) && bounded(event.z);
    }

    std::string Encode(const Take& take)
    {
        if (!Valid(take)) {
            return {};
        }
        Writer meta, actors, samples, throws, events;
        meta.Text(take.map);
        meta.Text(take.team);
        meta.Text(take.weapon);
        meta.Put(take.interval, 2);
        meta.Put(take.automatic, 1);
        actors.Put(1, 2);
        actors.Put(take.bot ? 2 : 1, 1);
        for (const auto& s : take.samples) {
            samples.Put(s.time, 4);
            samples.Put(1, 2);
            samples.Float(s.x);
            samples.Float(s.y);
            samples.Float(s.z);
            samples.Float(s.pitch);
            samples.Float(s.yaw);
            samples.Put(s.forwardmove, 1);
            samples.Put(s.rightmove, 1);
            samples.Put(s.upmove, 1);
            samples.Put(s.lean, 1);
            samples.Put(static_cast<int>(s.stance), 1);
            samples.Put(s.run, 1);
            samples.Put(s.onGround, 1);
            samples.Put(s.marks, 1);
            samples.Put(s.buttons, 4);
            samples.Put(s.pressed, 4);
            samples.Put(s.released, 4);
        }
        const OutputSection        metadata {Metadata, 1, meta}, participants {Participants, 1, actors};
        const OutputSection        track {Samples, static_cast<uint32_t>(take.samples.size()), samples};
        std::vector<OutputSection> sections {metadata, participants, track};
        // Keep v1 samples intact. Earlier readers skip these optional sections.
        if (std::any_of(
                take.samples.begin(), take.samples.end(), [](const auto& s) { return s.grenade != BotThrow::None; }
            )) {
            for (const auto& s : take.samples) {
                throws.Put(static_cast<uint8_t>(s.grenade), 1);
            }
            sections.push_back({Throws, track.count, throws, true});
        }
        if (!take.events.empty()) {
            for (const auto& event : take.events) {
                events.Put(static_cast<uint8_t>(event.kind), 1);
                events.Put(event.time, 4);
                events.Text(event.weapon);
                events.Float(event.x);
                events.Float(event.y);
                events.Float(event.z);
            }
            sections.push_back({Events, static_cast<uint32_t>(take.events.size()), events, true});
        }
        return WriteContainer(Sequence, sections);
    }

    bool Decode(std::string_view bytes, Take& result)
    {
        Sections sections {};
        if (!OpenContainer(
                bytes,
                Sequence,
                (1 << Metadata) | (1 << Participants) | (1 << Samples),
                sections,
                (1 << Throws) | (1 << Events)
            )) {
            return false;
        }
        const auto& records = sections[Samples];
        if (sections[Metadata].count != 1 || sections[Participants].count != 1 || records.count > MaxSamples
            || records.bytes.size() != records.count * SampleSize) {
            return false;
        }
        Take   take;
        Reader meta {sections[Metadata].bytes}, actors {sections[Participants].bytes}, samples {records.bytes};
        take.map             = meta.Text();
        take.team            = meta.Text();
        take.weapon          = meta.Text();
        take.interval        = meta.Get(2);
        const auto automatic = meta.Get(1);
        if (!meta.Done() || automatic > 1 || actors.Get(2) != 1) {
            return false;
        }
        const auto source = actors.Get(1);
        if (!actors.Done() || (source != 1 && source != 2)) {
            return false;
        }
        take.bot       = source == 2;
        take.automatic = automatic != 0;
        take.samples.resize(records.count);
        for (auto& s : take.samples) {
            s.time = static_cast<int>(samples.Get(4));
            if (samples.Get(2) != 1) {
                return false;
            }
            s.x            = samples.Float();
            s.y            = samples.Float();
            s.z            = samples.Float();
            s.pitch        = samples.Float();
            s.yaw          = samples.Float();
            s.forwardmove  = samples.SignedByte();
            s.rightmove    = samples.SignedByte();
            s.upmove       = samples.SignedByte();
            s.lean         = samples.SignedByte();
            s.stance       = static_cast<BotSequenceStance>(samples.Get(1));
            const auto run = samples.Get(1), ground = samples.Get(1);
            if (run > 1 || ground > 1) {
                return false;
            }
            s.run      = run;
            s.onGround = ground;
            s.marks    = samples.Get(1);
            s.buttons  = samples.Get(4);
            s.pressed  = samples.Get(4);
            s.released = samples.Get(4);
        }
        const auto& throws = sections[Throws];
        if (throws.bytes.data()) {
            if (throws.count != records.count || throws.bytes.size() != records.count) {
                return false;
            }
            for (size_t i = 0; i < records.count; ++i) {
                take.samples[i].grenade = static_cast<BotThrow>(throws.bytes[i]);
            }
        }
        if (sections[Events].bytes.data()) {
            Reader events {sections[Events].bytes};
            if (sections[Events].count > MaxEvents) {
                return false;
            }
            take.events.resize(sections[Events].count);
            for (auto& event : take.events) {
                event.kind   = static_cast<BotTakeEventKind>(events.Get(1));
                event.time   = static_cast<int>(events.Get(4));
                event.weapon = events.Text();
                event.x      = events.Float();
                event.y      = events.Float();
                event.z      = events.Float();
            }
            if (!events.Done()) {
                return false;
            }
        }
        if (!samples.Done() || !Valid(take)) {
            return false;
        }
        result = std::move(take);
        return true;
    }
} // namespace BotRecording
