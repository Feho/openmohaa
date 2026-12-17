// playerbot_look_clips.cpp: Human look-around clips cut from recorded takes, and how look-arounds move

#include "playerbot_look_clips.h"
#include "playerbot.h"

#include <algorithm>
#include <cmath>

// The view is turning above this speed, and holding below it
static constexpr float BOT_LOOK_MOVING_SPEED = 40.0f;
// Turns separated by a shorter stop are one turn
static constexpr int BOT_LOOK_TURN_MERGE_MS = 100;
// Smaller turns are corrections, not a look somewhere else
static constexpr float BOT_LOOK_MIN_TURN = 10.0f;
// How long the view must stay put after a turn to tell where it settled
static constexpr int BOT_LOOK_SETTLE_MS = 250;

// A clip is a stretch where the player stands still, at least this long, turning through at least this much
static constexpr int   BOT_LOOK_CLIP_MIN_MS    = 1500;
static constexpr int   BOT_LOOK_CLIP_MAX_MS    = 6000;
static constexpr float BOT_LOOK_CLIP_MIN_RANGE = 45.0f;
// Standing still: no movement keys, and slower than this, for sliding to a stop
static constexpr float BOT_LOOK_STILL_SPEED = 30.0f;

// Bot look-arounds shorter than this are left out of the comparison
static constexpr int BOT_LOOK_MIN_MEASURED_MS = 500;
// Values kept per measure, so that a long-running server does not grow without end
static constexpr size_t BOT_LOOK_MAX_VALUES = 20000;

// Fewer clips than this for a kind of look-around would make them repeat: bots use their sweep then
static constexpr size_t BOT_LOOK_MIN_CLIPS = 6;
// Clips played last that a bot does not pick again, at most this many and half of those it may pick
static constexpr size_t BOT_LOOK_RECENT = 4;

// A turn is stretched at most this much to end on an open direction, keeping its duration
static constexpr float BOT_LOOK_MIN_STRETCH = 0.5f;
static constexpr float BOT_LOOK_MAX_STRETCH = 2.0f;
// The view never holds on a wall closer than this
static constexpr float BOT_LOOK_MIN_OPEN = 128.0f;
// Farther than this, a view is as open as any other
static constexpr float BOT_LOOK_FAR_OPEN = 1024.0f;
// Holding within this of an earlier hold looks at the same thing again
static constexpr float BOT_LOOK_SAME_HOLD = 20.0f;
// Steps of the fan, and how far a hold may land on either side of a step
static constexpr float BOT_LOOK_FAN_STEP    = 360.0f / BOT_LOOK_FAN_SIZE;
static constexpr float BOT_LOOK_HOLD_JITTER = 5.0f;
// A clip not played for longer than this was interrupted, it does not resume
static constexpr int BOT_LOOK_MAX_GAP_MS = 250;
// The played view never looks further up or down than this
static constexpr float BOT_LOOK_MAX_PITCH = 35.0f;

// Running: faster than this, over a window of this many points on each side
static constexpr float  BOT_RUN_MIN_SPEED   = 150.0f;
static constexpr size_t BOT_RUN_HALF_WINDOW = 2;
// The view is away from the path beyond this angle
static constexpr float BOT_RUN_OFF_PATH = 20.0f;
// Bot runs shorter than this are left out of the comparison
static constexpr int BOT_RUN_MIN_MEASURED_MS = 1000;

// Take folders: bots/learning/<dm|obj|...>/<map>
static constexpr int BOT_LOOK_MAX_DEPTH = 3;

static float AngularSpeed(const BotLookPoint& from, const BotLookPoint& to)
{
    const int dt = to.time - from.time;
    if (dt <= 0) {
        return 0.0f;
    }

    const float dYaw   = to.yaw - from.yaw;
    const float dPitch = to.pitch - from.pitch;
    return sqrtf(dYaw * dYaw + dPitch * dPitch) * 1000.0f / dt;
}

// -1 to 1
static float BotLookRandom()
{
    return G_CRandom(1.0f);
}

