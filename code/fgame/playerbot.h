/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// playerbot.h: Multiplayer bot system.

#pragma once

#include "playerbot_combat_aim.h"
#include "playerbot_combat_motion.h"
#include "playerbot_cover.h"
#include "playerbot_posture.h"
#include "playerbot_travel.h"
#include "playerbot_view.h"
#include "playerbot_history.h"
#include "playerbot_priority.h"
#include "playerbot_attention.h"
#include "playerbot_pace.h"
#include "playerbot_tactics.h"
#include "playerbot_team.h"
#include "playerbot_roles.h"
#include "playerbot_support.h"
#include "player.h"
#include "doors.h"
#include "navigate.h"
#include "navigation_path.h"
#include "playerbot_beliefs.h"
#include "playerbot_profile.h"
#include "playerbot_sequence.h"
#include "playerbot_patrol_takes.h"
#include "playerbot_look_clips.h"
#include "playerbot_aftermath_moments.h"
#include "playerbot_tactical_memory.h"

typedef struct nodeAttract_s {
    float             m_fRespawnTime;
    AttractiveNodePtr m_pNode;
} nodeAttract_t;

class BotController;

// Added in OPM
//  Grouped state structs to prevent partial-reset bugs

/**
 * @brief Tracks temporary "back away" behavior when the bot is blocked.
 *
 * When the bot gets stuck, it enters a temporary state where it backs away
 * from obstacles before re-pathfinding. This struct groups all related state
 * so it can be reset atomically.
 */
static constexpr int BOT_STUCK_HISTORY = 5;

struct BotStuckState {
    Vector positions[BOT_STUCK_HISTORY] = {}; // circular buffer, one sample per second
    int    nextSlot                     = 0;  // index of the oldest sample (next to overwrite)
    int    sampleCount                  = 0;  // samples recorded so far (0..BOT_STUCK_HISTORY)
    int    checkTime                    = 0;  // level.inttime of the last sample

    void reset()
    {
        *this = BotStuckState();
    }
};

/**
 * @brief Collision avoidance state for navigating around obstacles.
 *
 * When the bot detects an obstacle in front, it calculates an avoidance
 * position to the left or right. This struct groups the avoidance state.
 */
struct BotCollisionState {
    bool   active       = false;    // Currently avoiding collision
    int    checkTime    = 0;        // Last time we checked for collisions
    int    crouchUntil  = 0;        // Try crouching briefly after getting stuck
    Vector avoidancePos = vec_zero; // Position to move to for avoidance

    void reset()
    {
        *this = BotCollisionState();
    }
};

/**
 * @brief Way around the leaf of an open door that the path goes through.
 */
struct BotDoorState {
    SafePtr<Door> door;
    Vector        points[2];         // Around the free edge, one on each side
    int           next      = 0;     // Next point
    int           until     = 0;     // Gives up then
    int           pushUntil = 0;     // No way around: use the door until then
    bool          active    = false; // Currently walking around

    void reset()
    {
        *this = BotDoorState();
    }
};

/**
 * @brief Jump detection state for obstacle traversal.
 *
 * Tracks whether the bot needs to jump and validates the jump is making progress.
 */
struct BotJumpState {
    bool   active    = false;    // Currently trying to jump
    int    checkTime = 0;        // When jump was initiated
    Vector startPos  = vec_zero; // Position when jump started (to detect progress)

    void reset()
    {
        *this = BotJumpState();
    }
};

struct BotLadderState {
    bool   active           = false;
    bool   respawnQueued    = false;
    int    lastProgressTime = 0;
    Vector lastProgressPos  = vec_zero;

    void reset()
    {
        *this = BotLadderState();
    }
};

struct BotYieldState {
    bool   active        = false;
    int    expireTime    = 0;
    int    cooldownUntil = 0;
    Vector direction     = vec_zero;
    Vector destination   = vec_zero;

    void reset()
    {
        *this = BotYieldState();
    }
};

static constexpr int BOT_BANNED_ZONES_MAX        = 8;
static constexpr int BOT_BANNED_ZONE_RADIUS      = 96;
static constexpr int BOT_BANNED_ZONE_DURATION_MS = 20000;
static constexpr int BOT_LADDER_RESPAWN_TIME_MS  = 10000;
static constexpr int BOT_LADDER_PROGRESS_DIST    = 32;

struct BotBannedZone {
    Vector origin;
    int    expireTime; // level.inttime when the ban expires (0 = inactive)
};

enum class BotStuckPolicy {
    TrackAndGiveUp,
    TrackAndRecover,
    Ignore
};

class BotMovement
{
public:
    BotMovement();
    ~BotMovement();

    void SetControlledEntity(Player *newEntity);

    bool MoveThink(usercmd_t& botcmd);
    void ApplyMotion(usercmd_t& cmd, const BotLearn::MotionRequest& request, float view);

    bool AvoidPath(
        Vector         vPos,
        float          fAvoidRadius,
        Vector         vPreferredDir = vec_zero,
        BotStuckPolicy stuckPolicy   = BotStuckPolicy::TrackAndGiveUp,
        float         *vLeashHome    = NULL,
        float          fLeashRadius  = 0.0f
    );
    bool MoveNear(
        Vector         vNear,
        float          fRadius,
        BotStuckPolicy stuckPolicy  = BotStuckPolicy::TrackAndGiveUp,
        float         *vLeashHome   = NULL,
        float          fLeashRadius = 0.0f
    );
    bool MoveTo(
        Vector         vPos,
        BotStuckPolicy stuckPolicy  = BotStuckPolicy::TrackAndGiveUp,
        float         *vLeashHome   = NULL,
        float          fLeashRadius = 0.0f
    );
    bool MoveToBestAttractivePoint(int iMinPriority = 0);

