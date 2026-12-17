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
}
