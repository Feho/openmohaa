#pragma once
#include "playerbot_recording.h"
#include <array>
#include <bit>
#include <initializer_list>

namespace BotRecording
{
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

        void Section(uint16_t type, uint32_t count, const Writer& payload, bool optional = false)
        {
            Put(type, 2);
            Put(optional, 2);
            Put(payload.bytes.size(), 4);
            Put(count, 4);
            bytes += payload.bytes;
        }
    };

    struct OutputSection {
        uint16_t      type;
        uint32_t      count;
        const Writer& payload;
        bool          optional = false;
    };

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

    std::string WriteContainer(uint16_t kind, std::initializer_list<OutputSection> sections);
    bool
    OpenContainer(std::string_view bytes, uint16_t kind, unsigned required, Sections& sections, unsigned accepted = 0);
} // namespace BotRecording