    bool   CanMoveTo(Vector vPos, float maxLength = 0); // maxLength 0: any length
    bool   MoveDone() const;
    bool   ReachedMoveGoal() const;
    bool   CompletedMove() const;
    bool   IsMoving() const;
    bool   HasRecentPathTo(const Vector& target, int maxAgeMs) const;
    bool   WasGivenUp() const;
    bool   IsPositionBanned(const Vector& pos) const;
    void   ClearBannedZones();
    void   ClearMove(bool completed = false);
    Vector GetCurrentGoal() const;
    Vector GetCurrentPathDirection() const;
    // Distance to the next bend of the path, nothing when the path goes straight to its end
    std::optional<float> GetDistanceToNextCorner() const;
    void   SetWaitingForLadder(FuncLadder *ladder);
    // Where to look while moving: along the path, or along the way around a door
    Vector GetViewDirection() const;
    // An open door is in the way, without room to walk around it
    bool   ShouldUseOpenDoor() const;

private:
    Vector CalculateDir(const Vector& delta) const;
    Vector CalculateRelativeWishDirection(const Vector& dir) const;
    void   CheckAttractiveNodes();
    void   CheckEndPos(Entity *entity);
    void   CheckJump(usercmd_t& botcmd);
    void   CheckJumpOverEdge(usercmd_t& botcmd);
    void   NewMove();
    bool   CheckLadderRespawnFallback(usercmd_t& botcmd);
    bool   ApplyPlayerYield(usercmd_t& botcmd);
    bool   FindPlayerPushDirection(Vector& pushDirection) const;
    bool   FindYieldDestination(const Vector& pushDirection, Vector& destination) const;
    Vector FixDeltaFromCollision(const Vector& delta);
    bool   StartDoorDetour(const trace_t& trace, const Vector& goal);
    bool   AdvanceDoorDetour(Vector& delta);
    void   CalculateBestFrontAvoidance(
          const Vector& targetOrg,
          float         maxDist,
          const Vector& forward,
          const Vector& right,
          float&        bestFrac,
          Vector&       bestPos
      );

private:
    SafePtr<Player>            controlledEntity;
    AttractiveNodePtr          m_pPrimaryAttract;
    Container<nodeAttract_t *> m_attractList;
    IPather                   *m_pPath;
    int                        m_iLastMoveTime;

    // Core movement state
    Vector m_vCurrentOrigin;
    Vector m_vTargetPos;
    Vector m_vCurrentGoal;
    Vector m_vCurrentDir;
    float  m_fAttractTime;
    bool   m_bPathing;
    bool   m_bGaveUp;
    bool   m_bMoveCompleted;

    // Grouped state structs (prevents partial-reset bugs)
    BotStuckState     m_stuck;
    BotCollisionState m_collision;
    BotDoorState      m_door;
    BotJumpState      m_jump;
    BotLadderState    m_ladder;
    BotYieldState     m_yield;

    BotBannedZone      m_bannedZones[BOT_BANNED_ZONES_MAX];
    BotStuckPolicy     m_stuckPolicy;
    SafePtr<FuncLadder> m_pWaitingForLadder;

private:
    bool IsPathSegmentBanned(const Vector& start, const Vector& end) const;
    bool PathTouchesBannedZone() const;
    void BanCurrentZone();
};

class BotRotation
{
public:
    BotRotation();

    void SetControlledEntity(Player *newEntity);

    void TrackAngles(usercmd_t& botcmd, usereyes_t& eyes, const Vector& target, const BotLearn::AimStats& stats);
    void          TurnThink(usercmd_t& botcmd, usereyes_t& eyeinfo);
    void          SetTargetAngles(Vector vAngles);
    void          AimAt(Vector vPos);

    // Added in OPM
    //  Per-bot aim parameters set from BotProfile at spawn time.
    //  Constructor initializes from cvar defaults so bots without profiles
    //  behave identically to the pre-profile baseline.
    void SetAimParameters(float turnSpeed, float aimNoise, float aimOvershoot, float aimSettleSpeed);

    /**
     * @brief Look exactly at these angles in this frame, without any aim dynamics.
     *
     * Also makes them the starting point of the next TurnThink.
     */
    void ApplyAngles(usercmd_t& botcmd, usereyes_t& eyeinfo, const Vector& vAngles);

private:
    void SetExactAngles(usercmd_t& botcmd, usereyes_t& eyes, const Vector& angles);
    void WriteAngles(usercmd_t& botcmd, usereyes_t& eyeinfo) const;

private:
    SafePtr<Player> controlledEntity;

    Vector m_vTargetAng;
    Vector m_vCurrentAng;
    BotLearn::Axis tracking[2];
    Vector m_vAngDelta;
    Vector m_vAngSpeed;

    // Added in OPM
    //  Aim dynamics: overshoot and settle model
    Vector m_vPrevTargetAng;  // Previous target to detect new aim requests
    bool   m_bOvershootPhase; // Currently in overshoot phase
    float  m_fSettleFrac;     // 0..1 progress through settle phase
    float  m_fOvershootYaw;   // Overshoot amount applied to yaw
    float  m_fOvershootPitch; // Overshoot amount applied to pitch

    // Added in OPM
    //  Per-bot aim parameters (set from BotProfile, fall back to cvar defaults)
    float m_fTurnSpeed;
    float m_fAimNoise;
    float m_fAimOvershoot;
    float m_fAimSettleSpeed;
};

class BotState
{
public:
    virtual bool CheckCondition() const = 0;
    virtual void Begin()                = 0;
    virtual void End()                  = 0;
    virtual void Think()                = 0;
};

// Added in OPM
//  Grouped state structs for BotController to prevent partial-reset bugs

