// playerbot_sequence.cpp: Recording of a player's movement, and its playback by a bot

#include "playerbot_sequence.h"
#include "playerbot.h"
#include "playerbot_take_generator.h"
#include "playerbot_take_synth.h"
#include "playerbot_look_clips.h"
#include "doors.h"
#include "gamecvars.h"
#include "g_bot.h"
#include "g_phys.h"
#include "weapon.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstring>

// Movement scales applied by PM_GetMove, see bg_pmove.cpp
extern float pm_strafespeed;
extern float pm_backspeed;

// Recorded sequence tuning. Distances are in world units, speeds in units per second, times in milliseconds.

// Version 2 adds the fire and damage marks. A take without them is still written as version 1.
static constexpr int BOT_SEQ_FILE_VERSION = 2;
static constexpr int BOT_SEQ_MAX_MS       = 60000;
// Takes shorter than this hold nothing to play
static constexpr int BOT_SEQ_MIN_MS = 200;
// Idle time kept at both ends of a take. The rest is the time needed to press the key.
static constexpr int BOT_SEQ_IDLE_KEEP_MS = 300;
// Longest time between two samples. A single command cannot move a player for longer, see Pmove.
static constexpr int BOT_SEQ_MAX_GAP_MS = 1000;
// A player moving faster than this between two samples was teleported
static constexpr float BOT_SEQ_MAX_SPEED       = 2000.0f;
static constexpr float BOT_SEQ_TELEPORT_MARGIN = 64.0f;
// Smaller changes than these do not count as activity when the ends are trimmed
static constexpr float BOT_SEQ_IDLE_DIST  = 2.0f;
static constexpr float BOT_SEQ_IDLE_ANGLE = 1.0f;

static constexpr size_t BOT_SEQ_NAME_MAX    = 32;
static constexpr size_t BOT_SEQ_MAX_SAMPLES = 8192;
static constexpr long   BOT_SEQ_MAX_FILE    = 1024 * 1024;
static constexpr int    BOT_SEQ_AUTO_NAMES  = 999;
static constexpr float  BOT_SEQ_MAX_COORD   = MAX_MAP_BOUNDS * 2;

// Takes made by botseq generate. They are not spliced again.
static constexpr const char *BOT_SEQ_GENERATED_PREFIX = "gen_";
// Takes recorded on their own from the players, see g_bot_autorecord
static constexpr const char *BOT_SEQ_AUTO_PREFIX = "rec_";
static constexpr int         BOT_SEQ_AUTO_MIN_MS = 8000;
static constexpr float       BOT_SEQ_AUTO_TRAVEL = 256.0f;
static constexpr int         BOT_SEQ_AUTO_MAX_MS = 25000;
// Pieces of a take between marks shorter than this are not replayed
static constexpr int BOT_SEQ_MARK_MIN_PIECE_MS = 5000;

// Takes made by botseq synthesize on routes walked by bots
static constexpr const char *BOT_SEQ_SYNTH_PREFIX = "syn_";
// A route ends after this time or when the bot stops walking on its own, and is kept from this length
static constexpr int   BOT_SEQ_ROUTE_MS       = 40000;
static constexpr float BOT_SEQ_ROUTE_MIN      = 768.0f;
static constexpr float BOT_SEQ_ROUTE_STEP     = 4.0f;
static constexpr int         BOT_SEQ_GENERATE_DEFAULT = 10;
static constexpr int         BOT_SEQ_GENERATE_MAX     = 100;

// A stance seen for less time than this is part of a jump or a landing, not a choice of the player
static constexpr int BOT_SEQ_STANCE_MIN_MS = 120;
// A jump key press counts when the player rises within this time
static constexpr int   BOT_SEQ_JUMP_TAKEOFF_MS   = 400;
static constexpr float BOT_SEQ_JUMP_TAKEOFF_RISE = 6.0f;

// Approach: the time allowed is this base plus the time needed to walk a detour of the straight distance
static constexpr int   BOT_SEQ_APPROACH_BASE_MS     = 15000;
static constexpr int   BOT_SEQ_APPROACH_MAX_MS      = 60000;
static constexpr float BOT_SEQ_APPROACH_MS_PER_UNIT = 12.0f;
static constexpr int   BOT_SEQ_PATH_RETRY_MS        = 500;
static constexpr int   BOT_SEQ_PATH_MAX_FAILS       = 10;
static constexpr float BOT_SEQ_START_DIST           = 24.0f;
// The path may end a bit away from the start point, as the navigation mesh keeps clear of obstacles
static constexpr float BOT_SEQ_START_NEAR_DIST = 64.0f;
static constexpr float BOT_SEQ_START_HEIGHT    = 48.0f;
// Where to go when the bot is on another floor above or below the start point. Each try takes another side.
static constexpr float BOT_SEQ_START_SIDE_DIST = 48.0f;
static constexpr float BOT_SEQ_START_SIDE_YAW  = 135.0f;

// Align: time to turn to the first view angles, and to reach the exact start position
static constexpr float BOT_SEQ_ALIGN_MS_PER_DEGREE = 4.0f;
static constexpr int   BOT_SEQ_ALIGN_MIN_MS        = 250;
static constexpr int   BOT_SEQ_ALIGN_MAX_MS        = 700;
static constexpr int   BOT_SEQ_ALIGN_TIMEOUT_MS    = 2500;
static constexpr float BOT_SEQ_ALIGN_DIST          = 10.0f;
static constexpr float BOT_SEQ_ALIGN_MAX_DIST      = 32.0f;

// Play: the recording is followed at full rate up to the first distance, and waits for the bot at the second
static constexpr float BOT_SEQ_LAG_FREE = 3.0f;
static constexpr float BOT_SEQ_LAG_STOP = 40.0f;
// The speed reached in this time is the one the player was going for
static constexpr float BOT_SEQ_CRUISE_LOOKAHEAD_MS = 300.0f;
// Correction speed for each unit of position error
static constexpr float BOT_SEQ_CORRECTION_GAIN = 6.0f;
// Errors below these leave the recorded keys untouched, along and across the recorded direction
static constexpr float BOT_SEQ_DEADZONE_ALONG  = 2.0f;
static constexpr float BOT_SEQ_DEADZONE_ACROSS = 3.0f;
// A key much weaker than the other one is dropped, so that the legs keep playing a straight animation
static constexpr float BOT_SEQ_MIN_KEY_RATIO = 0.08f;
// Slower than this is not worth a key
static constexpr float BOT_SEQ_MIN_SPEED = 5.0f;
// The recording stands still below this speed
static constexpr float BOT_SEQ_STILL_SPEED = 15.0f;
// While standing still, walk back when farther than the first distance, until closer than the second
static constexpr float BOT_SEQ_HOLD_START_DIST = 10.0f;
static constexpr float BOT_SEQ_HOLD_STOP_DIST  = 4.0f;
// Slower than this the ground friction wins
static constexpr float BOT_SEQ_HOLD_MIN_SPEED = 60.0f;
// The crouch key toggles on press, so press it again only after the stance had time to change
static constexpr int BOT_SEQ_STANCE_RETRY_MS = 200;
static constexpr int BOT_SEQ_JUMP_RETRY_MS   = 300;

// The bot hardly moves when it is slower than this part of the requested speed for this time. It is then caught on
// something that the player just slid past. Follow the recorded line from the nearest point on, with a short look-ahead.
static constexpr float BOT_SEQ_STALL_SPEED_RATIO = 0.35f;
static constexpr int   BOT_SEQ_STALL_MS          = 100;
static constexpr float BOT_SEQ_STALL_LOOKBACK_MS = 1500.0f;
static constexpr float BOT_SEQ_STALL_LOOKAHEAD   = 6.0f;
// When that is not enough, it also tries to slip past the obstacle on either side, for this time each
static constexpr int   BOT_SEQ_STALL_TRY_MS   = 150;
static constexpr float BOT_SEQ_STALL_SIDES[3] = {0.0f, 1.0f, -1.0f};

// A door may be in another position than when recording. Turn to it at this speed in degrees per second, to use it.
static constexpr float BOT_SEQ_DOOR_TURN_SPEED = 400.0f;
static constexpr float BOT_SEQ_DOOR_DIST       = 24.0f;
static constexpr int   BOT_SEQ_DOOR_MS         = 5000; // Time for the door to close and open again

// Losing the track
static constexpr float BOT_SEQ_LOST_DIST       = 64.0f;
static constexpr float BOT_SEQ_LOST_STILL_DIST = 24.0f; // While the recording stands still
static constexpr float BOT_SEQ_LOST_HEIGHT     = 96.0f;
static constexpr int   BOT_SEQ_LOST_MS         = 1500;
static constexpr float BOT_SEQ_MIN_PROGRESS_MS = 100.0f; // Recording time that counts as progress
static constexpr int   BOT_SEQ_SETTLE_MS       = 700;    // Time to reach the last position
static constexpr int   BOT_SEQ_DEBUG_MS        = 250;

static bool IsCrouched(const Entity *ent)
{
    return ent->maxs.z <= CROUCH_RUN_MAXS_Z;
}

static bool IsOnGround(Player *player)
{
    return player->groundentity || player->client->ps.walking;
}

// The door that blocks the way in this direction. An open one can do that too, when it swung to this side.
static Door *FindBlockingDoor(Player *player, const Vector& direction)
{
    const Vector  start = player->origin + Vector(0, 0, STEPSIZE);
    const trace_t trace = G_Trace(
        start,
        player->mins,
        player->maxs - Vector(0, 0, STEPSIZE),
        start + direction * BOT_SEQ_DOOR_DIST,
        player,
        MASK_PLAYERSOLID,
        false,
        "BotSequencePlayback"
    );

    if (!trace.ent || !trace.ent->entity || !trace.ent->entity->IsSubclassOfDoor()) {
        return nullptr;
    }

    return static_cast<Door *>(trace.ent->entity);
}

static const char *GetStanceName(BotSequenceStance stance)
{
    switch (stance) {
    case BotSequenceStance::Crouch:
        return "crouch";
    case BotSequenceStance::Prone:
        return "prone";
    case BotSequenceStance::Stand:
    default:
        return "stand";
    }
}

static const char *GetLeanName(int lean)
{
    return lean < 0 ? "left" : lean > 0 ? "right" : "none";
}

static int GetLean(int buttons)
{
    const int lean = buttons & (BUTTON_LEAN_LEFT | BUTTON_LEAN_RIGHT);

    if (lean == BUTTON_LEAN_LEFT) {
        return -1;
    }
    return lean == BUTTON_LEAN_RIGHT ? 1 : 0;
}

//
// BotSequence
//

int BotSequence::Duration() const
{
    return samples.empty() ? 0 : samples.back().time;
}

size_t BotSequence::SampleIndexAt(float time) const
{
    const auto it = std::lower_bound(
        samples.begin(), samples.end(), time, [](const BotSequenceSample& s, float t) { return s.time < t; }
    );

    return it == samples.end() ? samples.size() - 1 : it - samples.begin();
}