static float Percentile(std::vector<float> values, float fraction)
{
    if (values.empty()) {
        return 0.0f;
    }

    std::sort(values.begin(), values.end());

    const float  pos   = fraction * (values.size() - 1);
    const size_t index = (size_t)pos;
    if (index + 1 >= values.size()) {
        return values.back();
    }
    return values[index] + (values[index + 1] - values[index]) * (pos - index);
}

//
// BotLookFan
//

int BotLookFan::IndexOf(float yaw) const
{
    const float offset = AngleMod(yaw - baseYaw);
    return (int)floorf(offset / BOT_LOOK_FAN_STEP + 0.5f) % BOT_LOOK_FAN_SIZE;
}

float BotLookFan::YawOf(int index) const
{
    return baseYaw + index * BOT_LOOK_FAN_STEP;
}

//
// BotLookPlayback
//

bool BotLookPlayback::Start(
    const BotLookClip& clip,
    int                time,
    float              pitch,
    float              yaw,
    const BotLookFan&  fan,
    bool               mirror,
    float              speed,
    int                maxMs,
    int                leadMs
)
{
    Stop();

    if (clip.points.size() < 2 || clip.motion.turns.empty() || speed <= 0.0f) {
        return false;
    }

    // Skip the part of the first hold beyond leadMs
    const int skip = leadMs > 0 ? Q_max(0, clip.points[clip.motion.turns.front().start].time - leadMs) : 0;
    for (const BotLookPoint& point : clip.points) {
        if (point.time >= skip) {
            m_points.push_back(point);
            m_points.back().time -= skip;
        }
    }

    const BotLookMotion motion = BotLookMotion::Analyze(m_points);
    if (motion.turns.empty()) {
        Stop();
        return false;
    }

    if (mirror) {
        for (BotLookPoint& point : m_points) {
            point.yaw = -point.yaw;
        }
    }

    m_fan        = fan;
    m_startPitch = pitch;
    m_startTime   = time;
    m_lastTime    = time;
    m_speed       = speed;
    m_maxClipTime = maxMs * speed;
    m_yaws.assign(m_points.size(), 0.0f);

    // Until the first turn, the view stays where the bot already looks
    for (size_t i = 0; i <= motion.turns.front().start; i++) {
        m_yaws[i] = yaw + m_points[i].yaw - m_points[0].yaw;
    }
    m_heldYaws = {yaw};

    Plan(0);

    if (m_turns.empty()) {
        Stop();
        return false;
    }

    m_active = true;
    return true;
}

void BotLookPlayback::Stop()
{
    m_points.clear();
    m_turns.clear();
    m_yaws.clear();
    m_heldYaws.clear();
    m_steerYaw.reset();
    m_numPoints = 0;
    m_index     = 0;
    m_active    = false;
}

bool BotLookPlayback::IsActive() const
{
    return m_active;
}

int BotLookPlayback::Duration() const
{
    if (!m_numPoints) {
        return 0;
    }
    return (int)(m_points[m_numPoints - 1].time / m_speed);
}

float BotLookPlayback::ClipTime(int time) const
{
    return (time - m_startTime) * m_speed;
}