struct BotCoverState {
    BotCover::Plan    plan;
    SafePtr<Sentient> contact;
    SafePtr<Weapon>   weapon;
    Vector            goal            = vec_zero;
    Vector            threat          = vec_zero;
    bool              crouch          = false;
    bool              reloadRequested = false;
    bool              sheltered       = false;
    bool              reloading       = false;
    int               nextProbe       = 0;
    int               nextCheck       = 0;
    int               side            = 0;
    int               lean            = 0;
    int               preferredLean   = 0;
};

/**
 * @brief Combat/attack state including aiming and firing behavior.
 */
struct BotCombatState {
    int    attackTime           = 0;        // When attack state should expire
    int    attackStopAimTime    = 0;        // When to stop aiming at last known position
    int    lastSeenTime         = 0;        // When enemy was last seen
    // Retained across ClearEnemy, never used for firearm aim or search.
    SafePtr<Sentient> fragContact;
    BotLearn::FragMemory fragMemory;
    Vector fragPoint = vec_zero;
    bool fragStationary = false;
    SafePtr<Sentient> fragTarget;
    BotLearn::FragPhysics fragPhysics;
    BotLearn::SwitchRequest fragRequest;
    bool fragIssued = false, fragLaunched = false;
    int fragUntil = 0, fragPressed = 0, nextFrag = 0, nextHiddenFrag = 0;
    BotLearn::SwitchRequest                   pendingSwitch;
    int                                       nextSwitchCheck = 0;
    uint32_t                                  issuedSwitch    = 0;
    BotLearn::Reaction                        reaction;
    BotLearn::Motion                          motion;
    BotLearn::Aim                             aim;
    BotLearn::PendingFocus<SafePtr<Sentient>> challenger;
    int                                       spotSince = 0, nextScan = 0;
    int                                       refocusAt = 0; // After a kill, no turn to another enemy before this
    int                                       fireThroughUntil = 0; // Keep firing at an enemy that just died
    Vector                                    fireThroughAngles = vec_zero; // View when it died
    SafePtr<Weapon>                           fireThroughWeapon;
    uint32_t                                  aimSeed              = 1;
    int    lastWeaponSwitchTime = 0;        // When last weapon switch was attempted
    Vector aimOffset            = vec_zero; // Current aim offset from target center
    Vector aimOffsetTarget      = vec_zero; // Target aim offset (lerped toward)
    float  aimRaise             = 0.0f;     // Current height of the aim point above the chest
    float  aimRaiseTarget       = 0.0f;     // Chest or head (lerped toward)
    int    lastAimTime          = 0;        // Last time aim offset was updated
    int    strafeTime           = 0;        // When to change strafe direction
    int    strafeDir            = 0;        // Current strafe direction
    bool   standingStill        = false;    // Standing still to aim
    bool   crouching            = false;    // Currently crouching in combat
    bool   crouchDecided        = false;    // Whether crouch decision was made
    BotCoverState cover;
    BotTactics::Search search;
    BotTactics::Suppression suppression;
    BotTactics::Repeek repeek;
    Vector repeekGoal = vec_zero;
    Vector suppressionOffset = vec_zero;
    Vector searchGoal = vec_zero;
    Vector searchDestination = vec_zero;
    SafePtr<Sentient> spotAwarenessEnemy = NULL;
    float             spotAwareness      = 0.0f;

    void reset()
    {
        *this = BotCombatState();
    }
};

/**
 * @brief Enemy tracking state.
 */
struct BotEnemyState {
    SafePtr<Sentient> enemy    = NULL;
    bool              visible  = false;
    Vector            lastAim  = vec_zero;
    Vector            oldPos   = vec_zero; // Previous known enemy position
    Vector            lastPos  = vec_zero; // Last known enemy position
    bool              headOnly = false;    // Only the head of the enemy is visible

    void reset()
    {
        *this = BotEnemyState();
    }
};

// Added in OPM
//  What a bot sees of an enemy
enum class BotEnemyVisibility {
    None,
    Body,
    Center,
    HeadOnly // Behind low cover, only the head shows
};

enum class BotCuriousPhase {
    Run,       // Running toward the area
    Listen,    // Stopped once, looking toward the sound
    Walk,      // Walking the remaining distance
    LookAround // Arrived, sweeping the area before leaving
};

/**
 * @brief Curious state for investigating sounds/events.
 */
struct BotCuriousState {
    int             time               = 0;        // When curious state should expire (0 = not investigating)
    int             startTime          = 0;        // Start of the first investigation in a chain of retargets
    int             stimulusType       = 0;        // AI_EVENT_* that triggered curiosity
    float           stimulusDistanceSq = 0.0f;     // Distance to the stimulus when it triggered
    Vector          heardPos           = vec_zero; // Where the sound was, used to recognize the same sound
    Vector          targetPos          = vec_zero; // Approximate position the bot goes to
    bool            targetResolved     = false;    // targetPos was checked against the ground and navigation
    float           moveRadius         = 0.0f;     // 0 = move to targetPos, otherwise move near it
    bool            moveIssued         = false;    // Approach move was requested and not cleared since
    bool            moveRetried        = false;    // Approach move was reissued after ending too far away
    BotCuriousPhase phase              = BotCuriousPhase::Run;
    int             phaseUntil         = 0;        // End of the listening stop, the walk or the current look-around step
    int             lookStep           = 0;        // Look-around steps started so far
    float           lookBaseYaw        = 0.0f;     // Yaw the look-around sweeps around
    float           lookSide           = 1.0f;     // Side the sweep starts with (1 or -1)
    Vector          lookAngles         = vec_zero; // View angles of the current look-around step
    bool            lookStarted        = false;    // The look-around has begun
    bool            lookWantsClip      = false;    // Turning to the sound, then playing a recorded clip
    BotLookPlayback lookClip;
    // Not part of one investigation: a place this bot has just checked or could not reach
    Vector ignorePos   = vec_zero;
    int    ignoreUntil = 0;

