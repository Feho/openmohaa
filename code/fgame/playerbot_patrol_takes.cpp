// playerbot_patrol_takes.cpp: Recorded takes that idle bots play on their own while patrolling

#include "playerbot_patrol_takes.h"
#include "playerbot.h"
#include "playerbot_patrol.h"
#include "gamecvars.h"

#include <algorithm>

// Time before anybody plays a take again once it ended, and once something else cut it short
static constexpr int BOT_PATROL_TAKE_REST_MS             = 60000;
static constexpr int BOT_PATROL_TAKE_INTERRUPTED_REST_MS = 15000;
// A take that travels less than this goes nowhere, such as a look-around on the spot: it is not a patrol
static constexpr float BOT_PATROL_TAKE_MIN_TRAVEL = 256.0f;
// Failures in a row that drop a take until the next map load
static constexpr int BOT_PATROL_TAKE_MAX_FAILURES = 3;

void BotPatrolTakes::Cleanup()
{
    m_entries.clear();
    m_map = "";
}

void BotPatrolTakes::Refresh()
{
    if (m_map == level.mapname) {
        return;
    }
    m_entries.clear();
    m_map         = level.mapname;
    auto& manager = botManager.GetSequenceManager();
    for (const str& name : manager.ListSequences()) {
        str error;
        if (auto file = manager.LoadSequence(name, error)) {
            Add(file);
        } else {
            gi.Printf("botseq: '%s' is left out of patrols: %s\n", name.c_str(), error.c_str());
        }
    }
}

void BotPatrolTakes::Saved(const BotSequence& take)
{
    if (m_map != level.mapname) {
        return; // The first patrol query will load it from disk.
    }

    // Existing players retain their shared track even if its slot is rotated.
    std::erase_if(m_entries, [&](const Entry& entry) { return entry.source == take.name; });
    if (!take.bot) {
        auto file = std::make_shared<BotSequence>(take);
        file->Prepare();
        Add(file);
    }
}

void BotPatrolTakes::Add(const std::shared_ptr<const BotSequence>& file)
{
    if (file->bot || !file->automatic) {
        return;
    }
    for (const auto& piece : BotSequenceForReplay(file)) {
        float travel = 0.0f;
        for (size_t i = 1; i < piece->samples.size(); i++) {
            travel += (piece->samples[i].origin - piece->samples[i - 1].origin).lengthXY();
        }
        if (travel >= BOT_PATROL_TAKE_MIN_TRAVEL) {
            Entry entry;
            entry.source = file->name;
            entry.take   = piece;
            entry.start  = piece->samples.front().origin;
            m_entries.push_back(std::move(entry));
        }
    }
}

void BotPatrolTakes::FindCandidates(const Vector& from, const char *team, float maxDist, std::vector<int>& candidates)
{
    candidates.clear();
    Refresh();

    for (size_t i = 0; i < m_entries.size(); i++) {
        const Entry& entry = m_entries[i];

        if (entry.dropped || entry.occupantEntNum >= 0 || level.inttime < entry.restUntil) {
            continue;
        }

        if (!BotPatrol::Eligible(entry.take->team.c_str(), team, (entry.start - from).lengthSquared(), maxDist)) {
            continue;
        }

        candidates.push_back((int)i);
    }
}

std::shared_ptr<const BotSequence> BotPatrolTakes::GetTake(int index) const
{
    if (index < 0 || index >= (int)m_entries.size()) {
        return nullptr;
    }

    return m_entries[index].take;
}

void BotPatrolTakes::Claim(int index, int entnum)
{
    if (index >= 0 && index < (int)m_entries.size()) {
        m_entries[index].occupantEntNum = entnum;
    }
}

void BotPatrolTakes::Release(int entnum, BotPatrolTakeOutcome outcome)
{
    for (Entry& entry : m_entries) {
        if (entry.occupantEntNum != entnum) {
            continue;
        }

        entry.occupantEntNum = -1;
        entry.restUntil      = level.inttime + BOT_PATROL_TAKE_REST_MS;

        switch (outcome) {
        case BotPatrolTakeOutcome::Completed:
            entry.failures = 0;
            entry.timesCompleted++;
            break;
        case BotPatrolTakeOutcome::Failed:
            entry.failures++;
            entry.timesFailed++;
            if (entry.failures >= BOT_PATROL_TAKE_MAX_FAILURES) {
                entry.dropped = true;
                gi.Printf(
                    "botseq: '%s' is dropped from patrols until the next map load, it failed %d times in a row\n",
                    entry.take->name.c_str(),
                    entry.failures
                );
            }
            break;
        case BotPatrolTakeOutcome::Interrupted:
            entry.restUntil = level.inttime + BOT_PATROL_TAKE_INTERRUPTED_REST_MS;
            entry.timesInterrupted++;
            break;
        }
    }
}

void BotPatrolTakes::NoteResumed(int entnum)
{
    for (Entry& entry : m_entries) {
        if (entry.occupantEntNum == entnum) {
            entry.timesResumed++;
        }
    }
}

void BotPatrolTakes::PrintStatus(const BotSequenceCaller& caller)
{
    Refresh();

    if (m_entries.empty()) {
        caller.Print("no takes for patrols on %s", level.mapname.c_str());
        return;
    }

    caller.Print(
        "%d takes for patrols on %s, g_bot_patrol_take_chance %.2f, g_bot_patrol_take_distance %.0f",
        (int)m_entries.size(),
        level.mapname.c_str(),
        g_bot_patrol_take_chance->value,
        g_bot_patrol_take_distance->value
    );

    for (const Entry& entry : m_entries) {
        str state;

        if (entry.dropped) {
            state = "dropped";
        } else if (entry.occupantEntNum >= 0) {
            gentity_t *ent = &g_entities[entry.occupantEntNum];
            state          = va("played by %s", ent->client ? ent->client->pers.netname : "?");
        } else if (level.inttime < entry.restUntil) {
            state = va("resting %.0f s", (entry.restUntil - level.inttime) / 1000.0f);
        } else {
            state = "free";
        }

        caller.Print(
            "  %s (%s): %s, completed %d, failed %d, interrupted %d, resumed %d",
            entry.take->name.c_str(),
            entry.take->team.c_str(),
            state.c_str(),
            entry.timesCompleted,
            entry.timesFailed,
            entry.timesInterrupted,
            entry.timesResumed
        );
    }
}