void BotLookPlayback::Plan(size_t firstTurn)
{
    // The turns are analyzed again from the clip, as an earlier plan may have dropped some
    const BotLookMotion motion = BotLookMotion::Analyze(m_points);

    m_turns.assign(motion.turns.begin(), motion.turns.begin() + Q_min(firstTurn, motion.turns.size()));
    m_heldYaws.resize(Q_min(m_heldYaws.size(), firstTurn + 1));
    m_numPoints = m_points.size();

    for (size_t t = firstTurn; t < motion.turns.size(); t++) {
        const BotLookTurn& turn = motion.turns[t];

        if (m_points[turn.end].time > m_maxClipTime) {
            // No time for this turn: the clip ends on the hold before it
            m_numPoints = turn.start + 1;
            break;
        }

        const float        from  = m_yaws[turn.start];
        const float        angle = m_points[turn.end].yaw - m_points[turn.start].yaw;

        std::optional<float> bestStretch;
        float                bestScore = 0.0f;

        if (fabsf(angle) >= 1.0f) {
            for (int i = 0; i < BOT_LOOK_FAN_SIZE; i++) {
                if (m_fan.distance[i] < BOT_LOOK_MIN_OPEN) {
                    continue;
                }

                // Turn the same way as the clip, toward this direction
                float delta = AngleSubtract(m_fan.YawOf(i), from) + BotLookRandom() * BOT_LOOK_HOLD_JITTER;
                if (angle > 0.0f && delta <= 0.0f) {
                    delta += 360.0f;
                } else if (angle < 0.0f && delta >= 0.0f) {
                    delta -= 360.0f;
                }

                const float stretch = delta / angle;
                if (stretch < BOT_LOOK_MIN_STRETCH || stretch > BOT_LOOK_MAX_STRETCH) {
                    continue;
                }

                const float target = from + delta;
                float       score  = Q_min(m_fan.distance[i], BOT_LOOK_FAR_OPEN) / BOT_LOOK_FAR_OPEN;

                score += m_fan.interest[i];
                score -= 0.3f * fabsf(log2f(stretch));
                for (float held : m_heldYaws) {
                    if (fabsf(AngleSubtract(target, held)) < BOT_LOOK_SAME_HOLD) {
                        score -= 0.3f;
                        break;
                    }
                }
                if (m_steerYaw && t == firstTurn) {
                    score -= 2.0f * fabsf(AngleSubtract(target, *m_steerYaw)) / 180.0f;
                }
                score += 0.15f * (BotLookRandom() + 1.0f) * 0.5f;

                if (!bestStretch || score > bestScore) {
                    bestStretch = stretch;
                    bestScore   = score;
                }
            }
        } else {
            bestStretch = 1.0f;
        }

        if (!bestStretch) {
            // Nowhere open to turn to: the clip ends on the hold before this turn
            m_numPoints = turn.start + 1;
            break;
        }

        for (size_t i = turn.start + 1; i <= turn.end; i++) {
            m_yaws[i] = from + (m_points[i].yaw - m_points[turn.start].yaw) * *bestStretch;
        }

        const size_t holdEnd = t + 1 < motion.turns.size() ? motion.turns[t + 1].start : m_points.size() - 1;
        for (size_t i = turn.end + 1; i <= holdEnd; i++) {
            m_yaws[i] = m_yaws[turn.end] + m_points[i].yaw - m_points[turn.end].yaw;
        }

        m_turns.push_back(turn);
        m_heldYaws.push_back(m_yaws[turn.end]);
    }

    while (m_numPoints > 1 && m_points[m_numPoints - 1].time > m_maxClipTime) {
        m_numPoints--;
    }

    m_steerYaw.reset();
}

void BotLookPlayback::Steer(float yaw)
{
    if (!m_active) {
        return;
    }

    const float now = m_points[m_index].time;
    for (size_t t = 0; t < m_turns.size(); t++) {
        if (m_points[m_turns[t].start].time > now) {
            m_steerYaw = yaw;
            Plan(t);
            return;
        }
    }
}

std::optional<BotLookPoint> BotLookPlayback::Sample(int time)
{
    if (!m_active) {
        return std::nullopt;
    }

    const float  clipTime = ClipTime(time);
    const size_t last     = m_numPoints - 1;

    if (clipTime > m_points[last].time) {
        Stop();
        return std::nullopt;
    }

    while (m_index < last && m_points[m_index + 1].time <= clipTime) {
        m_index++;
    }

    const size_t next = Q_min(m_index + 1, last);
    const int    span = m_points[next].time - m_points[m_index].time;
    const float  frac = span > 0 ? Q_clamp_float((clipTime - m_points[m_index].time) / span, 0.0f, 1.0f) : 0.0f;

    const float yaw   = m_yaws[m_index] + (m_yaws[next] - m_yaws[m_index]) * frac;
    const float pitch = m_points[m_index].pitch + (m_points[next].pitch - m_points[m_index].pitch) * frac;

    BotLookPoint view;
    view.time  = time;
    view.pitch = Q_clamp_float(m_startPitch + pitch - m_points[0].pitch, -BOT_LOOK_MAX_PITCH, BOT_LOOK_MAX_PITCH);
    view.yaw   = yaw;
    return view;
}

