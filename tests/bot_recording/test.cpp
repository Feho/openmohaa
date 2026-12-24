#include "playerbot_recording.h"
#include <fstream>
#include <iostream>
#include <iterator>

using namespace BotRecording;

// jump.bhi freezes BHI1 sequence v1. All fields are little endian, without padding.
// File <= 1 MiB, <= 64 sections. Strings use u16 byte lengths and printable ASCII.
// Metadata: map (<64 bytes), team (ffa/axis/allies), weapon (<=128 bytes), u16 frame ms (1..1000),
// u8 automatic (0 manual, 1 auto). One participant: u16 ID 1, u8 source (1 human, 2 bot).
// 2..8192 samples, 46 bytes each: u32 elapsed ms (0..61000, gaps 1..1000), u16 ID,
// f32 world xyz (+/-16384), pitch/yaw degrees (+/-90/360), i8 forward/right/up (-127..127),
// i8 lean (-1 left, 0 neutral, 1 right), u8 stance (0 standing, 1 crouched, 2 prone),
// u8 run, u8 grounded, u8 marks (1 attack, 2 hurt), u32 held/pressed/released button masks.

// Recompute the checksum so damaged fields reach the corresponding validator.
static void Put32(std::string& data, size_t pos, uint32_t value)
{
    for (int i = 0; i < 4; i++) {
        data[pos + i] = static_cast<char>(value >> (8 * i));
    }
}

static void Seal(std::string& data)
{
    Put32(data, 12, data.size());
    Put32(data, 20, 0);
    uint32_t crc = ~0u;
    for (unsigned char c : data) {
        crc ^= c;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
    }
    Put32(data, 20, ~crc);
}

