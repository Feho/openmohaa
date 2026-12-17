// playerbot_sequence.h: Recording of a player's movement, and its playback by a bot

#pragma once

#include "g_local.h"
#include "player.h"

#include <memory>
#include <random>
#include <string>
#include <vector>

enum class BotSequenceStance {
    Stand,
    Crouch,
    Prone
};

// What a player did around a sample, for the parts of a take that do not replay well without an enemy
static constexpr int BOT_SEQ_MARK_FIRE = 1;
static constexpr int BOT_SEQ_MARK_HURT = 2;

struct BotSequenceSample {
    int               time        = 0; // Milliseconds since the first sample
    Vector            origin      = vec_zero;
    float             pitch       = 0.0f;
    float             yaw         = 0.0f;
    int               forwardmove = 0; // Keys that led to this sample, so they apply to the time before it
    int               rightmove   = 0;
    int               upmove      = 0;
    bool              run         = false;
    int               lean        = 0; // -1 left, 0 none, 1 right
    BotSequenceStance stance      = BotSequenceStance::Stand;
    bool              onGround    = true;
    int               marks       = 0; // BOT_SEQ_MARK_*, since the previous sample

    // Not saved, set by BotSequence::Prepare()
    bool wantCrouch = false; // Stance to hold. Short and airborne stance changes are left out.
    bool jump       = false; // The jump key was pressed here and the player really took off
};

/**
 * @brief One recorded take.
 */
struct BotSequence {
    str                            name;
    str                            map;
    str                            team;
    str                            weapon;
    int                            interval = 0; // Server frame time when recording, for information
    std::vector<BotSequenceSample> samples;

    int    Duration() const;
    size_t SampleIndexAt(float time) const; // First sample at or after this time
    Vector OriginAt(float time) const;
    Vector AnglesAt(float time) const;
    float  PeakSpeed(float from, float to) const; // Highest horizontal speed between two times
    // Track position this far behind the point that is the nearest to pos, between two times
    Vector PointAfterNearest(const Vector& pos, float from, float to, float distance) const;
    void   Prepare();
};

// The take in pieces without marginMs around each fire or damage mark. The pieces shorter than minMs
// are left out. The take itself when it has no mark or marginMs is 0.
std::vector<std::shared_ptr<const BotSequence>>
BotSequenceWithoutMarks(const std::shared_ptr<const BotSequence>& take, int marginMs, int minMs);

// BotSequenceWithoutMarks with g_bot_take_mark_margin, for every use of a take but look-around clips
std::vector<std::shared_ptr<const BotSequence>> BotSequenceForReplay(const std::shared_ptr<const BotSequence>& take);

/**
 * @brief Who gets the messages about a recording or a playback. The server console always gets them.
 */
class BotSequenceCaller
{
public:
    BotSequenceCaller() = default;
    explicit BotSequenceCaller(gentity_t *ent);

    // Added in OPM
    //  For the takes that bots play on their own: the console only gets the messages with g_bot_debug_state
    static BotSequenceCaller Quiet();

    void    Print(const char *fmt, ...) const Q_PRINTF_FUNC(2, 3);
    Player *GetPlayer() const;

private:
    SafePtr<Player> m_player;
    bool            m_quiet = false;
};

enum class BotSequencePhase {
    Inactive,
    Approach, // Walking to the start point with the normal pathing
    Align,    // Taking the exact position, view and stance of the first sample
    Play
};

enum class BotSequenceResult {
    Running,
    Completed,
    Aborted
};

/**
 * @brief What the bot has to do this frame to follow a sequence.
 */
struct BotSequenceFrame {
    bool   moveToStart = false; // Request a path to startPos
    Vector startPos    = vec_zero;
    // Keys and view to apply as they are, instead of the pathing and the aim model
    bool   direct      = false;
    int    forwardmove = 0;
    int    rightmove   = 0;
    int    upmove      = 0;
    bool   run         = false;
    int    lean        = 0;
    bool   openDoor    = false; // Use the door in front of the bot
    Vector angles      = vec_zero;

