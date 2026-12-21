#pragma once

#include "playerbot_priority.h"
#include "playerbot_view.h"
#include <array>

namespace BotHistory
{
    // Keep only categorical changes. No entity references, positions or per-frame logging.
    struct Decision {
        BotEngagementMode  engagement : 8;
        BotTacticalMode    tactical   : 8;
        BotHazardMode      hazard     : 8;
        BotMoveClearReason clear      : 8;
        BotMoveRequestType move       : 8;
        BotAimDirective    aim        : 8;
        bool               scripted;
        bool               visible;

        bool operator==(const Decision&) const = default;
    };

    class Ring
    {
        struct Entry {
            int      time;
            Decision decision;
        };

        static constexpr int        capacity = 32;
        std::array<Entry, capacity> entries {};
        int                         next  = 0;
        int                         count = 0;

    public:
        void Record(int time, Decision decision)
        {
            if (count && entries[(next + capacity - 1) % capacity].decision == decision) {
                return;
            }
            entries[next] = {time, decision};
            next          = (next + 1) % capacity;
            if (count < capacity) {
                ++count;
            }
        }

        template<typename Visit>
        void ForEach(Visit visit) const
        {
            for (int i = count; i > 0; --i) {
                const auto& entry = entries[(next + capacity - i) % capacity];
                visit(entry.time, entry.decision);
            }
        }
    };
} // namespace BotHistory