Vector BotSequence::OriginAt(float time) const
{
    const size_t             index = SampleIndexAt(time);
    const BotSequenceSample& to    = samples[index];

    if (index == 0 || time >= to.time) {
        return to.origin;
    }

    const BotSequenceSample& from = samples[index - 1];
    const float              frac = (time - from.time) / (float)(to.time - from.time);

    return from.origin + (to.origin - from.origin) * frac;
}

Vector BotSequence::AnglesAt(float time) const
{
    const size_t             index = SampleIndexAt(time);
    const BotSequenceSample& to    = samples[index];

    if (index == 0 || time >= to.time) {
        return Vector(to.pitch, to.yaw, 0);
    }

    const BotSequenceSample& from = samples[index - 1];
    const float              frac = (time - from.time) / (float)(to.time - from.time);

    return Vector(
        from.pitch + AngleSubtract(to.pitch, from.pitch) * frac, from.yaw + AngleSubtract(to.yaw, from.yaw) * frac, 0
    );
}

float BotSequence::PeakSpeed(float from, float to) const
{
    float peak = 0.0f;

    for (size_t i = Q_max(SampleIndexAt(from), (size_t)1); i < samples.size(); i++) {
        const Vector delta = samples[i].origin - samples[i - 1].origin;

        peak = Q_max(peak, delta.lengthXY() * 1000.0f / (samples[i].time - samples[i - 1].time));
        if (samples[i].time >= to) {
            break;
        }
    }

    return peak;
}

Vector BotSequence::PointAfterNearest(const Vector& pos, float from, float to, float distance) const
{
    const size_t lastIndex  = SampleIndexAt(to);
    size_t       bestIndex  = lastIndex; // End of the nearest segment
    Vector       best       = OriginAt(to);
    float        bestDistSq = (best - pos).lengthXYSquared();

    const auto segmentEnd = [&](size_t i)
    {
        return i == lastIndex ? OriginAt(to) : samples[i].origin;
    };

    for (size_t i = lastIndex; i > 0 && samples[i].time > from; i--) {
        const Vector start    = samples[i - 1].origin;
        const Vector segment  = segmentEnd(i) - start;
        const Vector offset   = pos - start;
        const float  lengthSq = segment.lengthXYSquared();
        const float  frac     = lengthSq > 0 ? Q_clamp_float(DotProduct2D(offset, segment) / lengthSq, 0, 1) : 0;
        const Vector point    = start + segment * frac;
        const float  distSq   = (point - pos).lengthXYSquared();

        if (distSq < bestDistSq) {
            best       = point;
            bestDistSq = distSq;
            bestIndex  = i;
        }
    }

    for (size_t i = bestIndex; i <= lastIndex; i++) {
        const Vector end    = segmentEnd(i);
        const float  length = (end - best).lengthXY();

        if (length >= distance) {
            return best + (end - best) * (distance / length);
        }
        distance -= length;
        best = end;
    }

    return best;
}

// Find out what the player did, from the results rather than from the keys: a key may have had no effect.
void BotSequence::Prepare()
{
    const size_t count  = samples.size();
    bool         crouch = false;

    for (const BotSequenceSample& sample : samples) {
        if (sample.onGround) {
            crouch = sample.stance != BotSequenceStance::Stand;
            break;
        }
    }

    for (size_t i = 0; i < count; i++) {
        BotSequenceSample& sample       = samples[i];
        const bool         stanceCrouch = sample.stance != BotSequenceStance::Stand;

        if (sample.onGround && stanceCrouch != crouch) {
            bool lasting = true;

            for (size_t j = i; j < count && samples[j].time <= sample.time + BOT_SEQ_STANCE_MIN_MS; j++) {
                if (samples[j].onGround && (samples[j].stance != BotSequenceStance::Stand) != stanceCrouch) {
                    lasting = false;
                    break;
                }
            }

            if (lasting) {
                crouch = stanceCrouch;
            }
        }
        sample.wantCrouch = crouch;
        sample.jump       = false;

        if (sample.upmove <= 0 || (i > 0 && (samples[i - 1].upmove > 0 || !samples[i - 1].onGround))) {
            continue;
        }

        for (size_t j = i; j < count && samples[j].time <= sample.time + BOT_SEQ_JUMP_TAKEOFF_MS; j++) {
            if (!samples[j].onGround && samples[j].origin.z > sample.origin.z + BOT_SEQ_JUMP_TAKEOFF_RISE) {
                sample.jump = true;
                break;
            }
        }
    }
}

//
// BotSequenceCaller
//

BotSequenceCaller::BotSequenceCaller(gentity_t *ent)
    : m_player(ent && ent->entity ? static_cast<Player *>(ent->entity) : nullptr)
{}

BotSequenceCaller BotSequenceCaller::Quiet()
{
    BotSequenceCaller caller;
    caller.m_quiet = true;
    return caller;
}

Player *BotSequenceCaller::GetPlayer() const
{
    return m_player;
}

void BotSequenceCaller::Print(const char *fmt, ...) const
{
    char    text[900];
    va_list args;

    if (m_quiet && !g_bot_debug_state->integer) {
        return;
    }

    va_start(args, fmt);
    Q_vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    gi.Printf("botseq: %s\n", text);

    if (m_player && !G_IsBot(m_player->edict)) {
        // Quotes would end the string of the server command
        std::replace(text, text + strlen(text), '"', '\'');
        gi.SendServerCommand(m_player->edict - g_entities, "print \"botseq: %s\n\"", text);
    }
}

//
// BotSequencePlayback
//

void BotSequencePlayback::Start(
    std::shared_ptr<const BotSequence> sequence,
    bool                               live,
    const BotSequenceCaller&           caller,
    Player                            *bot,
    size_t                             startIndex
)
{
    startIndex            = Q_min(startIndex, sequence->samples.size() - 1);
    const float startDist = (sequence->samples[startIndex].origin - bot->origin).length();

    m_sequence = std::move(sequence);
    m_caller   = caller;
    m_live     = live;
    m_fidelity.reset();

    m_state               = State();
    m_state.startIndex    = startIndex;
    m_state.phase         = BotSequencePhase::Approach;
    m_state.phaseStart    = level.inttime;
    m_state.bestStartDist = startDist;
    m_state.approachTimeout =
        level.inttime
        + Q_min(BOT_SEQ_APPROACH_BASE_MS + (int)(startDist * BOT_SEQ_APPROACH_MS_PER_UNIT), BOT_SEQ_APPROACH_MAX_MS);
}

const BotSequenceSample& BotSequencePlayback::StartSample() const
{
    return m_sequence->samples[m_state.startIndex];
}

float BotSequencePlayback::GetCursor() const
{
    return m_state.cursor;
}

void BotSequencePlayback::Stop()
{
    m_state = State();
    m_sequence.reset();
}

bool BotSequencePlayback::IsActive() const
{
    return m_state.phase != BotSequencePhase::Inactive;
}

bool BotSequencePlayback::IsLive() const
{
    return m_live;
}

const BotSequence *BotSequencePlayback::GetSequence() const
{
    return m_sequence.get();
}

const BotSequenceFidelity& BotSequencePlayback::GetFidelity() const
{
    return m_fidelity;
}

const BotSequenceCaller& BotSequencePlayback::GetCaller() const
{
    return m_caller;
}

BotSequenceResult BotSequencePlayback::Advance(Player *bot, bool moving, BotSequenceFrame& frame, const char *& reason)
{
    frame.reset();

    switch (m_state.phase) {
    case BotSequencePhase::Approach:
        return AdvanceApproach(bot, moving, frame, reason);
    case BotSequencePhase::Align:
        return AdvanceAlign(bot, frame, reason);
    case BotSequencePhase::Play:
        return AdvancePlay(bot, frame, reason);
    case BotSequencePhase::Inactive:
    default:
        reason = "not started";
        return BotSequenceResult::Aborted;
    }
}

BotSequenceResult
BotSequencePlayback::AdvanceApproach(Player *bot, bool moving, BotSequenceFrame& frame, const char *& reason)
{
    const Vector start      = StartSample().origin;
    const Vector delta      = start - bot->origin;
    const float  dist       = delta.lengthXY();
    const bool   sameHeight = fabs(delta.z) <= BOT_SEQ_START_HEIGHT;
    // The path of the previous activity may still be there until the first request
    const bool travelling = moving && m_state.nextPathTime;

    if (sameHeight && (dist <= BOT_SEQ_START_DIST || (!travelling && dist <= BOT_SEQ_START_NEAR_DIST))
        && !bot->GetLadder()) {
        BeginAlign(bot);
        return AdvanceAlign(bot, frame, reason);
    }

    if (level.inttime >= m_state.approachTimeout) {
        reason = "could not reach the start point in time";
        return BotSequenceResult::Aborted;
    }

    if (travelling || level.inttime < m_state.nextPathTime) {
        return BotSequenceResult::Running;
    }

    if (dist < m_state.bestStartDist - BOT_SEQ_START_NEAR_DIST) {
        m_state.bestStartDist = dist;
        m_state.failedPaths   = 0;
    } else if (++m_state.failedPaths > BOT_SEQ_PATH_MAX_FAILS) {
        reason = "no path to the start point";
        return BotSequenceResult::Aborted;
    }

    m_state.nextPathTime = level.inttime + BOT_SEQ_PATH_RETRY_MS;
    frame.moveToStart    = true;
    frame.startPos       = start;

    if (!sameHeight && dist <= BOT_SEQ_START_NEAR_DIST) {
        // On another floor, right above or below the start point. BotMovement takes that for an arrival,
        // so go to a point beside it.
        const float yaw = DEG2RAD(m_state.failedPaths * BOT_SEQ_START_SIDE_YAW);
        frame.startPos += Vector(cosf(yaw), sinf(yaw), 0) * BOT_SEQ_START_SIDE_DIST;
    }
    return BotSequenceResult::Running;
}

void BotSequencePlayback::BeginAlign(Player *bot)
{
    const BotSequenceSample& first = StartSample();

    m_state.phase       = BotSequencePhase::Align;
    m_state.phaseStart  = level.inttime;
    m_state.alignAngles = bot->GetViewAngles();

    const float turn = Q_max(
        fabs(AngleSubtract(first.yaw, m_state.alignAngles[YAW])),
        fabs(AngleSubtract(first.pitch, m_state.alignAngles[PITCH]))
    );
    m_state.alignTime = Q_clamp_int(turn * BOT_SEQ_ALIGN_MS_PER_DEGREE, BOT_SEQ_ALIGN_MIN_MS, BOT_SEQ_ALIGN_MAX_MS);
}