    void reset()
    {
        *this = BotCuriousState();
    }

    // Forget the investigation but remember the place that was just checked
    void clearInvestigation()
    {
        const Vector keepPos   = ignorePos;
        const int    keepUntil = ignoreUntil;

        reset();
        ignorePos   = keepPos;
        ignoreUntil = keepUntil;
    }
};

/**
 * @brief Grenade avoidance state.
 */
struct BotGrenadeState {
    SafePtr<Entity> grenade   = NULL; // The grenade being avoided
    int             avoidTime = 0;    // When to stop avoiding

    void reset()
    {
        *this = BotGrenadeState();
    }
};

/**
 * @brief Window overwatch state — bot holds position at a window to scan.
 */
struct BotOverwatchState {
    Vector windowPos      = vec_zero; // World position of the window entity's centroid
    Vector standPos       = vec_zero; // Where the bot should stand (close to window, with sightline)
    Vector lookDir        = vec_zero; // Normalized direction from standPos through the window
    Vector anchorPos      = vec_zero; // Logical aim anchor for scan behavior
    int    dwellUntil       = 0;   // When to give up after reaching the stand position
    int    scanTime         = 0;   // When to next update scan angle
    int    cooldownUntil    = 0;   // Earliest time this window can be used again (anti-reentry)
    int    displacedSince   = 0;
    int    travelPauseSince = 0;   // When hazard avoidance paused the approach/return timeout
    int    committedSince   = 0;
    int    pathFailCount    = 0;
    int    spotIndex        = -1;

    void reset()
    {
        *this = BotOverwatchState();
    }
};

/**
 * @brief Human-like idle/movement behavior state.
 */
struct BotIdleBehavior {
    int  pauseTime = 0;    // When current idle pause ends
    int  lookTime  = 0;    // When to change look direction during pause
    int  walkTime  = 0;    // When to stop walking and run again
    int  leanTime  = 0;    // When to change lean state
    int  leanDir   = 0;    // Current lean direction: -1 left, 0 none, 1 right
    bool pausing   = false; // Currently in idle pause
    bool atCorner  = false; // The pause is a short stop at a corner, not a look-around on arrival
    Vector lastPathDir   = vec_zero; // Flat direction of the path in the previous frame
    Vector pauseLookDir  = vec_zero; // First direction to look at during the pause, if any
    int    nextPauseTime = 0;        // No pause before then
    // Added in OPM
    //  Look around like a recorded clip during a pause on arrival
    BotLookPlayback lookClip;

    void reset()
    {
        *this = BotIdleBehavior();
    }
};

struct BotLookTrace {
    std::optional<BotLookKind> kind;
    std::vector<BotLookPoint>  points;
    std::vector<BotRunPoint>   run; // Running on patrol or to a sound

    void reset() { *this = BotLookTrace(); }
};

enum class BotButtonAction {
    Leave,
    Clear,
    Hold,
    Toggle
};

enum class BotScriptMoveType {
    None,
    MoveTo,
    MoveNear
};

enum class BotScriptPosture {
    None,
    Stand,
    Crouch,
    Prone
};

struct BotScriptControlState {
    bool              holdPosition    = false;
    // Set when a scripted move must latch into a hold on arrival. The hold duration only
    // starts once the bot gets there, so travel time never eats into the guard time.
    bool              holdAfterMove   = false;
    float             holdDuration    = 0.0f;
    int               holdUntil       = 0;
    BotScriptMoveType moveType        = BotScriptMoveType::None;
    Vector            moveTarget      = vec_zero;
    float             moveRadius      = 0.0f;
    bool              moveStarted     = false;
    bool              hasLookTarget   = false;
    Vector            lookTarget      = vec_zero;
    bool              hasWatchTarget  = false;
    Vector            watchTarget     = vec_zero;
    BotScriptPosture  posture         = BotScriptPosture::None;
    bool              primaryFire     = false;
    bool              secondaryFire   = false;
    bool              useButton       = false;
    bool              reloadRequested = false;

    void reset()
    {
        *this = BotScriptControlState();
    }
};

enum class BotScriptCommandStatus {
    Unknown,
    Running,
    Reached,
    Failed,
    Cancelled,
    Superseded
};

struct BotScriptCommandRecord {
    int                    id     = 0;
    BotScriptCommandStatus status = BotScriptCommandStatus::Unknown;
};

static constexpr int BOT_SCRIPT_COMMAND_HISTORY_MAX = 16;

struct BotScriptCommandState {
    BotScriptCommandRecord history[BOT_SCRIPT_COMMAND_HISTORY_MAX] = {};
    int                    historyNext                            = 0;
    int                    nextId                                 = 1;
    int                    activeId                               = 0;
};

struct BotReactionState {
    int                damageAt = -1, damageTime = -1;
    SafePtr<Sentient>  damageSource;
    BotLearn::Reaction damageReaction;
    Vector             damagePos        = vec_zero;
    Vector             lookPos          = vec_zero;
    int                lookUntil        = 0;
    BotMoveClearReason moveClearReason  = BotMoveClearReason::None;
    int                nextGlanceTime   = 0; // Earliest time the bot may glance at a sound again

    void reset()
    {
        *this = BotReactionState();
    }

    // End the current look but keep the glance cooldown running
    void clearLook()
    {
        lookPos         = vec_zero;
        lookUntil       = 0;
        moveClearReason = BotMoveClearReason::None;
    }
};

// Added in OPM
//  Standing up again once nothing holds the crouch key
struct BotStanceState {
    int nextStandPress = 0; // Next press of the crouch key to stand up

    void reset()
    {
        *this = BotStanceState();
    }
};