    void reset() { *this = BotSequenceFrame(); }
};

/**
 * @brief How close a playback was to its recording.
 */
struct BotSequenceFidelity {
    double errorSum         = 0.0; // Horizontal distance to the track position, per frame
    float  errorMax         = 0.0f;
    double yawErrorSum      = 0.0;
    float  yawErrorMax      = 0.0f;
    int    frames           = 0;
    int    stanceMismatchMs = 0;
    int    playedMs         = 0;

    void reset() { *this = BotSequenceFidelity(); }
};

/**
 * @brief Follows the track of a sequence with one bot.
 *
 * It only computes what to do. BotController feeds the result through its intents and executes it.
 */
class BotSequencePlayback
{
public:
    // startIndex: sample to begin at, for a bot that rejoins a take it had to leave
    void Start(
        std::shared_ptr<const BotSequence> sequence,
        bool                               live,
        const BotSequenceCaller&           caller,
        Player                            *bot,
        size_t                             startIndex = 0
    );
    float GetCursor() const; // Position in the recording, in milliseconds
    void Stop();

    /**
     * @param moving Whether the bot is following a path.
     * @param reason Why the playback was aborted.
     */
    BotSequenceResult Advance(Player *bot, bool moving, BotSequenceFrame& frame, const char *& reason);

    bool                       IsActive() const;
    bool                       IsLive() const;
    const BotSequence         *GetSequence() const;
    const BotSequenceFidelity& GetFidelity() const;
    const BotSequenceCaller&   GetCaller() const;

private:
    BotSequenceResult AdvanceApproach(Player *bot, bool moving, BotSequenceFrame& frame, const char *& reason);
    BotSequenceResult AdvanceAlign(Player *bot, BotSequenceFrame& frame, const char *& reason);
    BotSequenceResult AdvancePlay(Player *bot, BotSequenceFrame& frame, const char *& reason);
    void              BeginAlign(Player *bot);
    void              BeginPlay(Player *bot);
    void              Measure(Player *bot, const Vector& error, int dt);
    void              Steer(Player *bot, const Vector& velocity, BotSequenceFrame& frame) const;
    void              HoldPosition(Player *bot, const Vector& error, BotSequenceFrame& frame);
    int               ControlStance(Player *bot, bool wantCrouch);
    Vector            GetAround(Player *bot, const Vector& direction, BotSequenceFrame& frame);
    Vector            TurnToward(Player *bot, const Vector& angles) const;

private:
    const BotSequenceSample& StartSample() const;

    struct State {
        BotSequencePhase phase      = BotSequencePhase::Inactive;
        int              phaseStart = 0; // level.inttime
        size_t           startIndex = 0; // Sample the playback begins at
        // Approach
        int   approachTimeout = 0;
        int   nextPathTime    = 0;
        int   failedPaths     = 0;
        float bestStartDist   = 0.0f;
        // Align
        Vector alignAngles = vec_zero;
        int    alignTime   = 0;
        // Play
        float  cursor         = 0.0f; // Position in the recording, in milliseconds
        size_t sampleIndex    = 0;
        int    jumpUntil      = 0;
        int    nextStanceTime = 0;
        bool   correcting     = false; // Walking back to a spot where the recording stands still
        float  progressCursor = 0.0f;
        int    progressTime   = 0;
        int    offTrackSince  = 0;
        Vector lastOrigin     = vec_zero;
        int    stalledSince   = 0;     // The bot hardly moves although it should
        bool   atDoor         = false; // A door was in the way since the last progress
        bool   lookingAway    = false; // Turned to a door, or not back to the recorded view yet
        int    settleSince    = 0;
        int    nextDebugTime  = 0;
    };