//
// BotLookMotion
//

BotLookMotion BotLookMotion::Analyze(const std::vector<BotLookPoint>& points)
{
    BotLookMotion motion;

    if (points.size() < 3) {
        return motion;
    }

    // moving[i]: the view turned between point i - 1 and point i
    std::vector<bool> moving(points.size(), false);
    for (size_t i = 1; i < points.size(); i++) {
        moving[i] = AngularSpeed(points[i - 1], points[i]) >= BOT_LOOK_MOVING_SPEED;
    }

    // Runs of turning, as [start point, end point]
    std::vector<std::pair<size_t, size_t>> runs;
    for (size_t i = 1; i < points.size(); i++) {
        if (!moving[i]) {
            continue;
        }

        size_t end = i;
        while (end + 1 < points.size() && moving[end + 1]) {
            end++;
        }

        if (!runs.empty() && points[i - 1].time - points[runs.back().second].time < BOT_LOOK_TURN_MERGE_MS) {
            runs.back().second = end;
        } else {
            runs.emplace_back(i - 1, end);
        }
        i = end;
    }

    for (const auto& run : runs) {
        const BotLookPoint& from = points[run.first];
        const BotLookPoint& to   = points[run.second];
        BotLookTurn         turn;

        turn.start     = run.first;
        turn.end       = run.second;
        turn.amplitude = sqrtf(Square(to.yaw - from.yaw) + Square(to.pitch - from.pitch));
        if (turn.amplitude < BOT_LOOK_MIN_TURN) {
            continue;
        }

        for (size_t i = run.first + 1; i <= run.second; i++) {
            turn.peakSpeed = Q_max(turn.peakSpeed, AngularSpeed(points[i - 1], points[i]));
        }

        motion.turns.push_back(turn);
    }

    for (size_t t = 0; t < motion.turns.size(); t++) {
        BotLookTurn& turn  = motion.turns[t];
        const size_t limit = t + 1 < motion.turns.size() ? motion.turns[t + 1].start : points.size() - 1;

        if (t + 1 < motion.turns.size()) {
            motion.holdTimes.push_back(points[motion.turns[t + 1].start].time - points[turn.end].time);
        }

        const float yawChange = points[turn.end].yaw - points[turn.start].yaw;
        if (fabs(yawChange) < BOT_LOOK_MIN_TURN) {
            // Mostly up or down
            continue;
        }

        // The first stop long enough after the turn tells where the view settled
        for (size_t first = turn.end; first < limit; first++) {
            size_t last = first;
            while (last + 1 <= limit && !moving[last + 1]) {
                last++;
            }

            if (points[last].time - points[first].time < BOT_LOOK_SETTLE_MS) {
                first = last;
                continue;
            }

            float settled = 0.0f;
            for (size_t i = first; i <= last; i++) {
                settled += points[i].yaw;
            }
            settled /= last - first + 1;

            const float sign = yawChange > 0 ? 1.0f : -1.0f;
            float       past = 0.0f;
            for (size_t i = turn.start; i <= first; i++) {
                past = Q_max(past, sign * (points[i].yaw - settled));
            }
            turn.overshoot = past;
            break;
        }
    }

    return motion;
}

//
// BotLookClip
//

int BotLookClip::Duration() const
{
    return points.empty() ? 0 : points.back().time - points.front().time;
}

float BotLookClip::YawRange() const
{
    if (points.empty()) {
        return 0.0f;
    }

    const auto [low, high] = std::minmax_element(
        points.begin(), points.end(), [](const BotLookPoint& a, const BotLookPoint& b) { return a.yaw < b.yaw; }
    );
    return high->yaw - low->yaw;
}

//
// BotLookStats
//

static void AddValue(std::vector<float>& values, float value)
{
    if (values.size() < BOT_LOOK_MAX_VALUES) {
        values.push_back(value);
    }
}

