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

// Take folders: bots/sequences/<dm|obj|...>/<map>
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
    m_human.Clear();
    ResetBotStats();
    m_revision    = -1;
    m_numTakes    = 0;
    m_numBadTakes = 0;
}

void BotLookClips::ResetBotStats()
{
    for (BotLookStats& stats : m_bots) {
        stats.Clear();
    }
}

const std::vector<BotLookClip>& BotLookClips::GetClips()
{
    Refresh();
    return m_clips;
}

void BotLookClips::AddBotLookAround(BotLookKind kind, const std::vector<BotLookPoint>& points)
{
    if (points.size() < 2 || points.back().time - points.front().time < BOT_LOOK_MIN_MEASURED_MS) {
        return;
    }

    m_bots[(size_t)kind].Add(BotLookMotion::Analyze(points));
}

void BotLookClips::ListTakeFiles(const str& directory, int depth, std::vector<str>& paths) const
{
    int    numFiles = 0;
    char **files    = gi.FS_ListFiles(directory, ".seq", qfalse, &numFiles);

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
        if (dirs[i][0] && dirs[i][0] != '.') {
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
    m_human.Clear();
    m_revision    = manager.GetRevision();
    m_numTakes    = 0;
    m_numBadTakes = 0;

    std::vector<str> paths;
    ListTakeFiles("bots/sequences", 0, paths);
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

        CutClips(*take, path, m_clips);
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
            "no look-around clips in %d take(s) under bots/sequences (%d unreadable). A clip needs the player to stand "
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
}