    std::shared_ptr<const BotSequence> m_sequence;
    BotSequenceCaller                  m_caller;
    BotSequenceFidelity                m_fidelity;
    State                              m_state;
    bool                               m_live = false;
};

class BotTakeStyle;

/**
 * @brief Records players, stores the takes as files and handles the botseq command.
 */
class BotSequenceManager
{
public:
    void Cleanup();
    void Frame();

    // Called for each command of a player, as there can be several of them between two samples
    void NoticeUsercmd(const Player *player, const usercmd_t& cmd);

    void ProcessCommand(gentity_t *ent);

    std::shared_ptr<const BotSequence> LoadSequence(const char *name, str& error) const;
    // Any take file, recorded on any map
    std::shared_ptr<const BotSequence> LoadSequenceFile(const char *path, str& error) const;
    std::vector<str>                   ListSequences() const;
    // Changes each time a take is saved
    int GetRevision() const;
    // Made by botseq generate or botseq synthesize, not recorded
    static bool IsGeneratedName(const char *name);

private:
    struct Recording {
        SafePtr<Player>   player;
        str               playerName;
        BotSequenceCaller caller;
        BotSequence       sequence;
        int               team       = 0;
        int               startTime  = 0; // Command time of the first sample
        bool              tappedJump = false;
        bool              tappedDuck = false;
        int               tappedLean = 0;
        bool              tappedFire = false;
        int               lastHealth = 0;
        bool              automatic  = false; // Recorded on its own from a player, see g_bot_autorecord
    };

    // A take recorded on its own, and where it goes on its map
    struct AutoTake {
        str                 name;
        std::vector<Vector> outline;
    };

    void CommandRecord(const BotSequenceCaller& caller);
    void StartRecording(Player *player, const str& name, const BotSequenceCaller& caller, bool automatic);
    void StartAutoRecordings();
    void FinishAutoRecording(int index);
    str  FindAutoName(const BotSequence& take, int& replaced);
    void CommandCancel(const BotSequenceCaller& caller);
    void CommandList(const BotSequenceCaller& caller) const;
    void CommandPlay(const BotSequenceCaller& caller);
    void CommandStop(const BotSequenceCaller& caller) const;
    void CommandPatrol(const BotSequenceCaller& caller) const;
    void CommandLookClips(const BotSequenceCaller& caller) const;
    void CommandGenerate(const BotSequenceCaller& caller);
    void CommandSynthesize(const BotSequenceCaller& caller);

    Player *FindRecordTarget(const BotSequenceCaller& caller, int argnum, bool allowRunning) const;
    int     FindRecording(const Player *player) const;
    void    CancelRecording(int index, const char *reason);
    void    FinishRecording(int index, const char *note);
    bool    AddSample(Recording& recording, const char *& cancelReason);

    static void TrimIdle(BotSequence& sequence);

    // A route walked by a bot on patrol, for botseq synthesize
    struct Route {
        SafePtr<Player>     bot;
        str                 team;
        str                 weapon;
        std::vector<Vector> points;
        int                 startTime = 0;
    };

    void AdvanceSynthesis();
    void FinishRoute(const Route& route);
    void StopSynthesis();

    bool             FindSequenceFile(const char *name, str& foundName) const;
    str              GetAutoName(const char *prefix = "take_") const;
    bool             SaveSequence(const BotSequence& sequence, str& path) const;

private:
    std::vector<Recording> m_recordings;
    str                    m_lastName;
    str                    m_lastMap;
    int                    m_revision = 0;

    // g_bot_autorecord: takes of this map recorded on its own, loaded once per map
    std::vector<AutoTake> m_autoTakes;
    str                   m_autoMap;
    bool                  m_autoLoaded = false;

    // botseq synthesize
    std::vector<Route>            m_routes;
    std::shared_ptr<BotTakeStyle> m_style;
    BotSequenceCaller             m_synthCaller;
    std::mt19937                  m_synthRandom;
    int                           m_synthLeft = 0;
};