BotSequenceResult BotSequencePlayback::AdvanceAlign(Player *bot, BotSequenceFrame& frame, const char *& reason)
{
    const BotSequenceSample& first   = StartSample();
    const int                elapsed = level.inttime - m_state.phaseStart;
    Vector                   error   = first.origin - bot->origin;

    error.z = 0;

    const float dist = error.lengthXY();
    const bool  aligned =
        elapsed >= m_state.alignTime && dist <= BOT_SEQ_ALIGN_DIST && IsCrouched(bot) == first.wantCrouch;

    if (aligned || elapsed >= BOT_SEQ_ALIGN_TIMEOUT_MS) {
        if (dist > BOT_SEQ_ALIGN_MAX_DIST) {
            reason = "could not reach the exact start point";
            return BotSequenceResult::Aborted;
        }

        BeginPlay(bot);
        return AdvancePlay(bot, frame, reason);
    }

    float frac = Q_min(1.0f, (elapsed + level.intframetime) / (float)m_state.alignTime);
    frac       = frac * frac * (3.0f - 2.0f * frac);

    frame.direct = true;
    for (int axis : {PITCH, YAW}) {
        const float target = axis == PITCH ? first.pitch : first.yaw;
        frame.angles[axis] = m_state.alignAngles[axis] + AngleSubtract(target, m_state.alignAngles[axis]) * frac;
    }

    HoldPosition(bot, error, frame);
    frame.upmove = ControlStance(bot, first.wantCrouch);
    return BotSequenceResult::Running;
}

void BotSequencePlayback::BeginPlay(Player *bot)
{
    m_state.phase          = BotSequencePhase::Play;
    m_state.phaseStart     = level.inttime;
    m_state.cursor         = (float)StartSample().time;
    m_state.sampleIndex    = m_state.startIndex;
    m_state.progressCursor = m_state.cursor;
    m_state.correcting     = false;
    m_state.progressTime = level.inttime;
    m_state.lastOrigin   = bot->origin;
}

void BotSequencePlayback::Measure(Player *bot, const Vector& error, int dt)
{
    const BotSequenceSample& sample = m_sequence->samples[m_state.sampleIndex];
    const float              dist   = error.lengthXY();
    const float yawError = fabs(AngleSubtract(bot->GetViewAngles()[YAW], m_sequence->AnglesAt(m_state.cursor)[YAW]));

    m_fidelity.frames++;
    m_fidelity.playedMs += dt;
    m_fidelity.errorSum += dist;
    m_fidelity.errorMax = Q_max(m_fidelity.errorMax, dist);
    m_fidelity.yawErrorSum += yawError;
    m_fidelity.yawErrorMax = Q_max(m_fidelity.yawErrorMax, yawError);

    if (sample.onGround && IsOnGround(bot) && IsCrouched(bot) != sample.wantCrouch) {
        m_fidelity.stanceMismatchMs += dt;
    }
}

BotSequenceResult BotSequencePlayback::AdvancePlay(Player *bot, BotSequenceFrame& frame, const char *& reason)
{
    const BotSequence& sequence = *m_sequence;
    const float        duration = sequence.Duration();
    const int          dt       = level.intframetime;
    const bool         onGround = IsOnGround(bot);

    Vector      error  = sequence.OriginAt(m_state.cursor) - bot->origin;
    const float height = fabs(error.z);
    error.z            = 0;
    const float dist   = error.lengthXY();

    // A blocked player keeps its velocity, so look at the distance made
    const float speedMade = (bot->origin - m_state.lastOrigin).lengthXY() * 1000.0f / Q_max(1, dt);
    m_state.lastOrigin    = bot->origin;

    Measure(bot, error, dt);

    //
    // What the recording does next
    //
    const float              next  = Q_min(m_state.cursor + dt, duration);
    const BotSequenceSample& ahead = sequence.samples[sequence.SampleIndexAt(next)];
    const bool               keys  = next > m_state.cursor && (ahead.forwardmove || ahead.rightmove);
    Vector                   trackVelocity;

    if (next > m_state.cursor) {
        trackVelocity =
            (sequence.OriginAt(next) - sequence.OriginAt(m_state.cursor)) * (1000.0f / (next - m_state.cursor));
        trackVelocity.z = 0;
    }

    const float trackSpeed = trackVelocity.lengthXY();
    const bool  still      = !keys && trackSpeed < BOT_SEQ_STILL_SPEED;

    //
    // The end
    //
    if (m_state.cursor >= duration) {
        if (!m_state.settleSince) {
            m_state.settleSince = level.inttime;
        }
        const BotSequenceSample& last    = sequence.samples.back();
        const bool               running = last.forwardmove || last.rightmove;

        if (running || dist <= BOT_SEQ_HOLD_START_DIST || level.inttime >= m_state.settleSince + BOT_SEQ_SETTLE_MS) {
            return BotSequenceResult::Completed;
        }
    }

    //
    // Losing the track
    //
    const int patience = m_state.atDoor ? BOT_SEQ_DOOR_MS : BOT_SEQ_LOST_MS;

    if (dist > (still ? BOT_SEQ_LOST_STILL_DIST : BOT_SEQ_LOST_DIST) || height > BOT_SEQ_LOST_HEIGHT) {
        if (!m_state.offTrackSince) {
            m_state.offTrackSince = level.inttime;
        } else if (level.inttime >= m_state.offTrackSince + patience) {
            reason = height > BOT_SEQ_LOST_HEIGHT ? "above or below the track" : "too far from the track";
            return BotSequenceResult::Aborted;
        }
    } else {
        m_state.offTrackSince = 0;
    }

    if (m_state.cursor >= m_state.progressCursor + BOT_SEQ_MIN_PROGRESS_MS || m_state.settleSince) {
        m_state.progressCursor = m_state.cursor;
        m_state.progressTime   = level.inttime;
        m_state.atDoor         = false;
    } else if (level.inttime >= m_state.progressTime + patience) {
        reason = "blocked, no progress along the track";
        return BotSequenceResult::Aborted;
    }

    //
    // Advance the recording. It waits for a bot that is behind, but pauses and falls keep their length.
    //
    float rate = 1.0f;

    if (!still) {
        float lag = dist;

        if (trackSpeed >= BOT_SEQ_STILL_SPEED && DotProduct2D(error, trackVelocity) < 0) {
            // Ahead of the recording, only the distance to the side counts
            const Vector direction = trackVelocity * (1.0f / trackSpeed);
            lag                    = (error - direction * DotProduct2D(error, direction)).lengthXY();
        }
        rate = Q_clamp_float((BOT_SEQ_LAG_STOP - lag) / (BOT_SEQ_LAG_STOP - BOT_SEQ_LAG_FREE), 0.0f, 1.0f);
        if (!onGround && rate > 0.0f) {
            rate = 1.0f;
        }
    }

    m_state.cursor = Q_min(m_state.cursor + dt * rate, duration);

    const size_t index = sequence.SampleIndexAt(m_state.cursor);
    for (size_t i = m_state.sampleIndex + 1; i <= index; i++) {
        if (sequence.samples[i].jump) {
            m_state.jumpUntil = level.inttime + BOT_SEQ_JUMP_RETRY_MS;
        }
    }
    m_state.sampleIndex = index;

    const BotSequenceSample& sample = sequence.samples[index];

    const Vector recordedAngles = sequence.AnglesAt(m_state.cursor);

    frame.direct = true;
    frame.angles = recordedAngles;
    if (m_state.lookingAway) {
        frame.angles        = TurnToward(bot, recordedAngles);
        m_state.lookingAway = fabs(AngleSubtract(frame.angles[YAW], recordedAngles[YAW])) > 1.0f
                           || fabs(AngleSubtract(frame.angles[PITCH], recordedAngles[PITCH])) > 1.0f;
    }

    //
    // Move: the recorded keys, corrected toward the recorded position
    //
    if (still || m_state.settleSince) {
        HoldPosition(bot, error, frame);
    } else {
        Vector velocity;

        m_state.correcting = false;

        if (keys) {
            const float yaw      = DEG2RAD(recordedAngles[YAW]);
            const float forward  = ahead.forwardmove * (ahead.forwardmove < 0 ? pm_backspeed : 1.0f);
            const float right    = ahead.rightmove * pm_strafespeed;
            const float strength = Q_max(fabs(forward), fabs(right)) / 127.0f;
            // This bot may be faster than the player was, with a lighter weapon
            const float speed = Q_min(
                strength * bot->client->ps.speed,
                sequence.PeakSpeed(m_state.cursor, m_state.cursor + BOT_SEQ_CRUISE_LOOKAHEAD_MS)
            );

            velocity = Vector(cosf(yaw) * forward + sinf(yaw) * right, sinf(yaw) * forward - cosf(yaw) * right, 0);
            VectorNormalize2D(velocity);
            velocity *= speed * rate;
        } else {
            // Slowing down after the keys were released
            velocity = trackVelocity * rate;
        }

        // Without a move of its own, such as while the recording waits, go straight to the recorded position
        Vector direction = velocity.lengthXY() > 1.0f ? velocity : error;
        direction.z      = 0;
        VectorNormalize2D(direction);

        float  along  = DotProduct2D(error, direction);
        Vector across = error - direction * along;

        if (fabs(along) < BOT_SEQ_DEADZONE_ALONG) {
            along = 0.0f;
        }
        if (across.lengthXY() < BOT_SEQ_DEADZONE_ACROSS) {
            across = vec_zero;
        }
        // Slow down when ahead of the recording, but never turn back
        const float speed = Q_max(0.0f, velocity.lengthXY() + along * BOT_SEQ_CORRECTION_GAIN);
        velocity          = direction * speed + across * BOT_SEQ_CORRECTION_GAIN;

        if (!onGround || speedMade >= speed * BOT_SEQ_STALL_SPEED_RATIO) {
            m_state.stalledSince = 0;
        } else if (!m_state.stalledSince) {
            m_state.stalledSince = level.inttime;
        } else if (level.inttime >= m_state.stalledSince + BOT_SEQ_STALL_MS) {
            velocity = GetAround(bot, direction, frame) * speed;
        }

        Steer(bot, velocity, frame);
        frame.run = ahead.run;
    }

    frame.lean = sample.lean;

    if (level.inttime < m_state.jumpUntil && onGround && !IsCrouched(bot)) {
        frame.upmove = 127;
    } else {
        if (!onGround) {
            m_state.jumpUntil = 0;
        }
        frame.upmove = ControlStance(bot, sample.wantCrouch);
    }

    if (g_bot_debug_state->integer >= 2 && level.inttime >= m_state.nextDebugTime) {
        m_state.nextDebugTime = level.inttime + BOT_SEQ_DEBUG_MS;
        gi.Printf(
            "BOT %s: sequence %.0f/%.0fms rate=%.2f err=%.1f dz=%.0f pos=(%.0f, %.0f, %.0f) yaw=%.0f keys=%d,%d,%d "
            "run=%d "
            "leanangle=%.0f height=%.0f/%d want=%s ground=%d\n",
            bot->client->pers.netname,
            m_state.cursor,
            duration,
            rate,
            dist,
            height,
            bot->origin.x,
            bot->origin.y,
            bot->origin.z,
            frame.angles[YAW],
            frame.forwardmove,
            frame.rightmove,
            frame.upmove,
            frame.run,
            bot->client->ps.fLeanAngle,
            bot->maxs.z,
            bot->viewheight,
            sample.wantCrouch ? "crouch" : "stand",
            onGround
        );
    }

    return BotSequenceResult::Running;
}