void BotLookStats::Add(const BotLookMotion& motion)
{
    numLookArounds++;

    for (const BotLookTurn& turn : motion.turns) {
        AddValue(peakSpeeds, turn.peakSpeed);
        AddValue(amplitudes, turn.amplitude);
        if (turn.overshoot) {
            AddValue(overshoots, *turn.overshoot);
        }
    }

    for (int holdTime : motion.holdTimes) {
        AddValue(holdTimes, (float)holdTime);
    }
}

void BotRunStats::Add(const std::vector<BotRunPoint>& points)
{
    if (points.size() < 2 * BOT_RUN_HALF_WINDOW + 1) {
        return;
    }

    numRuns++;

    std::optional<int> offSince;    // Start of the current look away from the path
    std::optional<int> lastOnSince; // End of the previous one

    for (size_t i = BOT_RUN_HALF_WINDOW; i + BOT_RUN_HALF_WINDOW < points.size(); i++) {
        const BotRunPoint& from    = points[i - BOT_RUN_HALF_WINDOW];
        const BotRunPoint& to      = points[i + BOT_RUN_HALF_WINDOW];
        const int          dt      = to.time - from.time;
        const float        dx      = to.x - from.x;
        const float        dy      = to.y - from.y;
        const bool         running = dt > 0 && sqrtf(dx * dx + dy * dy) * 1000.0f / dt >= BOT_RUN_MIN_SPEED;
        bool               offPath = false;

        if (running) {
            const float offset = fabsf(AngleSubtract(points[i].yaw, RAD2DEG(atan2f(dy, dx))));
            AddValue(offsets, offset);
            offPath = offset > BOT_RUN_OFF_PATH;
        }

        if (offPath && !offSince) {
            offSince = points[i].time;
            if (lastOnSince) {
                AddValue(onPathTimes, (float)(points[i].time - *lastOnSince));
            }
        } else if (!offPath && offSince) {
            AddValue(offPathTimes, (float)(points[i].time - *offSince));
            offSince.reset();
            // Stopping ends the stretch along the path too
            if (running) {
                lastOnSince = points[i].time;
            } else {
                lastOnSince.reset();
            }
        } else if (!running) {
            lastOnSince.reset();
        }
    }
}

void BotRunStats::Clear()
{
    *this = BotRunStats();
}

void BotLookStats::Clear()
{
    *this = BotLookStats();
}

//
// BotLookClips
//

void BotLookClips::Cleanup()
{
    m_clips.clear();
    m_recent.clear();
    m_human.Clear();
    m_humanRuns.Clear();
    ResetBotStats();
    m_revision    = -1;
    m_numTakes    = 0;
    m_numBadTakes = 0;
}

void BotLookClips::ResetBotStats()
{
    m_botRuns.Clear();
    for (BotLookStats& stats : m_bots) {
        stats.Clear();
    }
}

const std::vector<BotLookClip>& BotLookClips::GetClips()
{
    Refresh();
    return m_clips;
}

static void ClipLengthRange(BotLookKind kind, int& minMs, int& maxMs)
{
    if (kind == BotLookKind::IdlePause) {
        // Long clips are cut to the pause
        minMs = 1500;
        maxMs = BOT_LOOK_CLIP_MAX_MS;
    } else {
        minMs = 2000;
        maxMs = 6000;
    }
}

void BotLookClips::EligibleClips(BotLookKind kind, std::vector<size_t>& eligible) const
{
    int minMs, maxMs;
    ClipLengthRange(kind, minMs, maxMs);

    for (size_t i = 0; i < m_clips.size(); i++) {
        const int duration = m_clips[i].Duration();
        if (duration >= minMs && duration <= maxMs && !m_clips[i].motion.turns.empty()) {
            eligible.push_back(i);
        }
    }
}

bool BotLookClips::CanPickClip(BotLookKind kind)
{
    Refresh();

    std::vector<size_t> eligible;
    EligibleClips(kind, eligible);
    return eligible.size() >= BOT_LOOK_MIN_CLIPS;
}

