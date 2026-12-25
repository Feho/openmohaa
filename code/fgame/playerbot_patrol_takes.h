// playerbot_patrol_takes.h: Recorded takes that idle bots play on their own while patrolling

#pragma once

#include "playerbot_sequence.h"
#include "playerbot_take_selection.h"

#include <array>
#include <memory>
#include <vector>

// Files of the last takes a bot played, the latest first
using BotRecentTakes = std::array<str, 3>;

/**
 * @brief A take, and the sample to enter it at.
 */
struct BotPatrolTakeChoice {
    int                   index = -1;
    BotPatrol::EntryPoint entry;
};

/**
 * @brief How a take played on patrol ended.
 */
enum class BotPatrolTakeOutcome {
    Completed,
    Failed,     // The bot could not reach the start or follow the track
    Interrupted // Something else ended it: an enemy, a grenade, damage, a sound, death...
};

/**
 * @brief The takes of the current map, with who plays them and how they fared.
 *
 * Load the map once, then update only the slot that was written.
 */
class BotPatrolTakes
{
public:
    void Cleanup();
    void Saved(const BotSequence& take);

    /**
     * @brief Up to count takes that are free, rested and dropped by no failure, in the order to try them.
     *
     * Each one comes with its entry within maxDist that suits the bot's position and motion best.
     * Recent takes are only returned with allowRecent, when there is nothing else.
     */
    template<typename Random>
    std::vector<BotPatrolTakeChoice> FindChoices(
        const BotPatrol::EntryPose& bot,
        const char                 *team,
        float                       maxDist,
        const BotRecentTakes&       recent,
        bool                        allowRecent,
        size_t                      count,
        Random                      random01
    )
    {
        // Low enough for the best entry to come first most of the time
        static constexpr float BOT_PATROL_TAKE_TEMPERATURE = 0.2f;

        std::vector<BotPatrolTakeChoice> choices;
        std::vector<float>               costs;

        ScoreEntries(bot, team, maxDist, recent, false, choices, costs);
        if (choices.empty() && allowRecent) {
            ScoreEntries(bot, team, maxDist, recent, true, choices, costs);
        }

        std::vector<BotPatrolTakeChoice> ranked;
        for (size_t i : BotPatrol::RankEntries(costs, count, BOT_PATROL_TAKE_TEMPERATURE, random01)) {
            ranked.push_back(choices[i]);
        }
        return ranked;
    }

    std::shared_ptr<const BotSequence> GetTake(int index) const;
    const str&                         GetSource(int index) const;

    void Claim(const BotPatrolTakeChoice& choice, int entnum, bool chained);
    void Release(int entnum, BotPatrolTakeOutcome outcome);
    // The bot holding a take rejoined it after a fight
    void NoteResumed(int entnum);

    void PrintStatus(const BotSequenceCaller& caller);

private:
    struct Entry {
        str                                source;
        std::shared_ptr<const BotSequence> take;
        std::vector<BotPatrol::EntryPoint> points;
        int                                occupantEntNum   = -1;
        int                                restUntil        = 0; // level.inttime
        int                                failures         = 0; // Since the last completion
        int                                timesCompleted   = 0;
        int                                timesFailed      = 0;
        int                                timesInterrupted = 0;
        int                                timesResumed     = 0;
        int                                timesChained     = 0; // Begun right after another take
        int                                timesMidway      = 0; // Begun after the first sample
        bool                               dropped          = false;
        int                                lastClosedSample = -1; // The track is open after this one
        int                                closedCheckTime  = -1; // level.inttime
    };

    void Refresh();
    // Barriers and walls that scripts move, close or destroy can cut a track recorded without them
    static int LastClosedSample(Entry& entry);
    void Add(const std::shared_ptr<const BotSequence>& file);
    void ScoreEntries(
        const BotPatrol::EntryPose&       bot,
        const char                       *team,
        float                             maxDist,
        const BotRecentTakes&             recent,
        bool                              allowRecent,
        std::vector<BotPatrolTakeChoice>& choices,
        std::vector<float>&               costs
    );

private:
    std::vector<Entry> m_entries;
    str                m_map;
};