// Direction to take when something stops the bot on the way
Vector BotSequencePlayback::GetAround(Player *bot, const Vector& direction, BotSequenceFrame& frame)
{
    const Vector position = m_sequence->OriginAt(m_state.cursor);
    Vector       toLine   = m_sequence->PointAfterNearest(
                        bot->origin, m_state.cursor - BOT_SEQ_STALL_LOOKBACK_MS, m_state.cursor, BOT_SEQ_STALL_LOOKAHEAD
                    )
                  - bot->origin;

    if (VectorNormalize2D(toLine) <= 1.0f) {
        toLine = direction;
    }
    toLine.z = 0;

    Door *door = FindBlockingDoor(bot, toLine);
    if (door) {
        const Vector eyes = bot->origin + Vector(0, 0, bot->viewheight);
        Vector       look = (door->centroid - eyes).toAngles();

        look[PITCH]         = 0;
        frame.angles        = TurnToward(bot, look);
        frame.openDoor      = true;
        m_state.atDoor      = true;
        m_state.lookingAway = true;
        return toLine;
    }

    if (position.z > bot->origin.z + STEPSIZE) {
        // Too high for a step, so a jump was missed
        m_state.jumpUntil = level.inttime + BOT_SEQ_JUMP_RETRY_MS;
        return toLine;
    }

    const int   stallTime = level.inttime - m_state.stalledSince - BOT_SEQ_STALL_MS;
    const float side      = BOT_SEQ_STALL_SIDES[stallTime / BOT_SEQ_STALL_TRY_MS % 3];
    Vector      around(toLine.x - toLine.y * side, toLine.y + toLine.x * side, 0);

    VectorNormalize2D(around);
    return around;
}

// Next view angles on the way to these ones
Vector BotSequencePlayback::TurnToward(Player *bot, const Vector& angles) const
{
    const float maxTurn = BOT_SEQ_DOOR_TURN_SPEED * level.frametime;
    Vector      next    = bot->GetViewAngles();

    for (int axis : {PITCH, YAW}) {
        next[axis] += Q_clamp_float(AngleSubtract(angles[axis], next[axis]), -maxTurn, maxTurn);
    }
    next[ROLL] = 0;

    return next;
}

// Set the keys that give this velocity with the view of the frame
void BotSequencePlayback::Steer(Player *bot, const Vector& velocity, BotSequenceFrame& frame) const
{
    const float speed = velocity.lengthXY();

    if (speed < BOT_SEQ_MIN_SPEED) {
        return;
    }

    // Ground speed is the maximum speed scaled by the strongest key
    const float maxSpeed = Q_max(1.0f, (float)bot->client->ps.speed);
    const float yaw      = DEG2RAD(frame.angles[YAW]);
    float       forward  = velocity.x * cosf(yaw) + velocity.y * sinf(yaw);
    float       right    = velocity.x * sinf(yaw) - velocity.y * cosf(yaw);
    const float scale    = 127.0f * Q_min(1.0f, speed / maxSpeed) / Q_max(fabs(forward), fabs(right));

    forward *= scale;
    right *= scale;
    if (forward < 0) {
        forward /= pm_backspeed;
    }
    right /= pm_strafespeed;

    const float strongest = Q_max(fabs(forward), fabs(right));
    if (strongest > 127.0f) {
        forward *= 127.0f / strongest;
        right *= 127.0f / strongest;
    }

    if (fabs(forward) < fabs(right) * BOT_SEQ_MIN_KEY_RATIO) {
        forward = 0;
    } else if (fabs(right) < fabs(forward) * BOT_SEQ_MIN_KEY_RATIO) {
        right = 0;
    }

    frame.forwardmove = Q_clamp_int(lroundf(forward), -127, 127);
    frame.rightmove   = Q_clamp_int(lroundf(right), -127, 127);
}

// Stand still, or walk back to the recorded spot when too far from it
void BotSequencePlayback::HoldPosition(Player *bot, const Vector& error, BotSequenceFrame& frame)
{
    const float dist = error.lengthXY();

    m_state.correcting = dist > (m_state.correcting ? BOT_SEQ_HOLD_STOP_DIST : BOT_SEQ_HOLD_START_DIST);
    frame.run          = false;

    if (m_state.correcting) {
        Steer(bot, error * (Q_max(BOT_SEQ_HOLD_MIN_SPEED, dist * BOT_SEQ_CORRECTION_GAIN) / dist), frame);
    }
}

// Pressing the crouch key switches between standing and crouching, holding it does nothing.
// Press it for one frame whenever the stance is not the recorded one.
int BotSequencePlayback::ControlStance(Player *bot, bool wantCrouch)
{
    if (IsCrouched(bot) == wantCrouch || !IsOnGround(bot) || level.inttime < m_state.nextStanceTime) {
        return 0;
    }

    m_state.nextStanceTime = level.inttime + BOT_SEQ_STANCE_RETRY_MS;
    return -127;
}

//
// Files
//

static bool IsValidSequenceName(const char *name)
{
    const size_t length = strlen(name);

    if (!length || length > BOT_SEQ_NAME_MAX) {
        return false;
    }

    return std::all_of(
        name,
        name + length,
        [](unsigned char c)
        { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }
    );
}

static str GetSequenceMap()
{
    str map = level.mapname;

    map.tolower();
    return map;
}

static str GetSequenceDirectory()
{
    return "bots/sequences/" + GetSequenceMap();
}

static std::vector<std::string> SplitWords(const std::string& line)
{
    std::vector<std::string> words;
    size_t                   pos = 0;

    while ((pos = line.find_first_not_of(" \t", pos)) != std::string::npos) {
        const size_t end = Q_min(line.find_first_of(" \t", pos), line.size());

        words.push_back(line.substr(pos, end - pos));
        pos = end;
    }

    return words;
}

static bool ParseInt(const std::string& word, int minValue, int maxValue, int& value)
{
    char *end;

    errno             = 0;
    const long parsed = strtol(word.c_str(), &end, 10);

    if (end == word.c_str() || *end || errno || parsed < minValue || parsed > maxValue) {
        return false;
    }

    value = parsed;
    return true;
}

static bool ParseFloat(const std::string& word, float limit, float& value)
{
    char       *end;
    const float parsed = strtof(word.c_str(), &end);

    // The comparison is written so that NaN fails it
    if (end == word.c_str() || *end || !(fabs(parsed) <= limit)) {
        return false;
    }

    value = parsed;
    return true;
}

static bool ParseSample(const std::vector<std::string>& words, BotSequenceSample& sample)
{
    if (words.size() != 14) {
        return false;
    }

    if (!ParseInt(words[1], 0, BOT_SEQ_MAX_MS + BOT_SEQ_MAX_GAP_MS, sample.time)
        || !ParseFloat(words[2], BOT_SEQ_MAX_COORD, sample.origin.x)
        || !ParseFloat(words[3], BOT_SEQ_MAX_COORD, sample.origin.y)
        || !ParseFloat(words[4], BOT_SEQ_MAX_COORD, sample.origin.z) || !ParseFloat(words[5], 90.0f, sample.pitch)
        || !ParseFloat(words[6], 360.0f, sample.yaw) || !ParseInt(words[7], -127, 127, sample.forwardmove)
        || !ParseInt(words[8], -127, 127, sample.rightmove) || !ParseInt(words[9], -127, 127, sample.upmove)) {
        return false;
    }

    const std::string& speed  = words[10];
    const std::string& lean   = words[11];
    const std::string& stance = words[12];
    const std::string& ground = words[13];

    if ((speed != "run" && speed != "walk") || (lean != "none" && lean != "left" && lean != "right")
        || (stance != "stand" && stance != "crouch" && stance != "prone") || (ground != "ground" && ground != "air")) {
        return false;
    }

    sample.run      = speed == "run";
    sample.lean     = lean == "left" ? -1 : lean == "right" ? 1 : 0;
    sample.stance   = stance == "crouch" ? BotSequenceStance::Crouch
                    : stance == "prone"  ? BotSequenceStance::Prone
                                         : BotSequenceStance::Stand;
    sample.onGround = ground == "ground";
    return true;
}

static bool IsPlausibleStep(const BotSequenceSample& from, const BotSequenceSample& to)
{
    const float maxDist = BOT_SEQ_TELEPORT_MARGIN + BOT_SEQ_MAX_SPEED * (to.time - from.time) / 1000.0f;

    return (to.origin - from.origin).lengthSquared() <= Square(maxDist);
}

static bool ParseSequence(const std::string& text, BotSequence& sequence, str& error)
{
    int    version    = 0;
    int    duration   = -1;
    int    numSamples = -1;
    int    lineNum    = 0;
    size_t pos        = 0;
    bool   ended      = false;

    while (pos < text.size()) {
        const size_t lineEnd = Q_min(text.find('\n', pos), text.size());
        std::string  line    = text.substr(pos, lineEnd - pos);

        pos = lineEnd + 1;
        lineNum++;

        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        const std::vector<std::string> words = SplitWords(line);
        if (words.empty() || !words[0].compare(0, 2, "//")) {
            continue;
        }

        const std::string& key = words[0];
        bool               ok  = !ended;

        if (!ok) {
            // Nothing may follow the end mark
        } else if (!version) {
            ok = key == "version" && words.size() == 2 && ParseInt(words[1], 1, BOT_SEQ_FILE_VERSION, version);
        } else if (key == "sample") {
            BotSequenceSample sample;

            ok = sequence.samples.size() < BOT_SEQ_MAX_SAMPLES && ParseSample(words, sample);
            if (ok && sequence.samples.empty()) {
                ok = sample.time == 0;
            } else if (ok) {
                const BotSequenceSample& previous = sequence.samples.back();

                ok = sample.time > previous.time && sample.time <= previous.time + BOT_SEQ_MAX_GAP_MS
                  && IsPlausibleStep(previous, sample);
            }
            if (ok) {
                sequence.samples.push_back(sample);
            }
        } else if (key == "mark") {
            // Marks follow the samples and name one by its time
            int time = 0;

            ok = version >= 2 && words.size() == 3 && (words[2] == "fire" || words[2] == "hurt")
              && ParseInt(words[1], 0, BOT_SEQ_MAX_MS + BOT_SEQ_MAX_GAP_MS, time);
            if (ok) {
                const auto it = std::lower_bound(
                    sequence.samples.begin(),
                    sequence.samples.end(),
                    time,
                    [](const BotSequenceSample& s, int t) { return s.time < t; }
                );

                ok = it != sequence.samples.end() && it->time == time;
                if (ok) {
                    it->marks |= words[2] == "fire" ? BOT_SEQ_MARK_FIRE : BOT_SEQ_MARK_HURT;
                }
            }
        } else if (key == "end") {
            ok = ended = words.size() == 1;
        } else if (key == "map" && words.size() == 2) {
            sequence.map = words[1].c_str();
        } else if (key == "team" && words.size() == 2) {
            sequence.team = words[1].c_str();
        } else if (key == "weapon") {
            // The rest of the line, as the name may hold spaces
            sequence.weapon = words.size() > 1 ? line.c_str() + line.find(words[1], line.find(key) + key.size()) : "";
        } else if (key == "interval") {
            ok = words.size() == 2 && ParseInt(words[1], 1, BOT_SEQ_MAX_GAP_MS, sequence.interval);
        } else if (key == "duration") {
            ok = words.size() == 2 && ParseInt(words[1], 0, BOT_SEQ_MAX_MS + BOT_SEQ_MAX_GAP_MS, duration);
        } else if (key == "samples") {
            ok = words.size() == 2 && ParseInt(words[1], 2, BOT_SEQ_MAX_SAMPLES, numSamples);
        } else {
            ok = false;
        }

        if (!ok) {
            error = va("line %d is not valid", lineNum);
            return false;
        }
    }

    if (!ended) {
        error = "truncated, the end mark is missing";
        return false;
    }

    if (numSamples != (int)sequence.samples.size() || duration != sequence.Duration()) {
        error = "the samples do not match the header";
        return false;
    }

    return true;
}

