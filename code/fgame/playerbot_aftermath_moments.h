// playerbot_aftermath_moments.h: What recorded players did once a fight was over, for bots to replay

#pragma once

#include "playerbot_aftermath.h"
#include "playerbot_sequence.h"

#include <functional>
#include <memory>
#include <vector>

/**
 * @brief A moment and its own copy of the samples.
 */
struct BotAftermathMoment {
    BotAftermath::Moment           info; // Its samples are all of those below
    std::vector<BotSequenceSample> samples;
    str                            source;
    bool                           here      = false; // Recorded on the current map
    int                            restUntil = 0;     // level.inttime
};

/**
 * @brief The moments cut from the automatic human takes of every map, and how bots replayed them.
 *
 * BotLookClips reads the take files and fills this at the same time.
 */
class BotAftermathMoments
{
public:
    struct Stats {
        int sameSpot = 0, elsewhere = 0, still = 0;
        int none      = 0; // Nothing could be played
        int completed = 0, interrupted = 0, failed = 0;
        int reloads = 0;
    };

    void Clear(); // Forget the moments, not the counters
    void Cleanup();
    void Add(const BotSequence& take, const str& source);

    // A few moments that suit the situation, in the order to try them
    std::vector<std::shared_ptr<BotAftermathMoment>>
    Find(const BotAftermath::Situation& bot, size_t count, const std::function<float()>& random01);

    // Whether the moment can be replayed where it was recorded
    static bool SameSpot(const BotAftermathMoment& moment, const BotAftermath::Situation& bot);
    // Bots do not play the same moment twice in a short time
    static void Rest(BotAftermathMoment& moment);

    void PrintStatus(const BotSequenceCaller& caller);

    Stats stats;

private:
    std::vector<std::shared_ptr<BotAftermathMoment>> m_here, m_away;
};