// Added in OPM
//  Recorded takes that an idle bot plays on its own while patrolling
struct BotPatrolTakeState {
    bool committed = false;
    bool playing        = false; // The current sequence is a patrol take, claimed in BotPatrolTakes
    int  nextChoiceTime = 0;     // Next time a new patrol destination may be a take
    // Added in OPM
    //  The take being played, and where it was left when a fight interrupted it. It stays claimed until the
    //  bot rejoins it or gives up.
    std::shared_ptr<const BotSequence> take;
    BotRecentTakes                     recent;
    bool                               resumePending = false;
    float                              resumeCursor  = 0.0f; // Milliseconds into the take
    int                                resumeUntil   = 0;
    int                                nextResumeTry = 0;

    // A respawn does not make the bot forget what it just played
    void reset()
    {
        BotRecentTakes kept = std::move(recent);
        *this               = BotPatrolTakeState();
        recent              = std::move(kept);
    }
};

// Added in OPM
//  Replaying what a human did once a fight is over
struct BotAftermathState {
    // One way to play a moment, in the order to try them
    struct Attempt {
        std::shared_ptr<BotAftermathMoment> moment;
        float                               pivot    = 0.0f; // Added to the rotation
        bool                                sameSpot = false;
        bool                                recorded = false; // From the recorded position rather than from the bot
    };

    // Waiting to start, 0 when no fight just ended
    int                  pendingAt = 0;
    bool                 afterKill = false;
    Vector               enemyPos  = vec_zero;
    std::vector<Attempt> attempts;
    size_t               nextAttempt = 0;
    // Playing
    bool playing   = false;
    int  startTime = 0;
    int  reloadAt  = 0; // 0 when there is nothing to reload

    void reset() { *this = BotAftermathState(); }
};

struct BotPerceptionSnapshot {
    bool  attackActive;
    bool  curiousActive;
    bool  grenadeActive;
    bool  overwatchActive;
    bool  sequenceActive;
    bool  idleActive;
    bool  objectiveActive;
    bool  moving;
    float anchorDistSq;
    float enemyAnchorDistSq;
};

struct BotCombatIntent {
    BotLearn::MotionRequest motion;
    Weapon                 *switchTo    = nullptr;
    bool switchEmpty = false;
    BotEngagementMode  mode;
    BotMoveRequestType moveType;
    BotStuckPolicy     stuckPolicy;
    Vector             moveTarget;
    Vector             preferredDir;
    float              radius;
    BotAimDirective    aimType;
    Vector             aimTarget;
    Vector             aimAngles;
    BotButtonAction    attackLeft;
    BotButtonAction    attackRight;
    int                rightmove;
    int                upmove;
    int                leanDir;
    BotMoveClearReason moveClearReason;
    bool               run;
    bool               visibleEnemy;
    bool               updatedLastFireTime;

    void reset()
    {
        motion = {};
        switchTo            = nullptr;
        switchEmpty = false;
        mode                = BotEngagementMode::None;
        moveType            = BotMoveRequestType::None;
        stuckPolicy         = BotStuckPolicy::TrackAndGiveUp;
        moveTarget          = vec_zero;
        preferredDir        = vec_zero;
        radius              = 0.0f;
        aimType             = BotAimDirective::None;
        aimTarget           = vec_zero;
        aimAngles           = vec_zero;
        attackLeft          = BotButtonAction::Leave;
        attackRight         = BotButtonAction::Leave;
        rightmove           = 0;
        upmove              = 0;
        leanDir             = 0;
        moveClearReason     = BotMoveClearReason::None;
        run                 = true;
        visibleEnemy        = false;
        updatedLastFireTime = false;
    }
};

struct BotHazardIntent {
    BotHazardMode      mode;
    BotMoveRequestType moveType;
    BotStuckPolicy     stuckPolicy;
    Vector             moveTarget;
    Vector             preferredDir;
    float              radius;
    BotMoveClearReason moveClearReason;

    void reset()
    {
        mode            = BotHazardMode::None;
        moveType        = BotMoveRequestType::None;
        stuckPolicy     = BotStuckPolicy::TrackAndGiveUp;
        moveTarget      = vec_zero;
        preferredDir    = vec_zero;
        radius          = 0.0f;
        moveClearReason = BotMoveClearReason::None;
    }
};

struct BotTacticalIntent {
    BotTacticalMode    mode;
    BotMoveRequestType moveType;
    BotStuckPolicy     stuckPolicy;
    Vector             moveTarget;
    Vector             preferredDir;
    float              radius;
    BotAimDirective    aimType;
    Vector             aimTarget;
    Vector             aimAngles;
    BotButtonAction    attackLeft;
    BotButtonAction    attackRight;
    bool               reload;
    BotMoveClearReason moveClearReason;
    bool               run;
    bool               useObjective = false;
    bool               lockPosition; // Prevent engagement movement from overwriting anchor travel or hold
    bool               updatedLastFireTime;
    BotSequenceFrame   sequence;

    void reset()
    {
        mode                = BotTacticalMode::None;
        moveType            = BotMoveRequestType::None;
        stuckPolicy         = BotStuckPolicy::TrackAndGiveUp;
        moveTarget          = vec_zero;
        preferredDir        = vec_zero;
        radius              = 0.0f;
        aimType             = BotAimDirective::None;
        aimTarget           = vec_zero;
        aimAngles           = vec_zero;
        attackLeft          = BotButtonAction::Leave;
        attackRight         = BotButtonAction::Leave;
        reload              = false;
        moveClearReason     = BotMoveClearReason::None;
        run                 = true;
        useObjective        = false;
        lockPosition        = false;
        updatedLastFireTime = false;
        sequence.reset();
    }
};