static std::string WriteSequence(const BotSequence& sequence)
{
    char        line[256];
    std::string text = "// OpenMoHAA recorded bot sequence\n";

    const auto append = [&]<typename... Args>(const char *fmt, Args... args)
    {
        Com_sprintf(line, sizeof(line), fmt, args...);
        text += line;
    };

    const bool marked = std::any_of(
        sequence.samples.begin(), sequence.samples.end(), [](const BotSequenceSample& s) { return s.marks != 0; }
    );

    append("version %d\n", marked ? BOT_SEQ_FILE_VERSION : 1);
    append("map %s\n", sequence.map.c_str());
    append("interval %d\n", sequence.interval);
    append("team %s\n", sequence.team.c_str());
    append("weapon %s\n", sequence.weapon.c_str());
    append("duration %d\n", sequence.Duration());
    append("samples %d\n", (int)sequence.samples.size());
    text += "// sample ms x y z pitch yaw forward right up run|walk lean stance ground|air\n";

    for (const BotSequenceSample& sample : sequence.samples) {
        append(
            "sample %d %.2f %.2f %.2f %.2f %.2f %d %d %d %s %s %s %s\n",
            sample.time,
            sample.origin.x,
            sample.origin.y,
            sample.origin.z,
            sample.pitch,
            sample.yaw,
            sample.forwardmove,
            sample.rightmove,
            sample.upmove,
            sample.run ? "run" : "walk",
            GetLeanName(sample.lean),
            GetStanceName(sample.stance),
            sample.onGround ? "ground" : "air"
        );
    }

    for (const BotSequenceSample& sample : sequence.samples) {
        if (sample.marks & BOT_SEQ_MARK_FIRE) {
            append("mark %d fire\n", sample.time);
        }
        if (sample.marks & BOT_SEQ_MARK_HURT) {
            append("mark %d hurt\n", sample.time);
        }
    }

    text += "end\n";
    return text;
}

std::vector<str> BotSequenceManager::ListSequences() const
{
    std::vector<str> names;
    int              numFiles = 0;
    char           **files    = gi.FS_ListFiles(GetSequenceDirectory(), ".seq", qfalse, &numFiles);

    if (!files) {
        return names;
    }

    for (int i = 0; i < numFiles; i++) {
        char name[MAX_QPATH];

        COM_StripExtension(files[i], name, sizeof(name));
        if (IsValidSequenceName(name)) {
            names.push_back(name);
        }
    }
    gi.FS_FreeFileList(files);

    std::sort(names.begin(), names.end(), [](const str& a, const str& b) { return str::icmp(a, b) < 0; });
    return names;
}

// Names that only differ in case are the same file on some systems
bool BotSequenceManager::FindSequenceFile(const char *name, str& foundName) const
{
    for (const str& existing : ListSequences()) {
        if (!str::icmp(existing, name)) {
            foundName = existing;
            return true;
        }
    }

    return false;
}

str BotSequenceManager::GetAutoName(const char *prefix) const
{
    const std::vector<str> existing = ListSequences();

    for (int i = 1; i <= BOT_SEQ_AUTO_NAMES; i++) {
        const str  name   = va("%s%03d", prefix, i);
        const auto isName = [&name](const str& other)
        {
            return !str::icmp(other, name);
        };

        if (std::none_of(existing.begin(), existing.end(), isName)
            && std::none_of(
                m_recordings.begin(),
                m_recordings.end(),
                [&isName](const Recording& recording) { return isName(recording.sequence.name); }
            )) {
            return name;
        }
    }

    return "";
}

bool BotSequenceManager::SaveSequence(const BotSequence& sequence, str& path) const
{
    const std::string text = WriteSequence(sequence);

    path = GetSequenceDirectory() + "/" + sequence.name + ".seq";
    if (path.length() >= MAX_QPATH) {
        return false;
    }

    return gi.FS_WriteFile(path, text.c_str(), text.size()) == (int)text.size();
}

int BotSequenceManager::GetRevision() const
{
    return m_revision;
}

bool BotSequenceManager::IsGeneratedName(const char *name)
{
    return !Q_stricmpn(name, BOT_SEQ_GENERATED_PREFIX, strlen(BOT_SEQ_GENERATED_PREFIX))
        || !Q_stricmpn(name, BOT_SEQ_SYNTH_PREFIX, strlen(BOT_SEQ_SYNTH_PREFIX));
}

// Read and check a take file, whatever map it was recorded on
static bool ReadSequenceFile(const str& path, BotSequence& sequence, str& error)
{
    const long length = gi.FS_ReadFile(path, NULL, qtrue);

    if (length <= 0 || length > BOT_SEQ_MAX_FILE) {
        error = va("%s cannot be read, or is empty or too large", path.c_str());
        return false;
    }

    char *buffer = NULL;
    if (gi.FS_ReadFile(path, (void **)&buffer, qtrue) != length || !buffer) {
        if (buffer) {
            gi.FS_FreeFile(buffer);
        }
        error = va("%s cannot be read", path.c_str());
        return false;
    }

    const std::string text(buffer, length);
    gi.FS_FreeFile(buffer);

    str parseError;
    if (!ParseSequence(text, sequence, parseError)) {
        error = va("%s is not usable: %s", path.c_str(), parseError.c_str());
        return false;
    }

    return true;
}

std::shared_ptr<const BotSequence> BotSequenceManager::LoadSequence(const char *name, str& error) const
{
    auto sequence = std::make_shared<BotSequence>();

    if (!IsValidSequenceName(name)) {
        error = va("names can only have up to %d of these characters: A-Z a-z 0-9 _ -", (int)BOT_SEQ_NAME_MAX);
        return nullptr;
    }

    if (!FindSequenceFile(name, sequence->name)) {
        error = va("no take named '%s' on %s", name, GetSequenceMap().c_str());
        return nullptr;
    }

    const str path = GetSequenceDirectory() + "/" + sequence->name + ".seq";
    if (!ReadSequenceFile(path, *sequence, error)) {
        return nullptr;
    }

    if (Q_stricmp(sequence->map, GetSequenceMap())) {
        error = va("%s was recorded on another map", path.c_str());
        return nullptr;
    }

    sequence->Prepare();
    return sequence;
}

std::shared_ptr<const BotSequence> BotSequenceManager::LoadSequenceFile(const char *path, str& error) const
{
    auto sequence = std::make_shared<BotSequence>();

    if (!ReadSequenceFile(path, *sequence, error)) {
        return nullptr;
    }

    sequence->Prepare();
    return sequence;
}

//
// BotSequenceManager
//

// Find a client from its number or its name
static Player *FindPlayer(const char *text)
{
    const bool isNumber = *text && std::all_of(text, text + strlen(text), [](unsigned char c) { return isdigit(c); });

    for (int i = 0; i < game.maxclients; i++) {
        gentity_t *ent = &g_entities[i];

        if (!ent->inuse || !ent->client || !ent->entity || !ent->entity->IsSubclassOfPlayer()) {
            continue;
        }

        if ((isNumber && atoi(text) == i) || !Q_stricmp(ent->client->pers.netname, text)) {
            return static_cast<Player *>(ent->entity);
        }
    }

    return nullptr;
}

static const char *GetRecordObstacle(Player *player)
{
    if (player->IsDead()) {
        return "the player is dead";
    }
    if (player->IsSpectator() || player->GetTeam() == TEAM_NONE || player->GetTeam() == TEAM_SPECTATOR) {
        return "the player is not in the game";
    }
    if (player->GetLadder()) {
        return "ladders cannot be recorded";
    }
    if (player->GetVehicle() || player->GetTurret()) {
        return "vehicles and turrets cannot be recorded";
    }
    if (player->getMoveType() == MOVETYPE_NOCLIP) {
        return "noclip cannot be recorded";
    }
    return nullptr;
}

void BotSequenceManager::Cleanup()
{
    while (!m_recordings.empty()) {
        CancelRecording(0, "the map is ending");
    }

    m_autoTakes.clear();
    m_autoLoaded = false;
    StopSynthesis();
}

void BotSequenceManager::NoticeUsercmd(const Player *player, const usercmd_t& cmd)
{
    const int index = FindRecording(player);

    if (index < 0) {
        return;
    }

    Recording& recording = m_recordings[index];
    recording.tappedJump |= cmd.upmove > 0;
    recording.tappedDuck |= cmd.upmove < 0;
    if (GetLean(cmd.buttons)) {
        recording.tappedLean = GetLean(cmd.buttons);
    }
    recording.tappedFire |= (cmd.buttons & (BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT)) != 0;
}

void BotSequenceManager::Frame()
{
    for (int i = (int)m_recordings.size() - 1; i >= 0; i--) {
        const char *cancelReason = nullptr;

        if (!AddSample(m_recordings[i], cancelReason)) {
            if (m_recordings[i].automatic) {
                // A death or a team change ends the take, what came before is kept
                FinishAutoRecording(i);
            } else {
                CancelRecording(i, cancelReason);
            }
        } else if (m_recordings[i].automatic && m_recordings[i].sequence.Duration() >= BOT_SEQ_AUTO_MAX_MS) {
            FinishAutoRecording(i);
        } else if (m_recordings[i].sequence.Duration() >= BOT_SEQ_MAX_MS
                   || m_recordings[i].sequence.samples.size() >= BOT_SEQ_MAX_SAMPLES) {
            FinishRecording(i, "time limit reached, ");
        }
    }

    StartAutoRecordings();
    AdvanceSynthesis();
}

