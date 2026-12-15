// playerbot_look_clips.h: Human look-around clips cut from recorded takes, and how look-arounds move

#pragma once

#include "g_local.h"

#include <array>
#include <optional>
#include <vector>

struct BotSequence;
class BotSequenceCaller;

/**
 * @brief One view direction over time. The yaw is unwrapped, so it can go past 360 or below 0.
 */
struct BotLookPoint {
    int   time  = 0; // Milliseconds
    float yaw   = 0.0f;
    float pitch = 0.0f;
};

/**
 * @brief A turn of the view large enough to look somewhere else.
 */
struct BotLookTurn {
    size_t               start     = 0;    // Point where the view starts moving
    size_t               end       = 0;    // Point where it stops
    float                amplitude = 0.0f; // Degrees between the start and the end
    float                peakSpeed = 0.0f; // Degrees per second
    std::optional<float> overshoot;        // Degrees past where the view settled, when it settled
};

/**
 * @brief Turns and holds of a look-around.
 */
struct BotLookMotion {
    std::vector<BotLookTurn> turns;
    std::vector<int>         holdTimes; // Milliseconds between two turns

    static BotLookMotion Analyze(const std::vector<BotLookPoint>& points);
};

/**
 * @brief A stretch of a take where the player stood still and looked around.
 */
struct BotLookClip {
    str                       source; // Take file it was cut from
    std::vector<BotLookPoint> points; // Time from 0, yaw relative to the first point
    BotLookMotion             motion;

    int   Duration() const;
    float YawRange() const;
};

enum class BotLookKind {
    Investigation, // Arrived where a sound came from
    IdlePause,     // Patrol pause on arrival or at a corner
    Count
};

/**
 * @brief Values of many look-arounds, to compare bots with humans.
 */
struct BotLookStats {
    std::vector<float> peakSpeeds;
    std::vector<float> holdTimes;
    std::vector<float> overshoots;
    std::vector<float> amplitudes;
    int                numLookArounds = 0;

    void Add(const BotLookMotion& motion);
    void Clear();
};

/**
 * @brief Clips cut from the takes of every map, and the look-arounds bots made, for comparison.
 *
 * The take files are read the first time clips are asked for, and again after a new take was saved.
 */
class BotLookClips
{
public:
    void Cleanup();

    const std::vector<BotLookClip>& GetClips();

    // A look-around a bot just finished, to measure it
    void AddBotLookAround(BotLookKind kind, const std::vector<BotLookPoint>& points);

    void PrintReport(const BotSequenceCaller& caller);
    void ResetBotStats();

    static void CutClips(const BotSequence& take, const str& source, std::vector<BotLookClip>& clips);

private:
    void Refresh();
    void ListTakeFiles(const str& directory, int depth, std::vector<str>& paths) const;

private:
    std::vector<BotLookClip>                             m_clips;
    BotLookStats                                         m_human;
    std::array<BotLookStats, (size_t)BotLookKind::Count> m_bots;
    int                                                  m_revision    = -1; // Of the sequence manager when read
    int                                                  m_numTakes    = 0;
    int                                                  m_numBadTakes = 0;
};
