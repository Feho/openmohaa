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

// Directions, all around the bot, in which a look-around checks how far the view goes
static constexpr int BOT_LOOK_FAN_SIZE = 24;

/**
 * @brief How far the view goes in each direction around the bot, at eye level.
 */
struct BotLookFan {
    float baseYaw = 0.0f; // Yaw of the first direction, the others follow every 15 degrees
    std::array<float, BOT_LOOK_FAN_SIZE> distance = {}; // Units before something blocks the view
    std::array<float, BOT_LOOK_FAN_SIZE> interest = {}; // 0 to 1, for example toward where an enemy may be

    int   IndexOf(float yaw) const;
    float YawOf(int index) const;
};

/**
 * @brief Plays a clip on a bot's view.
 *
 * The turns keep their timing and their motion, but each turn is stretched (0.5x to 2x of its angle,
 * same duration) so that the view stops on an open direction. A turn that cannot end on one ends the clip.
 */
class BotLookPlayback
{
public:
    // Plans the holds from the view the bot has now, and ends the clip on a hold within maxMs.
    // With leadMs, the first turn starts within that time, skipping the rest of the first hold.
    // Returns false when the clip cannot be played from here.
    bool Start(
        const BotLookClip& clip,
        int                time,
        float              pitch,
        float              yaw,
        const BotLookFan&  fan,
        bool               mirror,
        float              speed,
        int                maxMs,
        int                leadMs = 0
    );
    void Stop();
    bool IsActive() const;

    // The view at this time (pitch and yaw, which may be past 360), or nothing once the clip is over.
    // A clip that was not sampled for a while, because something else took the view, is over.
    std::optional<BotLookPoint> Sample(int time);

    // The next turn that has not started yet ends as close as it can to this yaw
    void Steer(float yaw);

    int Duration() const; // Milliseconds of game time

private:
    // Maps the clip's yaws from this turn on, and drops the turns that cannot end on an open direction
    void  Plan(size_t firstTurn);
    float ClipTime(int time) const;

private:
    std::vector<BotLookPoint> m_points; // The clip, mirrored if asked
    std::vector<BotLookTurn>  m_turns;
    std::vector<float>        m_yaws;          // Yaw the bot plays at each point
    size_t                    m_numPoints = 0; // Points played, the rest was cut off by planning
    BotLookFan                m_fan;
    std::optional<float>      m_steerYaw;
    std::vector<float>        m_heldYaws; // Where the view held so far, to look elsewhere next
    float                     m_startPitch = 0.0f;
    int                       m_startTime  = 0;
    int                       m_lastTime    = 0;    // Last sampled
    float                     m_maxClipTime = 0.0f; // Milliseconds of the clip that may be played
    float                     m_speed      = 1.0f;
    size_t                    m_index      = 0; // Point at or before the last sampled time
    bool                      m_active     = false;
};

enum class BotLookKind {
    Investigation, // Arrived where a sound came from
    IdlePause,     // Patrol pause on arrival (corner stops only glance along the path)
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
 * @brief Where the view and the feet were, while running.
 */
struct BotRunPoint {
    int   time = 0; // Milliseconds
    float x    = 0.0f;
    float y    = 0.0f;
    float yaw  = 0.0f;
};

/**
 * @brief How far the view strays from the direction of running, and for how long.
 */
struct BotRunStats {
    std::vector<float> offsets;      // Degrees between the view and the direction of running, per point
    std::vector<float> offPathTimes; // Milliseconds of each look away from the path
    std::vector<float> onPathTimes;  // Milliseconds along the path between two of them
    int                numRuns = 0;

    void Add(const std::vector<BotRunPoint>& points);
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

    // A clip of the right length for this kind of look-around, not one played recently.
    // Nothing when there are too few clips to give variety: the bot then uses its scripted sweep.
    const BotLookClip *PickClip(BotLookKind kind);
    bool               CanPickClip(BotLookKind kind);

    // A look-around a bot just finished, to measure it
    void AddBotLookAround(BotLookKind kind, const std::vector<BotLookPoint>& points);
    // A stretch a bot just ran on patrol or to a sound, to measure where it looked
    void AddBotRun(const std::vector<BotRunPoint>& points);

    void PrintReport(const BotSequenceCaller& caller);
    void ResetBotStats();

    static void CutClips(const BotSequence& take, const str& source, std::vector<BotLookClip>& clips);
    // The recorded take files of every map, generated ones left out
    static void ListTakeFiles(const str& directory, int depth, std::vector<str>& paths);

private:
    void Refresh();
    void EligibleClips(BotLookKind kind, std::vector<size_t>& eligible) const;

private:
    std::vector<BotLookClip>                             m_clips;
    BotLookStats                                         m_human;
    BotRunStats                                          m_humanRuns;
    BotRunStats                                          m_botRuns;
    std::array<BotLookStats, (size_t)BotLookKind::Count> m_bots;
    std::vector<size_t>                                  m_recent; // Clips played last, most recent at the end
    int                                                  m_revision    = -1; // Of the sequence manager when read
    int                                                  m_numTakes    = 0;
    int                                                  m_numBadTakes = 0;
};