bool BotSequenceManager::AddSample(Recording& recording, const char *& cancelReason)
{
    Player *player = recording.player;

    if (!player) {
        cancelReason = "the player left";
        return false;
    }

    cancelReason = GetRecordObstacle(player);
    if (cancelReason) {
        return false;
    }

    if (player->GetTeam() != recording.team) {
        cancelReason = "the player changed team";
        return false;
    }

    // The position belongs to the time of the last command, which is not the server time for a remote player
    std::vector<BotSequenceSample>& samples     = recording.sequence.samples;
    const int                       commandTime = player->client->ps.commandTime;

    if (samples.empty()) {
        if (!IsOnGround(player)) {
            // A bot has to walk to the first position
            return true;
        }
        recording.startTime = commandTime;
    } else {
        const int gap = commandTime - recording.startTime - samples.back().time;

        if (gap <= 0) {
            // No command since the last sample
            return true;
        }
        if (gap > BOT_SEQ_MAX_GAP_MS) {
            // The connection was interrupted. The player did not move meanwhile, so leave that time out.
            recording.startTime += gap - BOT_SEQ_MAX_GAP_MS;
        }
    }

    const usercmd_t&  cmd    = player->GetLastUsercmd();
    const Vector      angles = player->GetViewAngles();
    BotSequenceSample sample;

    sample.time   = commandTime - recording.startTime;
    sample.origin = player->origin;
    sample.pitch  = Q_clamp_float(AngleNormalize180(angles[PITCH]), -90.0f, 90.0f);
    sample.yaw    = AngleNormalize180(angles[YAW]);
    if (!(cmd.buttons & BUTTON_TALK)) {
        // Otherwise a menu is open and Pmove ignores these keys
        sample.forwardmove = Q_clamp_int(cmd.forwardmove, -127, 127);
        sample.rightmove   = Q_clamp_int(cmd.rightmove, -127, 127);
    }
    sample.upmove   = Q_clamp_int(cmd.upmove, -127, 127);
    sample.run      = (cmd.buttons & BUTTON_RUN) != 0;
    sample.lean     = GetLean(cmd.buttons);
    sample.onGround = IsOnGround(player);
    if (player->maxs.z <= PRONE_MAXS_Z) {
        sample.stance = BotSequenceStance::Prone;
    } else if (IsCrouched(player)) {
        sample.stance = BotSequenceStance::Crouch;
    }

    // Keys pressed and released since the last sample
    if (recording.tappedJump) {
        sample.upmove = 127;
    } else if (recording.tappedDuck) {
        sample.upmove = -127;
    }
    if (!sample.lean) {
        sample.lean = recording.tappedLean;
    }
    recording.tappedJump = false;
    recording.tappedDuck = false;
    recording.tappedLean = 0;

    if (recording.tappedFire) {
        sample.marks |= BOT_SEQ_MARK_FIRE;
    }
    if (player->health < recording.lastHealth) {
        sample.marks |= BOT_SEQ_MARK_HURT;
    }
    recording.tappedFire = false;
    recording.lastHealth = player->health;

    if (!samples.empty() && !IsPlausibleStep(samples.back(), sample)) {
        cancelReason = "the player was teleported";
        return false;
    }

    samples.push_back(sample);
    return true;
}

// Shorten the idle time at both ends. Anything the player did counts, looking around included.
void BotSequenceManager::TrimIdle(BotSequence& sequence)
{
    std::vector<BotSequenceSample>& samples = sequence.samples;

    const auto hasKeys = [](const BotSequenceSample& sample)
    {
        return sample.forwardmove || sample.rightmove || sample.upmove || sample.lean;
    };
    const auto differs = [](const BotSequenceSample& a, const BotSequenceSample& b)
    {
        return (a.origin - b.origin).lengthSquared() > Square(BOT_SEQ_IDLE_DIST)
            || fabs(AngleSubtract(a.yaw, b.yaw)) > BOT_SEQ_IDLE_ANGLE
            || fabs(AngleSubtract(a.pitch, b.pitch)) > BOT_SEQ_IDLE_ANGLE || a.stance != b.stance;
    };

    size_t first = 0;
    while (first < samples.size() && !hasKeys(samples[first]) && !differs(samples[first], samples.front())) {
        first++;
    }

    if (first == samples.size()) {
        // Standing still all the time was the point of this take
        return;
    }

    size_t last = samples.size() - 1;
    while (last > first && !hasKeys(samples[last]) && !differs(samples[last], samples.back())) {
        last--;
    }

    const int startTime = samples[first].time - BOT_SEQ_IDLE_KEEP_MS;
    const int endTime   = samples[last].time + BOT_SEQ_IDLE_KEEP_MS;

    samples.erase(
        std::remove_if(
            samples.begin(),
            samples.end(),
            [=](const BotSequenceSample& sample) { return sample.time < startTime || sample.time > endTime; }
        ),
        samples.end()
    );

    const int offset = samples.front().time;
    for (BotSequenceSample& sample : samples) {
        sample.time -= offset;
    }
}

int BotSequenceManager::FindRecording(const Player *player) const
{
    for (size_t i = 0; i < m_recordings.size(); i++) {
        const Player *recorded = m_recordings[i].player;

        if (recorded == player) {
            return i;
        }
    }

    return -1;
}

void BotSequenceManager::CancelRecording(int index, const char *reason)
{
    const Recording recording = std::move(m_recordings[index]);

    m_recordings.erase(m_recordings.begin() + index);
    recording.caller.Print(
        "recording '%s' of %s cancelled: %s", recording.sequence.name.c_str(), recording.playerName.c_str(), reason
    );
}

void BotSequenceManager::FinishRecording(int index, const char *note)
{
    Recording    recording = std::move(m_recordings[index]);
    BotSequence& sequence  = recording.sequence;
    str          existing;
    str          path;

    m_recordings.erase(m_recordings.begin() + index);

    if (sequence.Duration() < BOT_SEQ_MIN_MS) {
        recording.caller.Print("recording '%s' was too short, nothing saved", sequence.name.c_str());
        return;
    }

    TrimIdle(sequence);

    if (FindSequenceFile(sequence.name, existing)) {
        // The file appeared while recording
        sequence.name = GetAutoName();
    }

    if (!sequence.name.length() || !SaveSequence(sequence, path)) {
        recording.caller.Print("%srecording could not be saved to %s", note, path.c_str());
        return;
    }

    m_lastName = sequence.name;
    m_lastMap  = sequence.map;
    m_revision++;
    recording.caller.Print(
        "%ssaved '%s': %.1f s, %d samples (%s)",
        note,
        sequence.name.c_str(),
        sequence.Duration() / 1000.0f,
        (int)sequence.samples.size(),
        path.c_str()
    );
}

void BotSequenceManager::ProcessCommand(gentity_t *ent)
{
    const BotSequenceCaller caller(ent);
    const char             *command = gi.Argv(1);

    if (ent && !sv_cheats->integer) {
        caller.Print("this command needs cheats to be enabled on the server");
        return;
    }

    if (!Q_stricmp(command, "record")) {
        CommandRecord(caller);
    } else if (!Q_stricmp(command, "cancel")) {
        CommandCancel(caller);
    } else if (!Q_stricmp(command, "list")) {
        CommandList(caller);
    } else if (!Q_stricmp(command, "play")) {
        CommandPlay(caller);
    } else if (!Q_stricmp(command, "stop")) {
        CommandStop(caller);
    } else if (!Q_stricmp(command, "patrol")) {
        CommandPatrol(caller);
    } else if (!Q_stricmp(command, "lookclips")) {
        CommandLookClips(caller);
    } else if (!Q_stricmp(command, "generate")) {
        CommandGenerate(caller);
    } else if (!Q_stricmp(command, "synthesize")) {
        CommandSynthesize(caller);
    } else {
        caller.Print(
            "usage:\n"
            "  botseq record [name] [player]: start recording, or stop and save\n"
            "  botseq cancel [player]\n"
            "  botseq list\n"
            "  botseq play <name|last> [bot] [live]\n"
            "  botseq stop [bot]\n"
            "  botseq patrol: takes that bots play on their own, and how they fared\n"
            "  botseq lookclips [reset]: look-around clips cut from the takes, compared with how bots look around\n"
            "  botseq generate [count] [seed]: splice the takes of this map into new ones, saved as gen_NNN\n"
            "  botseq synthesize [count] [seed] | stop: takes on the routes bots walk, moving like the recorded\n"
            "    players of every map, saved as syn_NNN"
        );
    }
}

// The player to record: the named one, the caller, the one being recorded or the only human
Player *BotSequenceManager::FindRecordTarget(const BotSequenceCaller& caller, int argnum, bool allowRunning) const
{
    if (gi.Argc() > argnum) {
        Player *player = FindPlayer(gi.Argv(argnum));
        if (!player) {
            caller.Print("no player named '%s'", gi.Argv(argnum));
        }
        return player;
    }

    if (caller.GetPlayer()) {
        return caller.GetPlayer();
    }

    if (allowRunning && m_recordings.size() == 1) {
        return m_recordings.front().player;
    }

    Player *human = nullptr;
    for (int i = 0; i < game.maxclients; i++) {
        gentity_t *ent = &g_entities[i];

        if (!G_IsPlayer(ent)) {
            continue;
        }
        if (human) {
            human = nullptr;
            break;
        }
        human = static_cast<Player *>(ent->entity);
    }

    if (!human) {
        caller.Print("which player? Give a name or a client number at the end of the command");
    }
    return human;
}

void BotSequenceManager::CommandRecord(const BotSequenceCaller& caller)
{
    Player *player = FindRecordTarget(caller, 3, true);
    if (!player) {
        return;
    }

    const int running = FindRecording(player);
    if (running >= 0) {
        FinishRecording(running, "");
        return;
    }

    const char *obstacle = GetRecordObstacle(player);
    if (obstacle) {
        caller.Print("cannot record: %s", obstacle);
        return;
    }

    str name = gi.Argv(2);
    str existing;

    if (!name.length()) {
        name = GetAutoName();
        if (!name.length()) {
            caller.Print("cannot record: no automatic name left, give a name");
            return;
        }
    } else if (!IsValidSequenceName(name) || !name.icmp("last")) {
        caller.Print(
            "this name cannot be used, take up to %d of these characters: A-Z a-z 0-9 _ -", (int)BOT_SEQ_NAME_MAX
        );
        return;
    } else if (IsGeneratedName(name) || !Q_stricmpn(name, BOT_SEQ_AUTO_PREFIX, strlen(BOT_SEQ_AUTO_PREFIX))) {
        // Takes with these prefixes are made, or replaced, on their own
        caller.Print(
            "names starting with '%s', '%s' or '%s' are kept for the takes made on their own",
            BOT_SEQ_GENERATED_PREFIX,
            BOT_SEQ_SYNTH_PREFIX,
            BOT_SEQ_AUTO_PREFIX
        );
        return;
    } else if (FindSequenceFile(name, existing)
               || std::any_of(
                   m_recordings.begin(),
                   m_recordings.end(),
                   [&name](const Recording& recording) { return !recording.sequence.name.icmp(name); }
               )) {
        caller.Print("'%s' already exists, use another name or delete the file first", name.c_str());
        return;
    }

    StartRecording(player, name, caller, false);

    caller.Print(
        "recording '%s' of %s, %d s at most. Use botseq record again to stop and save",
        name.c_str(),
        player->client->pers.netname,
        BOT_SEQ_MAX_MS / 1000
    );
}