const BotLookClip *BotLookClips::PickClip(BotLookKind kind)
{
    Refresh();

    std::vector<size_t> eligible;
    EligibleClips(kind, eligible);
    if (eligible.size() < BOT_LOOK_MIN_CLIPS) {
        return nullptr;
    }

    const size_t numAvoided = Q_min(BOT_LOOK_RECENT, eligible.size() / 2);
    const size_t firstKept  = m_recent.size() > numAvoided ? m_recent.size() - numAvoided : 0;

    std::vector<size_t> fresh;
    for (size_t index : eligible) {
        if (std::find(m_recent.begin() + firstKept, m_recent.end(), index) == m_recent.end()) {
            fresh.push_back(index);
        }
    }

    const size_t picked = fresh[Q_min((size_t)G_Random((float)fresh.size()), fresh.size() - 1)];

    m_recent.push_back(picked);
    if (m_recent.size() > BOT_LOOK_RECENT) {
        m_recent.erase(m_recent.begin());
    }

    return &m_clips[picked];
}

void BotLookClips::AddBotRun(const std::vector<BotRunPoint>& points)
{
    if (points.size() < 2 || points.back().time - points.front().time < BOT_RUN_MIN_MEASURED_MS) {
        return;
    }

    m_botRuns.Add(points);
}

void BotLookClips::AddBotLookAround(BotLookKind kind, const std::vector<BotLookPoint>& points)
{
    if (points.size() < 2 || points.back().time - points.front().time < BOT_LOOK_MIN_MEASURED_MS) {
        return;
    }

    m_bots[(size_t)kind].Add(BotLookMotion::Analyze(points));
}

void BotLookClips::ListTakeFiles(const str& directory, int depth, std::vector<str>& paths)
{
    int    numFiles = 0;
    // The root holds model snapshots. Takes always live under a map directory.
    char **files = depth ? gi.FS_ListFiles(directory, ".bhi", qfalse, &numFiles) : nullptr;

    if (files) {
        for (int i = 0; i < numFiles; i++) {
            paths.push_back(directory + "/" + files[i]);
        }
        gi.FS_FreeFileList(files);
    }

    if (depth >= BOT_LOOK_MAX_DEPTH) {
        return;
    }

    char **dirs = gi.FS_ListFiles(directory, "/", qfalse, &numFiles);
    if (!dirs) {
        return;
    }

    std::vector<str> subdirs;
    for (int i = 0; i < numFiles; i++) {
        if (BotRecording::ValidMap(dirs[i])) {
            subdirs.push_back(directory + "/" + dirs[i]);
        }
    }
    gi.FS_FreeFileList(dirs);

    for (const str& subdir : subdirs) {
        ListTakeFiles(subdir, depth + 1, paths);
    }
}

void BotLookClips::Refresh()
{
    BotSequenceManager& manager = botManager.GetSequenceManager();

    if (m_revision == manager.GetRevision()) {
        return;
    }

    m_clips.clear();
    m_recent.clear();
    m_human.Clear();
    m_humanRuns.Clear();
    m_revision    = manager.GetRevision();
    m_numTakes    = 0;
    m_numBadTakes = 0;

    std::vector<str> paths;
    ListTakeFiles("bots/learning", 0, paths);
    std::sort(paths.begin(), paths.end(), [](const str& a, const str& b) { return str::icmp(a, b) < 0; });

    for (const str& path : paths) {
        str        error;
        const auto take = manager.LoadSequenceFile(path, error);

        m_numTakes++;
        if (!take) {
            m_numBadTakes++;
            gi.Printf("botseq: '%s' is left out of look-around clips: %s\n", path.c_str(), error.c_str());
            continue;
        }

        if (take->bot || !take->automatic) {
            continue;
        }
        CutClips(*take, path, m_clips);

        std::vector<BotRunPoint> run;
        for (const BotSequenceSample& sample : take->samples) {
            BotRunPoint point;
            point.time = sample.time;
            point.x    = sample.origin.x;
            point.y    = sample.origin.y;
            point.yaw  = sample.yaw;
            run.push_back(point);
        }
        m_humanRuns.Add(run);
    }

    for (const BotLookClip& clip : m_clips) {
        m_human.Add(clip.motion);
    }
}

