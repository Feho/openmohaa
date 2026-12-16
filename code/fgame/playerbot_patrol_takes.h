// playerbot_patrol_takes.h: Recorded takes that idle bots play on their own while patrolling

#pragma once

#include "playerbot_sequence.h"

#include <memory>
#include <vector>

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
 * The files are read the first time a bot asks for a take on a map, and again after a new take was saved.
 */
class BotPatrolTakes
{
public:
    void Cleanup();

    /**
     * @brief Takes that are free, rested and dropped by no failure, with their start within maxDist of from.
     */
    void FindCandidates(const Vector& from, float maxDist, std::vector<int>& candidates);

    std::shared_ptr<const BotSequence> GetTake(int index) const;

    void Claim(int index, int entnum);
    void Release(int entnum, BotPatrolTakeOutcome outcome);
    // The bot holding a take rejoined it after a fight
    void NoteResumed(int entnum);

    void PrintStatus(const BotSequenceCaller& caller);

private:
    struct Entry {
        std::shared_ptr<const BotSequence> take;
        Vector                             start            = vec_zero;
        int                                occupantEntNum   = -1;
        int                                restUntil        = 0; // level.inttime
        int                                failures         = 0; // Since the last completion
        int                                timesCompleted   = 0;
        int                                timesFailed      = 0;
        int                                timesInterrupted = 0;
        int                                timesResumed     = 0;
        bool                               dropped          = false;
    };

    void Refresh();

private:
    std::vector<Entry> m_entries;
    str                m_map;
    int                m_revision = -1; // Of the sequence manager when the files were read
};