void BotSequenceManager::CommandCancel(const BotSequenceCaller& caller)
{
    Player *player = FindRecordTarget(caller, 2, true);
    if (!player) {
        return;
    }

    const int index = FindRecording(player);
    if (index < 0) {
        caller.Print("%s is not being recorded", player->client->pers.netname);
        return;
    }

    CancelRecording(index, "on request");
}

void BotSequenceManager::CommandList(const BotSequenceCaller& caller) const
{
    // Keep each message well below the size of a server command
    static constexpr int MAX_MESSAGE = 700;

    const std::vector<str> names = ListSequences();
    str                    text  = va("%d take(s) on %s", (int)names.size(), GetSequenceMap().c_str());

    for (const str& name : names) {
        str                                      error;
        const std::shared_ptr<const BotSequence> sequence = LoadSequence(name, error);

        if (sequence) {
            text +=
                va("\n  %s: %.1f s, %s, %s",
                   name.c_str(),
                   sequence->Duration() / 1000.0f,
                   sequence->team.c_str(),
                   sequence->weapon.c_str());
        } else {
            text += va("\n  %s: not usable", name.c_str());
        }

        if (text.length() > MAX_MESSAGE) {
            caller.Print("%s", text.c_str());
            text = "more takes";
        }
    }

    if (text.icmp("more takes")) {
        caller.Print("%s", text.c_str());
    }
}

void BotSequenceManager::CommandPlay(const BotSequenceCaller& caller)
{
    const char *name    = gi.Argv(2);
    const char *botName = nullptr;
    bool        live    = false;

    if (!*name) {
        caller.Print("usage: botseq play <name|last> [bot] [live]");
        return;
    }

    for (int i = 3; i < gi.Argc(); i++) {
        if (!Q_stricmp(gi.Argv(i), "live")) {
            live = true;
        } else {
            botName = gi.Argv(i);
        }
    }

    // gi.Argv may reuse its buffers
    str       sequenceName = name;
    const str wantedBot    = botName ? botName : "";

    if (!sequenceName.icmp("last")) {
        if (!m_lastName.length() || m_lastMap.icmp(GetSequenceMap())) {
            caller.Print("nothing was recorded on this map since the server started, use botseq list");
            return;
        }
        sequenceName = m_lastName;
    }

    str                                error;
    std::shared_ptr<const BotSequence> sequence = LoadSequence(sequenceName, error);
    if (!sequence) {
        caller.Print("cannot play: %s", error.c_str());
        return;
    }

    BotController *controller = nullptr;
    if (botName) {
        Player *player = FindPlayer(wantedBot);

        controller = player ? botManager.getControllerManager().findController(player) : nullptr;
        if (!controller) {
            caller.Print("cannot play: no bot named '%s'", wantedBot.c_str());
            return;
        }
    } else {
        const Vector from = caller.GetPlayer() ? caller.GetPlayer()->origin : sequence->samples.front().origin;
        const Container<BotController *>& controllers = botManager.getControllerManager().getControllers();
        float                             bestDistSq  = 0.0f;

        for (int i = 1; i <= controllers.NumObjects(); i++) {
            Player *bot = controllers.ObjectAt(i)->getControlledEntity();
            if (!bot || GetRecordObstacle(bot)) {
                continue;
            }

            const float distSq = (bot->origin - from).lengthSquared();
            if (!controller || distSq < bestDistSq) {
                controller = controllers.ObjectAt(i);
                bestDistSq = distSq;
            }
        }

        if (!controller) {
            caller.Print("cannot play: no living bot");
            return;
        }
    }

    if (!controller->PlaySequence(sequence, live, caller, error)) {
        caller.Print("cannot play: %s", error.c_str());
    }
}

void BotSequenceManager::CommandStop(const BotSequenceCaller& caller) const
{
    const Container<BotController *>& controllers = botManager.getControllerManager().getControllers();
    const Player                     *wanted      = nullptr;
    int                               numStopped  = 0;

    if (gi.Argc() > 2) {
        wanted = FindPlayer(gi.Argv(2));
        if (!wanted) {
            caller.Print("no bot named '%s'", gi.Argv(2));
            return;
        }
    }

    for (int i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);

        if ((!wanted || controller->getControlledEntity() == wanted) && controller->IsPlayingSequence()) {
            controller->StopSequence("stopped on request");
            numStopped++;
        }
    }

    if (!numStopped) {
        caller.Print("no bot is playing a sequence");
    }
}

void BotSequenceManager::CommandPatrol(const BotSequenceCaller& caller) const
{
    botManager.GetPatrolTakes().PrintStatus(caller);
}

void BotSequenceManager::CommandLookClips(const BotSequenceCaller& caller) const
{
    BotLookClips& lookClips = botManager.GetLookClips();

    if (gi.Argc() > 2 && !Q_stricmp(gi.Argv(2), "reset")) {
        lookClips.ResetBotStats();
        caller.Print("bot look-around measures cleared");
        return;
    }

    lookClips.PrintReport(caller);
}

void BotSequenceManager::CommandGenerate(const BotSequenceCaller& caller)
{
    const int count = gi.Argc() > 2 ? atoi(gi.Argv(2)) : BOT_SEQ_GENERATE_DEFAULT;
    const int seed  = gi.Argc() > 3 ? atoi(gi.Argv(3)) : (int)(level.svsTime ^ rand());

    if (count < 1 || count > BOT_SEQ_GENERATE_MAX) {
        caller.Print("usage: botseq generate [count 1-%d] [seed]", BOT_SEQ_GENERATE_MAX);
        return;
    }

    // Generated takes are only kept apart from, so that splices are always made of recorded moves
    std::vector<std::shared_ptr<const BotSequence>> sources;
    std::vector<std::shared_ptr<const BotSequence>> generated;

    for (const str& name : ListSequences()) {
        str        error;
        const auto take = LoadSequence(name, error);

        if (!take) {
            caller.Print("'%s' is left out: %s", name.c_str(), error.c_str());
            continue;
        }

        if (IsGeneratedName(name)) {
            generated.push_back(take);
        } else {
            for (const auto& piece : BotSequenceForReplay(take)) {
                sources.push_back(piece);
            }
        }
    }

    if (sources.size() < 2) {
        caller.Print("at least 2 recorded takes of this map are needed, there are %d", (int)sources.size());
        return;
    }

    BotTakeGenerator generator(sources, generated, (unsigned int)seed);
    caller.Print(
        "splicing %d recorded takes (%d places to switch), seed %d",
        (int)sources.size(),
        (int)generator.CountLinks(),
        seed
    );

    int made = 0;
    for (; made < count; made++) {
        BotSequence take;
        str         description;
        str         path;

        if (!generator.Generate(take, BOT_SEQ_MAX_SAMPLES, BOT_SEQ_MAX_MS, description)) {
            break;
        }

        take.name = GetAutoName(BOT_SEQ_GENERATED_PREFIX);
        if (!take.name.length() || !SaveSequence(take, path)) {
            caller.Print("could not save a generated take");
            break;
        }

        m_revision++;
        caller.Print("saved '%s': %.1f s, from %s", take.name.c_str(), take.Duration() / 1000.0f, description.c_str());
    }

    if (made < count) {
        caller.Print(
            "made %d of %d: the takes do not cross enough for more, record some that cross the others", made, count
        );
    }
}

// How far the view goes, for the synthesized takes
static float ViewDistance(const Vector& eyes, float yaw)
{
    static constexpr float maxDist = 1024.0f;
    Vector                 forward;

    AngleVectors(Vector(0, yaw, 0), forward, NULL, NULL);
    const trace_t trace =
        G_Trace(eyes, vec_zero, vec_zero, eyes + forward * maxDist, NULL, MASK_SOLID, false, "BotSequence::ViewDistance");

    return trace.startsolid ? 0.0f : trace.fraction * maxDist;
}

void BotSequenceManager::CommandSynthesize(const BotSequenceCaller& caller)
{
    if (gi.Argc() > 2 && !Q_stricmp(gi.Argv(2), "stop")) {
        if (!m_synthLeft) {
            caller.Print("no takes are being synthesized");
            return;
        }
        StopSynthesis();
        caller.Print("synthesis stopped");
        return;
    }

    const int count = gi.Argc() > 2 ? atoi(gi.Argv(2)) : BOT_SEQ_GENERATE_DEFAULT;
    const int seed  = gi.Argc() > 3 ? atoi(gi.Argv(3)) : (int)(level.svsTime ^ rand());

    if (count < 1 || count > BOT_SEQ_GENERATE_MAX) {
        caller.Print("usage: botseq synthesize [count 1-%d] [seed] | stop", BOT_SEQ_GENERATE_MAX);
        return;
    }

    // The style comes from the recorded takes of every map
    std::vector<str>                                paths;
    std::vector<std::shared_ptr<const BotSequence>> takes;

    BotLookClips::ListTakeFiles("bots/sequences", 0, paths);
    for (const str& path : paths) {
        str        error;
        const auto take = LoadSequenceFile(path, error);

        if (take) {
            const auto pieces = BotSequenceForReplay(take);
            takes.insert(takes.end(), pieces.begin(), pieces.end());
        }
    }

    auto style = std::make_shared<BotTakeStyle>();
    style->Build(takes);
    if (!style->NumPieces()) {
        caller.Print("no recorded take to learn from: record a few takes, on any map");
        return;
    }

    // How much the recorded takes of this map look at walls, to compare
    int   mapTakes = 0;
    float blocked  = 0.0f;
    for (const str& name : ListSequences()) {
        str        error;
        const auto take = IsGeneratedName(name) ? nullptr : LoadSequence(name, error);

        if (take) {
            blocked += BotTakeStyle::BlockedShare(*take, ViewDistance);
            mapTakes++;
        }
    }
    if (mapTakes) {
        caller.Print(
            "the %d recorded takes of this map look at a wall %.0f%% of the time", mapTakes, blocked * 100.0f / mapTakes
        );
    }

    StopSynthesis();
    m_style       = style;
    m_synthCaller = caller;
    m_synthRandom.seed((unsigned int)seed);
    m_synthLeft = count;

    caller.Print(
        "%d takes to synthesize, moving like %d recorded takes (%d pieces), seed %d. The routes are walked by "
        "the bots on patrol: add bots if there are none, each take comes when a route ends",
        count,
        (int)takes.size(),
        (int)style->NumPieces(),
        seed
    );
}

void BotSequenceManager::StopSynthesis()
{
    m_routes.clear();
    m_style.reset();
    m_synthLeft = 0;
}