// Keep the piece if it looks around, with the time from 0 and the yaw relative to its start
static void AddClip(
    const std::vector<BotLookPoint>& points,
    size_t                           first,
    size_t                           last,
    const str&                       source,
    std::vector<BotLookClip>&        clips
)
{
    BotLookClip clip;

    clip.source = source;
    for (size_t i = first; i <= last; i++) {
        BotLookPoint point = points[i];

        point.time -= points[first].time;
        point.yaw -= points[first].yaw;
        clip.points.push_back(point);
    }

    if (clip.Duration() < BOT_LOOK_CLIP_MIN_MS || clip.YawRange() < BOT_LOOK_CLIP_MIN_RANGE) {
        return;
    }

    clip.motion = BotLookMotion::Analyze(clip.points);
    if (clip.motion.turns.empty()) {
        return;
    }

    clips.push_back(std::move(clip));
}

void BotLookClips::CutClips(const BotSequence& take, const str& source, std::vector<BotLookClip>& clips)
{
    const std::vector<BotSequenceSample>& samples = take.samples;

    if (samples.size() < 2) {
        return;
    }

    std::vector<BotLookPoint> points(samples.size());
    std::vector<bool>         still(samples.size(), false);

    for (size_t i = 0; i < samples.size(); i++) {
        points[i].time  = samples[i].time;
        points[i].pitch = samples[i].pitch;
        points[i].yaw   = i ? points[i - 1].yaw + AngleSubtract(samples[i].yaw, samples[i - 1].yaw) : samples[i].yaw;

        if (i) {
            const int   dt    = samples[i].time - samples[i - 1].time;
            const float speed = dt > 0 ? (samples[i].origin - samples[i - 1].origin).lengthXY() * 1000.0f / dt : 0.0f;

            // The keys of a sample led to it, so they say whether the player moved since the previous one
            still[i] = !samples[i].forwardmove && !samples[i].rightmove && samples[i].onGround
                    && samples[i - 1].onGround && speed < BOT_LOOK_STILL_SPEED;
        }
    }

    for (size_t i = 1; i < samples.size(); i++) {
        if (!still[i]) {
            continue;
        }

        size_t end = i;
        while (end + 1 < samples.size() && still[end + 1]) {
            end++;
        }

        // Points first..end, cut into pieces no longer than the maximum, preferably while the view holds
        size_t first = i - 1;
        while (first < end) {
            size_t last = first;
            while (last < end && points[last + 1].time - points[first].time <= BOT_LOOK_CLIP_MAX_MS) {
                last++;
            }

            if (last < end) {
                for (size_t cut = last; cut > first + 1; cut--) {
                    if (points[cut].time - points[first].time < BOT_LOOK_CLIP_MIN_MS) {
                        break;
                    }
                    if (AngularSpeed(points[cut - 1], points[cut]) < BOT_LOOK_MOVING_SPEED
                        && AngularSpeed(points[cut], points[cut + 1]) < BOT_LOOK_MOVING_SPEED) {
                        last = cut;
                        break;
                    }
                }
            }

            AddClip(points, first, last, source, clips);
            first = last;
            if (last == end) {
                break;
            }
        }

        i = end;
    }
}

