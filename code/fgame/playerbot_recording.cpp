#include "playerbot_recording.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <limits>

namespace BotRecording
{
    namespace
    {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        constexpr size_t   HeaderSize = 24;
        constexpr size_t   SampleSize = 46;
        constexpr uint16_t Sequence   = 1;
        constexpr uint16_t Metadata = 1, Participants = 2, Samples = 3;

        uint32_t Checksum(std::string_view bytes)
        {
            uint32_t crc = 0xffffffff;
            for (size_t i = 0; i < bytes.size(); ++i) {
                if (i < 20 || i >= 24) {
                    crc ^= static_cast<unsigned char>(bytes[i]);
                }
                for (int bit = 0; bit < 8; ++bit) {
                    crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
                }
            }
            return ~crc;
        }

        struct Writer {
            std::string bytes;

            void Put(uint64_t value, int width)
            {
                for (int i = 0; i < width; ++i) {
                    bytes.push_back(static_cast<char>(value & 255));
                    value >>= 8;
                }
            }

            void Float(float value) { Put(std::bit_cast<uint32_t>(value), 4); }

            void Text(const std::string& value)
            {
                Put(value.size(), 2);
                bytes += value;
            }

            void Section(uint16_t type, uint32_t count, const Writer& payload)
            {
                Put(type, 2);
                Put(0, 2);
                Put(payload.bytes.size(), 4);
                Put(count, 4);
                bytes += payload.bytes;
            }
        };

        struct OutputSection {
            uint16_t      type;
            uint32_t      count;
            const Writer& payload;
        };

        std::string WriteContainer(uint16_t kind, std::initializer_list<OutputSection> sections)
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
                file.Section(section.type, section.count, section.payload);
            }
            Writer crc;
            crc.Put(Checksum(file.bytes), 4);
            file.bytes.replace(20, 4, crc.bytes);
            return file.bytes;
        }

        struct Reader {
            std::string_view bytes;
            bool             ok = true;

            std::string_view Read(size_t n)
            {
                if (n > bytes.size()) {
                    ok = false;
                    return {};
                }
                auto result = bytes.substr(0, n);
                bytes.remove_prefix(n);
                return result;
            }

            uint64_t Get(size_t width)
            {
                uint64_t result = 0;
                int      shift  = 0;
                for (unsigned char c : Read(width)) {
                    result |= uint64_t(c) << shift;
                    shift += 8;
                }
                return result;
            }

            int SignedByte() { return static_cast<int8_t>(Get(1)); }

            float Float() { return std::bit_cast<float>(static_cast<uint32_t>(Get(4))); }

            std::string Text() { return std::string(Read(Get(2))); }

            bool Done() const { return ok && bytes.empty(); }
        };

        struct Section {
            std::string_view bytes;
            uint32_t         count = 0;
        };

        using Sections = std::array<Section, 10>;

        // Bit positions match section IDs. Only sections understood by this decoder are required.
        bool OpenContainer(std::string_view bytes, uint16_t kind, unsigned required, Sections& sections)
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
                if (type >= sections.size() || !(required & (1u << type))) {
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
            return file.Done() && seen == required;
        }

        bool Valid(const Take& take)
        {
            if (!ValidMap(take.map) || take.interval < 1 || take.interval > MaxGap
                || (take.team != "ffa" && take.team != "axis" && take.team != "allies") || take.weapon.size() > 128
                || !std::all_of(
                    take.weapon.begin(),
                    take.weapon.end(),
                    [](unsigned char c) { return c >= 32 && c < 127 && c != '"' && c != ';'; }
                )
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
                    || (s.marks & ~(BOT_SEQ_MARK_FIRE | BOT_SEQ_MARK_HURT)) || s.time < 0
                    || s.time > MaxDuration + MaxGap) {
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

    std::string Encode(const Take& take)
    {
        if (!Valid(take)) {
            return {};
        }
        Writer meta, actors, samples;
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
        return WriteContainer(
            Sequence,
            {
                {Metadata,     1,                                          meta   },
                {Participants, 1,                                          actors },
                {Samples,      static_cast<uint32_t>(take.samples.size()), samples}
        }
        );
    }

    bool Decode(std::string_view bytes, Take& result)
    {
        Sections sections {};
        if (!OpenContainer(bytes, Sequence, (1 << Metadata) | (1 << Participants) | (1 << Samples), sections)) {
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
        if (!samples.Done() || !Valid(take)) {
            return false;
        }
        result = std::move(take);
        return true;
    }
} // namespace BotRecording