struct BotResolvedCommand {
    BotLearn::Pace          pace = BotLearn::Pace::Generic;
    BotLearn::MotionRequest travel;
    BotLearn::MotionRequest motion;
    Weapon                 *switchTo    = nullptr;
    bool switchEmpty = false;
    BotEngagementMode  engagementMode;
    BotTacticalMode    tacticalMode;
    BotHazardMode      hazardMode;
    BotMoveRequestType moveType;
    BotStuckPolicy     stuckPolicy;
    Vector             moveTarget;
    Vector             preferredDir;
    float              radius;
    BotAimDirective    aimType;
    Vector             aimTarget;
    Vector             aimAngles;
    BotButtonAction    attackLeft;
    BotButtonAction    attackRight;
    BotButtonAction    useButton;
    int                rightmove;
    int                upmove;
    int                leanDir;
    bool               reload;
    bool               run;
    BotMoveClearReason moveClearReason;
    bool               visibleEnemy;
    bool               updatedLastFireTime;
    BotSequenceFrame   sequence; // When direct, replaces the pathing and the aim model for this frame

    void reset()
    {
        motion = {};
        switchTo            = nullptr;
        switchEmpty = false;
        engagementMode      = BotEngagementMode::None;
        tacticalMode        = BotTacticalMode::None;
        hazardMode          = BotHazardMode::None;
        moveType            = BotMoveRequestType::None;
        stuckPolicy         = BotStuckPolicy::TrackAndGiveUp;
        moveTarget          = vec_zero;
        preferredDir        = vec_zero;
        radius              = 0.0f;
        aimType             = BotAimDirective::None;
        aimTarget           = vec_zero;
        aimAngles           = vec_zero;
        attackLeft          = BotButtonAction::Leave;
        attackRight         = BotButtonAction::Leave;
        useButton           = BotButtonAction::Leave;
        rightmove           = 0;
        upmove              = 0;
        leanDir             = 0;
        reload              = false;
        run                 = true;
        moveClearReason     = BotMoveClearReason::None;
        visibleEnemy        = false;
        updatedLastFireTime = false;
        sequence.reset();
    }
};

struct BotObjective {
    BotTeam::Task task = BotTeam::Task::None;
    Vector stand = vec_zero;
    Vector look = vec_zero;
    SafePtr<Entity> usable;
    bool requiresUse = false;
    int expiresAt = 0; // Individual orders are renewed by the map script.
};

struct BotTeamState {
    BotTeam::Inbox heard;
    bool outnumbered = false;
    int side = TEAM_NONE;
    int nextAllyCue = 0;
    BotSupport::Watch support;
    Vector supportOrigin = vec_zero;
    Vector supportForward = vec_zero;
    int nextUpdate = 0;
    int lastReport = 0;
    int retryAt = 0;
    int deadline = 0;
    int holdUntil = 0;
    bool issued = false;
    bool urgent = false;
    bool authored = false;
    BotObjective goal;
};

class BotController : public Listener
{
private:
    BotMovement  movement;
    BotRotation  rotation;
    BotBeliefMap beliefMap;
    BotTeamState m_team;
    void RefreshTeam();
    void ReleaseObjective(int retry);
    BotTacticalIntent ObjectiveIntent();
    void ReserveRoute(const BotResolvedCommand& command);

    // Added in OPM
    //  Personality profile assigned at first spawn; kept for the lifetime of the bot.
    BotProfile m_profile;
    BotLearn::Personality m_style {};
    BotLearn::Attention   m_attention;
    BotLearn::PaceChoice  m_pace;
    bool       m_bFirstSpawn;

    // Grouped state structs (prevents partial-reset bugs)
    BotCombatState    m_combat;
    BotEnemyState     m_enemy;
    BotCuriousState   m_curious;
    BotGrenadeState   m_grenade;
    BotOverwatchState m_overwatch;
    BotIdleBehavior   m_idle;
    BotLookTrace      m_lookTrace;
    BotReactionState  m_reaction;

    BotPatrolTakeState m_patrolTake;
    BotAftermathState  m_aftermath;
    BotSequencePlayback m_sequence;
    SafePtr<Weapon>         m_beforeSequenceGrenade;
    int                     m_sequenceGrenadeUntil = 0;
    bool m_clearSequencePath = false; // Pending cleanup after stopping playback
    BotLearn::Patrol m_patrol;
    BotLearn::Travel m_travel;
    BotLearn::Posture m_posture;
    std::optional<Vector> m_debugWaypoint;
    int m_debugTravelTime = 0;
    BotLearn::MotionRequest AdvanceTravel(bool investigate);
    bool                    AdvancePosture(BotLearn::Phase phase, bool travelling = false);
    BotLearn::Phase         TravelPhase(bool investigate) const;
    std::optional<Vector> PatrolWaypoint(const Vector& belief);
    BotStanceState      m_stance;

    // Input
    usercmd_t  m_botCmd;
    usereyes_t m_botEyes;

    ScriptThreadLabel m_RunLabel;

    // Taunts
    int                   m_iNextTauntTime;
    int                   m_iLastFireTime;
    int                   m_iLastPosDebugTime;
    int                   m_randomSeed;
    BotEngagementMode     m_engagementMode;
    BotHistory::Ring      m_history;
    BotTacticalMode       m_tacticalMode;
    BotHazardMode         m_hazardMode;
    BotScriptControlState m_scriptControl;
    BotScriptCommandState m_scriptCommands;

private:
    DelegateHandle delegateHandle_gotKill;
    DelegateHandle delegateHandle_killed;
    DelegateHandle delegateHandle_damage;
    DelegateHandle delegateHandle_stufftext;
    DelegateHandle delegateHandle_spawned;

private:
    void RefreshFragMemory();
    void PrepareFrag(BotPerceptionSnapshot& snapshot);
    Weapon *ChooseFrag(Weapon *current);
    bool HasFragContact() const;
    bool FragAngles(Vector& angles);
    Weapon *FindWeaponWithAmmo();
    Weapon *AdvanceWeaponSwitch(Weapon *current);
    Weapon *FindMeleeWeapon(void);
    void    UseWeaponWithAmmo(void);
    void    ApplyProfilePrimaryWeapon(bool force = false);