static bool CheckActions()
{
    constexpr uint32_t  primary = 1, secondary = 2, use = 8, talk = 64;
    std::vector<Sample> samples(6);
    samples[0].buttons = primary; // Ordinary gunfire
    samples[1].pressed = samples[1].released = use | primary;
    samples[1].grenade                       = BotThrow::Primary;
    samples[3].buttons                       = use | secondary;
    samples[3].grenade                       = BotThrow::Secondary;
    samples[4].buttons                       = use | secondary;
    samples[5].buttons                       = use | talk;
    ActionCursor cursor;
    auto         matches = [&](size_t index, bool usingButton, BotThrow throwing)
    {
        const auto actions = cursor.Advance(samples, index, use, primary, secondary, talk);
        return actions.use == usingButton && actions.grenade == throwing;
    };
    if (!matches(0, false, BotThrow::None) || !matches(2, true, BotThrow::Primary) || !matches(2, false, BotThrow::None)
        || !matches(3, true, BotThrow::Secondary) || !matches(4, true, BotThrow::Secondary)
        || !matches(5, false, BotThrow::None)) {
        return false;
    }
    cursor = {4}; // Resume after the press without starting a second throw.
    return matches(4, true, BotThrow::None);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 1;
    }
    std::ifstream     file(argv[1], std::ios::binary);
    const std::string golden(std::istreambuf_iterator<char> {file}, {});
    Take              take;
    if (!Decode(golden, take) || take.samples.size() != 2 || Encode(take) != golden) {
        return 2;
    }
    const auto& jump = take.samples.back();
    if (jump.time != 250 || jump.upmove != 127 || jump.onGround || jump.z != 20 || jump.lean != -1 || jump.buttons != 4
        || jump.pressed != 5 || jump.released != 1 || jump.marks != BOT_SEQ_MARK_FIRE) {
        return 3;
    }
    take.automatic = take.bot = true;
    Take decoded;
    if (!Decode(Encode(take), decoded) || !decoded.automatic || !decoded.bot) {
        return 4;
    }
    for (size_t n = 0; n < golden.size(); ++n) {
        if (Decode(std::string_view(golden).substr(0, n), decoded)) {
            return 5;
        }
    }
    auto bad = golden;
    bad.back() ^= 1;
    if (Decode(bad, decoded)) {
        return 6;
    }
    const auto last   = golden.size() - 46;
    const auto header = last - 46 - 12;
    for (auto [offset, value] : std::initializer_list<std::pair<size_t, uint32_t>> {
             {4,          0x10002   },
             {4,          0x20001   },
             {8,          ~0u       },
             {28,         ~0u       },
             {header + 8, ~0u       },
             {header,     1         },
             {header,     99        },
             {last,       0         },
             {last,       1001      },
             {last + 4,   2         },
             {last + 6,   0x7fc00000},
             {last + 6,   0x45800000},
             {last + 30,  255       }
    }) {
        bad = golden;
        Put32(bad, offset, value);
        Seal(bad);
        if (Decode(bad, decoded)) {
            std::cerr << "Accepted malformed field at " << offset << '\n';
            return 7;
        }
    }
    bad = golden.substr(0, header);
    Put32(bad, 8, 2);
    Seal(bad);
    if (Decode(bad, decoded)) {
        return 8;
    }
    bad = golden + std::string(12, '\0');
    Put32(bad, 8, 4);
    Put32(bad, golden.size(), 0x10063);
    Seal(bad);
    if (!Decode(bad, decoded)) {
        return 9;
    }
    if (ValidMap("../dm") || ValidMap("/dm") || ValidMap("dm\\map") || ValidMap("dm//map")) {
        return 10;
    }
    if (!CheckActions() || jump.grenade != BotThrow::None) {
        return 11;
    }
    take.bot                     = false;
    take.samples.front().grenade = BotThrow::Primary;
    take.samples.back().grenade  = BotThrow::Secondary;
    auto throws                  = Encode(take);
    if (!Decode(throws, decoded) || decoded.samples.front().grenade != BotThrow::Primary
        || decoded.samples.back().grenade != BotThrow::Secondary || Encode(decoded) != throws) {
        return 12;
    }
    bad        = throws;
    bad.back() = 3;
    Seal(bad);
    if (Decode(bad, decoded)) {
        return 13;
    }
    Put32(throws, throws.size() - 6, 1);
    Seal(throws);
    if (Decode(throws, decoded)) {
        return 14;
    }

    // Events are optional: takes without any do not have the section
    if (!decoded.events.empty() || Encode(take).size() != golden.size() + 12 + take.samples.size()) {
        return 15;
    }
    take.events = {
        {BotTakeEventKind::Weapon, 0,   "M1 Garand", 1,   2,   3 },
        {BotTakeEventKind::Kill,   250, "M1 Garand", 100, -50, 16},
        {BotTakeEventKind::Reload, 250, "",          0,   0,   0 },
    };
    const auto combat = Encode(take);
    if (!Decode(combat, decoded) || decoded.events.size() != 3 || Encode(decoded) != combat
        || decoded.events[1].kind != BotTakeEventKind::Kill || decoded.events[1].time != 250
        || decoded.events[1].weapon != "M1 Garand" || decoded.events[1].y != -50
        || decoded.samples.back().grenade != BotThrow::Secondary) {
        return 16;
    }
    // The last event is 19 bytes: kind, time, empty name, position
    const auto reload = combat.size() - 19;
    for (auto [offset, value] : std::initializer_list<std::pair<size_t, uint32_t>> {
             {reload,     3         }, // Unknown kind, and time 0 before the previous event
             {reload + 1, 0         },
             {reload + 1, 251       },
             {reload + 7, 0x7fc00000},
             {reload + 7, 0x47000000},
             {reload + 5, 5         }
    }) {
        bad = combat;
        Put32(bad, offset, value);
        Seal(bad);
        if (Decode(bad, decoded)) {
            std::cerr << "Accepted malformed event at " << offset << '\n';
            return 17;
        }
    }
    bad         = combat;
    bad[reload] = 3;
    Seal(bad);
    if (Decode(bad, decoded)) {
        return 18;
    }
    // Truncated section
    bad                 = combat.substr(0, combat.size() - 1);
    const size_t events = combat.size() - 3 * 19 - 2 * 9 - 12;
    Put32(bad, events + 4, 3 * 19 + 2 * 9 - 1);
    Seal(bad);
    if (Decode(bad, decoded)) {
        return 19;
    }
    auto broken              = take;
    broken.events[1].x       = 1e6f;
    auto unordered           = take;
    unordered.events[0].time = 300;
    auto crowded             = take;
    crowded.events.assign(MaxEvents, take.events[1]);
    if (!Encode(broken).empty() || !Encode(unordered).empty() || !Decode(Encode(crowded), decoded)
        || decoded.events.size() != MaxEvents) {
        return 20;
    }
    crowded.events.push_back(take.events[1]);
    if (!Encode(crowded).empty()) {
        return 21;
    }
}