void BotLookClips::PrintReport(const BotSequenceCaller& caller)
{
    Refresh();

    if (m_clips.empty()) {
        caller.Print(
            "no look-around clips in %d take(s) under bots/learning (%d unreadable). A clip needs the player to stand "
            "still for %.1f s or more while turning through %.0f degrees or more",
            m_numTakes,
            m_numBadTakes,
            BOT_LOOK_CLIP_MIN_MS / 1000.0f,
            BOT_LOOK_CLIP_MIN_RANGE
        );
    } else {
        std::vector<float> durations;
        std::vector<str>   sources;
        for (const BotLookClip& clip : m_clips) {
            durations.push_back(clip.Duration() / 1000.0f);
            if (std::find(sources.begin(), sources.end(), clip.source) == sources.end()) {
                sources.push_back(clip.source);
            }
        }

        caller.Print(
            "%d look-around clip(s) from %d of %d take(s) (%d unreadable), %.1f to %.1f s, median %.1f s",
            (int)m_clips.size(),
            (int)sources.size(),
            m_numTakes,
            m_numBadTakes,
            Percentile(durations, 0.0f),
            Percentile(durations, 1.0f),
            Percentile(durations, 0.5f)
        );
    }

    caller.Print("25th / median / 75th percentile:");
    caller.Print(
        "%-20s %6s %7s %20s %18s %16s %16s",
        "",
        "looks",
        "turns",
        "peak speed (deg/s)",
        "hold (ms)",
        "overshoot (deg)",
        "turn (deg)"
    );

    const auto printRow = [&](const char *label, const BotLookStats& stats)
    {
        const auto cell = [](const std::vector<float>& values) -> str
        {
            if (values.empty()) {
                return "-";
            }
            return va(
                "%.0f / %.0f / %.0f", Percentile(values, 0.25f), Percentile(values, 0.5f), Percentile(values, 0.75f)
            );
        };

        caller.Print(
            "%-20s %6d %7d %20s %18s %16s %16s",
            label,
            stats.numLookArounds,
            (int)stats.peakSpeeds.size(),
            cell(stats.peakSpeeds).c_str(),
            cell(stats.holdTimes).c_str(),
            cell(stats.overshoots).c_str(),
            cell(stats.amplitudes).c_str()
        );
    };

    const auto inRange = [](const std::vector<float>& bot, const std::vector<float>& human) -> const char *
    {
        if (bot.empty() || human.empty()) {
            return "n/a";
        }
        const float median = Percentile(bot, 0.5f);
        return median >= Percentile(human, 0.25f) && median <= Percentile(human, 0.75f) ? "yes" : "no";
    };

    printRow("humans (clips)", m_human);

    static const char *kindNames[] = {"bots, investigation", "bots, idle pause"};
    for (size_t kind = 0; kind < m_bots.size(); kind++) {
        const BotLookStats& stats = m_bots[kind];

        printRow(kindNames[kind], stats);
        if (stats.numLookArounds) {
            caller.Print(
                "%-20s bot median within the human 25th-75th: peak speed %s, hold %s, overshoot %s",
                "",
                inRange(stats.peakSpeeds, m_human.peakSpeeds),
                inRange(stats.holdTimes, m_human.holdTimes),
                inRange(stats.overshoots, m_human.overshoots)
            );
        }
    }

    caller.Print("running, 25th / median / 75th percentile:");
    caller.Print("%-20s %6s %22s %20s %20s", "", "runs", "view off path (deg)", "look away (ms)", "along path (ms)");

    const auto printRunRow = [&](const char *label, const BotRunStats& stats)
    {
        const auto cell = [](const std::vector<float>& values) -> str
        {
            if (values.empty()) {
                return "-";
            }
            return va(
                "%.0f / %.0f / %.0f", Percentile(values, 0.25f), Percentile(values, 0.5f), Percentile(values, 0.75f)
            );
        };

        const auto numOff = std::count_if(
            stats.offsets.begin(), stats.offsets.end(), [](float offset) { return offset > BOT_RUN_OFF_PATH; }
        );

        caller.Print(
            "%-20s %6d %22s %20s %20s %13.0f%%",
            label,
            stats.numRuns,
            cell(stats.offsets).c_str(),
            cell(stats.offPathTimes).c_str(),
            cell(stats.onPathTimes).c_str(),
            stats.offsets.empty() ? 0.0f : 100.0f * numOff / stats.offsets.size()
        );
    };

    printRunRow("humans (all takes)", m_humanRuns);
    printRunRow("bots", m_botRuns);
    if (m_botRuns.numRuns) {
        caller.Print(
            "%-20s bot median within the human 25th-75th: view off path %s, look away %s, along path %s",
            "",
            inRange(m_botRuns.offsets, m_humanRuns.offsets),
            inRange(m_botRuns.offPathTimes, m_humanRuns.offPathTimes),
            inRange(m_botRuns.onPathTimes, m_humanRuns.onPathTimes)
        );
    }
}