    void CheckUse(bool blockedByDoor = false);
    bool CheckWindows(Vector *outWindowPos = nullptr, Vector *outLookDir = nullptr);
    void CheckValidWeapon(void);

    bool IsValidEnemy(Sentient *sent) const;
    float GetVisionDistance(void) const;
    float GetHorizontalViewOffset(const Vector& pos) const;
    float              GetPassiveSpotRate(Sentient *sent, float distSq, float *traceFov, bool *immediate) const;
    BotEnemyVisibility GetEnemyVisibility(Sentient *sent, float fov, float maxDistance) const;
    void  DecayPassiveSpotAwareness(void);
    bool  AdvancePassiveSpotAwareness(Sentient *sent, float rate);
    void  ResetPassiveSpotAwareness(void);

    BotMoveClearReason    RefreshPerceptionState(void);
    BotMoveClearReason    RefreshAttackState(void);
    BotMoveClearReason    RefreshCuriousState(void);
    void                  RefreshGrenadeState(void);
    void                  RefreshPatrolState(void);
    BotPerceptionSnapshot BuildPerceptionSnapshot(void) const;
    BotMoveClearReason    UpdateModeTransitions(const BotPerceptionSnapshot& snapshot);
    BotCombatIntent       AdvanceCombatStateAndBuildIntent(const BotPerceptionSnapshot& snapshot);
    BotHazardIntent       BuildHazardIntent(const BotPerceptionSnapshot& snapshot);
    BotTacticalIntent     AdvanceTacticalStateAndBuildIntent(const BotPerceptionSnapshot& snapshot);
    BotResolvedCommand
    ResolveIntents(
        const BotCombatIntent& combat,
        const BotHazardIntent& hazard,
        const BotTacticalIntent& tactical,
        const BotLearn::MotionRequest& travel,
        BotMoveClearReason perceptionClearReason,
        BotMoveClearReason transitionClearReason
    );
    void        ApplyScriptControl(BotResolvedCommand& command);
    void        ExecuteResolvedCommand(const BotResolvedCommand& command);
    void        DebugResolvedCommand(const BotResolvedCommand& command) const;
    void        ApplyButtonAction(int buttonMask, BotButtonAction action);
    const char *GetEngagementModeName(BotEngagementMode mode) const;
    const char *GetTacticalModeName(BotTacticalMode mode) const;
    const char *GetHazardModeName(BotHazardMode mode) const;
    const char *GetMoveClearReasonName(BotMoveClearReason reason) const;
    void        ClearOverwatchAnchor(const char *reason, bool startCooldown);
    int         CombatReactionDelay(bool surprise, bool competing, Sentient *seen = nullptr);
    bool        FriendlyInLineOfFire() const;
    void        BeginFireThrough(int refocusDelay);
    bool        IsFiringThrough(const BotResolvedCommand& command, Weapon *weapon) const;
    bool        AdvanceCover(BotCombatIntent& intent, Weapon *weapon, bool permitted);
    void        ApplyCoverLean();
    void        AdvanceCombatAim(BotCombatIntent& intent, Weapon *weapon, const Vector& target, bool allowMotion);
    Vector      ProbeLOSPosition(BotTactics::Search& search);
    void        AdvanceSearch(BotCombatIntent& intent);
    bool        AdvanceRepeek(BotCombatIntent& intent, Weapon *weapon, bool mayStart);
    bool        FindRepeekSpot(Vector& goal);
    bool        AdvanceSuppression(BotCombatIntent& intent, Weapon *weapon);
    bool        CanSuppress(Weapon *weapon, float clipFraction) const;
    bool        IsMovementScripted(void) const;
    bool        IsInvestigating(void) const;
    bool        CanInvestigate(const Vector& vPos, int iType) const;
    Vector      ApproximateSoundPos(const Vector& vPos, float distance);
    void        BeginInvestigation(
               const Vector& heardPos, const Vector& approxPos, int iType, float fDistanceSquared, int durationMs
           );
    void        EndInvestigation(const char *reason, bool placeChecked);
    void        ResolveInvestigationTarget(void);
    void        SetInvestigationAim(BotCombatIntent& intent, bool lookAtSound);
    void        AdvanceInvestigation(BotCombatIntent& intent);
    bool        AdvanceLookAround(BotCombatIntent& intent);
    void                          BuildLookFan(BotLookFan& fan);
    bool                          StartIdleLookClip(int maxMs);
    void                          TraceLookAround();
    void                          TraceRun();
    void        GlanceToward(const Vector& lookPos);
    void        OfferSupport(Player *ally, bool wounded);
    bool        AdvanceSupport(BotTacticalIntent& intent, const BotPerceptionSnapshot& snapshot);
    bool        IsScriptControlled(void) const;
    void        CheckSequenceInterruption(void);
    BotTacticalIntent AdvanceSequenceAndBuildIntent(void);
    void        EndSequence(BotSequenceResult result, const char *reason, bool interrupted = false);
    bool        CanChoosePatrol() const;
    bool        TryStartPatrolTake(bool chained = false);
    bool        TryChainPatrolTake();
    bool        MeetsAllyTake(const BotSequence& take, const BotPatrol::EntryPoint& entry) const;
    void        InterruptPatrolTake(const char *reason);
    bool        TryResumePatrolTake();
    void        AbandonPatrolTakeResume(const char *reason);
    void        InterruptSequence(const char *reason);
    void        FightEnded(bool kill);
    void        RefreshAftermath();
    bool        CanStartAftermath();
    void        ListAftermathAttempts();
    enum class RouteCheck {
        Clear,
        Blocked,
        Deferred // No trace left for this frame
    };
    RouteCheck  CheckAftermathRoute(const std::vector<BotSequenceSample>& samples);
    bool        StartAftermath(const BotAftermathState::Attempt& attempt, std::vector<BotSequenceSample> samples, bool still);
    bool        AdvanceAftermathReload();
    void        EndAftermath(BotSequenceResult result, const char *reason, bool interrupted);
    bool        ContinueAfterAftermath();
    void        RestoreStance(void);
    float       BotRandom(void);
    float       BotRandom(float n);
    float       BotCRandom(void);
    int         BotRandomInt(int upperExclusive);
    bool        BotRandomOneIn(int n);
    bool        BotRandomPercent(float percent);
    BotScriptCommandRecord       *FindScriptCommand(int commandId);
    const BotScriptCommandRecord *FindScriptCommand(int commandId) const;
    int                           BeginScriptMoveCommand(void);
    void                          FinishActiveScriptCommand(BotScriptCommandStatus status);

public:
    CLASS_PROTOTYPE(BotController);