void BotSequenceManager::AdvanceSynthesis()
{
    if (m_synthLeft <= 0) {
        return;
    }

    BotControllerManager&             controllerManager = botManager.getControllerManager();
    const Container<BotController *>& controllers       = controllerManager.getControllers();

    // A route per bot walking on its own
    for (int i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        Player        *bot        = controller->getControlledEntity();

        if (!bot || GetRecordObstacle(bot) || !IsOnGround(bot) || !controller->IsWalkingOnPatrol()) {
            continue;
        }

        const bool busy =
            std::any_of(m_routes.begin(), m_routes.end(), [bot](const Route& route) { return route.bot == bot; });
        if (busy) {
            continue;
        }

        Weapon *weapon = bot->GetActiveWeapon(WEAPON_MAIN);
        Route   route;

        route.bot       = bot;
        route.team      = bot->GetTeam() == TEAM_AXIS ? "axis" : bot->GetTeam() == TEAM_ALLIES ? "allies" : "ffa";
        route.weapon    = weapon ? weapon->getName() : str("none");
        route.startTime = level.inttime;
        route.points.push_back(bot->origin);
        m_routes.push_back(std::move(route));
    }

    for (int i = (int)m_routes.size() - 1; i >= 0 && m_synthLeft > 0; i--) {
        Route&         route      = m_routes[i];
        Player        *bot        = route.bot;
        BotController *controller = bot ? controllerManager.findController(bot) : nullptr;

        // The route ends where the bot stops walking on its own: dead, fighting, in the air...
        const bool walking =
            controller && !GetRecordObstacle(bot) && IsOnGround(bot) && controller->IsWalkingOnPatrol();

        if (walking) {
            const Vector delta = bot->origin - route.points.back();

            if (delta.lengthXY() >= BOT_SEQ_ROUTE_STEP || fabs(delta.z) >= BOT_SEQ_ROUTE_STEP) {
                if (delta.lengthXY() > BOT_SEQ_TELEPORT_MARGIN) {
                    // Respawned or teleported
                    m_routes.erase(m_routes.begin() + i);
                    continue;
                }
                route.points.push_back(bot->origin);
            }

            if (level.inttime - route.startTime < BOT_SEQ_ROUTE_MS) {
                continue;
            }
        }

        const Route done = std::move(route);
        m_routes.erase(m_routes.begin() + i);
        FinishRoute(done);
    }
}

void BotSequenceManager::FinishRoute(const Route& route)
{
    float length = 0.0f;
    for (size_t i = 1; i < route.points.size(); i++) {
        length += (route.points[i] - route.points[i - 1]).lengthXY();
    }

    if (length < BOT_SEQ_ROUTE_MIN || !m_style) {
        return;
    }

    BotSequence take;
    str         path;

    if (!m_style->Synthesize(route.points, m_synthRandom, ViewDistance, take)
        || take.samples.size() > BOT_SEQ_MAX_SAMPLES) {
        return;
    }

    take.name     = GetAutoName(BOT_SEQ_SYNTH_PREFIX);
    take.map      = GetSequenceMap();
    take.team     = route.team;
    take.weapon   = route.weapon;
    take.interval = Q_max(1, level.intframetime);

    if (!take.name.length() || !SaveSequence(take, path)) {
        m_synthCaller.Print("could not save a synthesized take");
        StopSynthesis();
        return;
    }

    m_revision++;
    m_synthLeft--;
    m_synthCaller.Print(
        "saved '%s': %.1f s on a route of %.0f units, view on a wall %.0f%% of the time, %d left",
        take.name.c_str(),
        take.Duration() / 1000.0f,
        length,
        BotTakeStyle::BlockedShare(take, ViewDistance) * 100.0f,
        m_synthLeft
    );

    if (!m_synthLeft) {
        StopSynthesis();
        m_synthCaller.Print("synthesis done");
    }
}

void BotSequenceManager::StartRecording(
    Player *player, const str& name, const BotSequenceCaller& caller, bool automatic
)
{
    Recording recording;
    Weapon   *weapon = player->GetActiveWeapon(WEAPON_MAIN);

    recording.player            = player;
    recording.playerName        = player->client->pers.netname;
    recording.caller            = caller;
    recording.team              = player->GetTeam();
    recording.automatic         = automatic;
    recording.lastHealth        = player->health;
    recording.sequence.name     = name;
    recording.sequence.map      = GetSequenceMap();
    recording.sequence.team     = player->GetTeam() == TEAM_AXIS   ? "axis"
                                : player->GetTeam() == TEAM_ALLIES ? "allies"
                                                                   : "ffa";
    recording.sequence.weapon   = weapon ? weapon->getName() : str("none");
    recording.sequence.interval = Q_max(1, level.intframetime);
    m_recordings.push_back(std::move(recording));
}

void BotSequenceManager::StartAutoRecordings()
{
    if (!g_bot_autorecord->integer) {
        return;
    }

    for (int i = 0; i < game.maxclients; i++) {
        gentity_t *ent = &g_entities[i];

        // 2 records the bots too, to test it without players
        if (!ent->inuse || !ent->client || !ent->entity || !ent->entity->IsSubclassOfPlayer()
            || ((ent->r.svFlags & SVF_BOT) && g_bot_autorecord->integer != 2)) {
            continue;
        }

        Player *player = static_cast<Player *>(ent->entity);
        if (FindRecording(player) >= 0 || GetRecordObstacle(player)) {
            continue;
        }

        // Named when saved. Nothing in the take tells who the player was.
        StartRecording(player, "", BotSequenceCaller::Quiet(), true);
    }
}

void BotSequenceManager::FinishAutoRecording(int index)
{
    Recording    recording = std::move(m_recordings[index]);
    BotSequence& take      = recording.sequence;

    m_recordings.erase(m_recordings.begin() + index);

    if (take.samples.size() < 2) {
        return;
    }

    TrimIdle(take);

    float travel = 0.0f;
    for (size_t i = 1; i < take.samples.size(); i++) {
        travel += (take.samples[i].origin - take.samples[i - 1].origin).lengthXY();
    }

    // Too short, or a player standing still the whole time
    if (take.Duration() < BOT_SEQ_AUTO_MIN_MS || travel < BOT_SEQ_AUTO_TRAVEL) {
        return;
    }

    int replaced = -1;
    take.name    = FindAutoName(take, replaced);
    if (!take.name.length()) {
        recording.caller.Print("automatic take left out: it goes where the others already go");
        return;
    }

    str path;
    if (!SaveSequence(take, path)) {
        recording.caller.Print("automatic take could not be saved to %s", path.c_str());
        return;
    }

    // The take is used from the next map load, as reloading every take each time would cost too much
    AutoTake entry;
    entry.name    = take.name;
    entry.outline = BotTakeGenerator::MakeOutline(take);
    if (replaced >= 0) {
        m_autoTakes[replaced] = std::move(entry);
    } else {
        m_autoTakes.push_back(std::move(entry));
    }

    recording.caller.Print(
        "automatic take '%s' saved: %.1f s%s",
        take.name.c_str(),
        take.Duration() / 1000.0f,
        replaced >= 0 ? ", replacing it" : ""
    );
}

// A new name while there is room. Then the name of the take that goes where others already go the
// most, which the new take replaces, unless the new take itself is the one that adds the least.
str BotSequenceManager::FindAutoName(const BotSequence& take, int& replaced)
{
    replaced = -1;

    if (!m_autoLoaded || m_autoMap != GetSequenceMap()) {
        m_autoTakes.clear();
        m_autoMap    = GetSequenceMap();
        m_autoLoaded = true;

        for (const str& name : ListSequences()) {
            str error;

            if (Q_stricmpn(name, BOT_SEQ_AUTO_PREFIX, strlen(BOT_SEQ_AUTO_PREFIX))) {
                continue;
            }

            const auto existing = LoadSequence(name, error);
            if (existing) {
                m_autoTakes.push_back({name, BotTakeGenerator::MakeOutline(*existing)});
            }
        }
    }

    const int maxTakes = Q_clamp_int(g_bot_autorecord_max->integer, 1, BOT_SEQ_AUTO_NAMES);
    if ((int)m_autoTakes.size() < maxTakes) {
        return GetAutoName(BOT_SEQ_AUTO_PREFIX);
    }

    const BotTakeGenerator::Outline outline = BotTakeGenerator::MakeOutline(take);

    // How close each take is to its nearest other, the new one counted
    const auto nearest = [&](const BotTakeGenerator::Outline& own, int skip)
    {
        float best = BotTakeGenerator::OutlineDistance(own, outline);
        for (int i = 0; i < (int)m_autoTakes.size(); i++) {
            if (i != skip) {
                best = Q_min(best, BotTakeGenerator::OutlineDistance(own, m_autoTakes[i].outline));
            }
        }
        return best;
    };

    float newNearest = FLT_MAX;
    for (const AutoTake& existing : m_autoTakes) {
        newNearest = Q_min(newNearest, BotTakeGenerator::OutlineDistance(outline, existing.outline));
    }

    float mostRedundant = newNearest;
    for (int i = 0; i < (int)m_autoTakes.size(); i++) {
        const float distance = nearest(m_autoTakes[i].outline, i);

        if (distance < mostRedundant) {
            mostRedundant = distance;
            replaced      = i;
        }
    }

    return replaced >= 0 ? m_autoTakes[replaced].name : str();
}

std::vector<std::shared_ptr<const BotSequence>>
BotSequenceWithoutMarks(const std::shared_ptr<const BotSequence>& take, int marginMs, int minMs)
{
    const std::vector<BotSequenceSample>& samples = take->samples;

    std::vector<int> markTimes;
    for (const BotSequenceSample& sample : samples) {
        if (sample.marks) {
            markTimes.push_back(sample.time);
        }
    }

    if (markTimes.empty() || marginMs <= 0) {
        return {take};
    }

    std::vector<std::shared_ptr<const BotSequence>> pieces;
    std::shared_ptr<BotSequence>                    piece;

    const auto closePiece = [&]()
    {
        if (piece && piece->Duration() >= minMs) {
            piece->name = va("%s-%d", take->name.c_str(), (int)pieces.size() + 1);
            piece->Prepare();
            pieces.push_back(piece);
        }
        piece.reset();
    };

    size_t nextMark   = 0;
    int    pieceStart = 0;
    for (const BotSequenceSample& sample : samples) {
        while (nextMark < markTimes.size() && markTimes[nextMark] + marginMs < sample.time) {
            nextMark++;
        }

        const bool nearMark = nextMark < markTimes.size() && markTimes[nextMark] - marginMs <= sample.time;
        if (nearMark) {
            closePiece();
            continue;
        }

        if (!piece) {
            // A piece starts on the ground, as a bot has to walk to it
            if (!sample.onGround) {
                continue;
            }
            pieceStart      = sample.time;
            piece           = std::make_shared<BotSequence>();
            piece->map      = take->map;
            piece->team     = take->team;
            piece->weapon   = take->weapon;
            piece->interval = take->interval;
        }

        BotSequenceSample copy = sample;
        copy.time -= pieceStart;
        copy.marks = 0;
        piece->samples.push_back(copy);
    }
    closePiece();

    return pieces;
}

std::vector<std::shared_ptr<const BotSequence>> BotSequenceForReplay(const std::shared_ptr<const BotSequence>& take)
{
    return BotSequenceWithoutMarks(take, g_bot_take_mark_margin->integer, BOT_SEQ_MARK_MIN_PIECE_MS);
}