    BotController();
    ~BotController();

    static void Init(void);

    void GetEyeInfo(usereyes_t *eyeinfo);
    void GetUsercmd(usercmd_t *ucmd);

    void UpdateBotStates(void);
    void CheckReload(void);

    void AimAtAimNode();
    void NoticeWoundedAlly(Player *ally);

    /**
     * @brief Warn the bot of a sound.
     *
     * @param bMayInvestigate Whether an investigation slot is available for this bot.
     * @return true if the bot is investigating this sound after the call.
     */
    bool NoticeEvent(
        Vector vPos, int iType, Entity *pEnt, float fDistanceSquared, float fRadiusSquared, bool bMayInvestigate
    );
    bool IsInvestigatingNear(const Vector& vPos, float radius) const;
    void ClearEnemy(void);

    void SendCommand(const char *text);

    void BeginLatchedHold(BotResolvedCommand& command);

    void ScriptHoldPosition(bool enabled);
    int  ScriptHoldPositionAt(const Vector& target, float duration, float radius);
    void ScriptStop(void);
    void ScriptSetPosture(BotScriptPosture posture, bool enabled);
    int  ScriptMoveTo(const Vector& target);
    int  ScriptMoveNear(const Vector& target, float radius);
    void ScriptLookAt(const Vector& target);
    void ScriptClearLook(void);
    void ScriptWatchAt(const Vector& target);
    void ScriptClearWatch(void);
    void ScriptPrimaryFire(bool enabled);
    void ScriptSecondaryFire(bool enabled);
    void ScriptUse(bool enabled);
    void ScriptReload(void);
    void ScriptReleaseControl(void);
    bool ScriptControlsUse(void) const;

    /**
     * @brief Walk to the start of a recorded sequence, then reproduce it.
     *
     * @param live Whether enemies, damage and grenades end the playback. Otherwise the bot ignores them.
     * @param error Why it cannot be played.
     * @param keepPatrolTake Whether the bot may still rejoin an interrupted patrol take afterwards.
     */
    bool PlaySequence(
        std::shared_ptr<const BotSequence> sequence,
        bool                               live,
        const BotSequenceCaller&           caller,
        str&                               error,
        size_t                             startIndex     = 0,
        bool                               flow           = false,
        bool                               keepPatrolTake = false
    );
    void StopSequence(const char *reason);
    bool IsPlayingSequence(void) const;
    const char *ScriptCommandStatus(int commandId) const;

    void Think();

    bool AllowFragLaunch(const Vector& start, const Vector& forward);
    void Spawned(void);

    void Killed(const Event& ev);
    void Damaged(const Event& ev);
    void GotKill(const Event& ev);
    void EventStuffText(const str& text);

    BotMovement&  GetMovement();
    BotBeliefMap& GetBeliefMap();

    void DrawDebugBeliefs();

public:
    void    setControlledEntity(Player *player);
    Player *getControlledEntity() const;
    void    PrintHistory() const;

private:
    SafePtr<Player> controlledEnt;
};

class BotControllerManager : public Listener
{
public:
    CLASS_PROTOTYPE(BotControllerManager);

public:
    ~BotControllerManager();

    BotController                    *createController(Player *player);
    void                              removeController(BotController *controller);
    BotController                    *findController(Entity *ent);
    const Container<BotController *>& getControllers() const;

    void Init();
    void Cleanup();
    void ThinkControllers();
    BotTeam::Board board;
    BotTeam::Roles roles;
    void LeaveTeam(int slot);
    void AllyWounded(Player *ally);
    std::array<BotObjective, TEAM_MAX> objectives;
    std::array<BotObjective, MAX_CLIENTS> assignments;
    void ForgetOpponent(int slot, Player *changedTeam = nullptr);
    void EndMatch();

private:
    std::array<int, MAX_CLIENTS> nextWoundCue {};
    Container<BotController *> controllers;
};

class BotManager : public Listener
{
public:
    CLASS_PROTOTYPE(BotManager);

public:
    BotControllerManager& getControllerManager();
    BotTacticalMemory&    GetTacticalMemory();
    BotPatrolTakes&       GetPatrolTakes();
    BotSequenceManager&   GetSequenceManager();
    BotLookClips&         GetLookClips();
    BotAftermathMoments&  GetAftermathMoments();

    void Init();
    void Cleanup();
    void Frame();
    void BroadcastEvent(Entity *originator, Vector origin, int iType, float radius);

private:
    BotControllerManager botControllerManager;
    BotTacticalMemory    m_tacticalMemory;
    BotPatrolTakes       m_patrolTakes;
    BotSequenceManager   m_sequenceManager;
    BotLookClips         m_lookClips;
    BotAftermathMoments  m_aftermathMoments;
    int                  m_nextTacticalRevalidateTime;
};

extern BotManager botManager;
