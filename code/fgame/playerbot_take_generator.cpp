// playerbot_take_generator.cpp: New takes spliced from recorded ones, where their tracks meet

#include "playerbot_take_generator.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

// Two running players may switch tracks when they are this close, at the same height,
// going the same way at a similar speed and looking about the same way
static constexpr float BOT_TAKEGEN_LINK_DIST    = 20.0f;
static constexpr float BOT_TAKEGEN_LINK_HEIGHT  = 12.0f;
static constexpr float BOT_TAKEGEN_LINK_HEADING = 30.0f;
static constexpr float BOT_TAKEGEN_LINK_VIEW    = 40.0f;
static constexpr float BOT_TAKEGEN_MIN_SPEED    = 120.0f;
static constexpr float BOT_TAKEGEN_SPEED_RATIO  = 1.6f;
// Two players standing still may switch tracks when they are this close, whatever way they face
static constexpr float BOT_TAKEGEN_STILL_DIST  = 16.0f;
static constexpr float BOT_TAKEGEN_STILL_SPEED = 15.0f;
static constexpr int   BOT_TAKEGEN_STILL_HALF  = 3; // Samples on each side that must be still too
// A switch back onto the same take must skip at least this much of it
static constexpr int BOT_TAKEGEN_SAME_TAKE_MS = 5000;

// Length of the new takes, and of each piece of a recorded take in them
static constexpr int   BOT_TAKEGEN_MIN_MS        = 12000;
static constexpr int   BOT_TAKEGEN_MAX_MS        = 28000;
static constexpr int   BOT_TAKEGEN_OVERTIME_MS   = 8000; // To stop where the player stands still
static constexpr int   BOT_TAKEGEN_SHORTEST_MS   = 8000;
static constexpr int   BOT_TAKEGEN_MIN_PIECE_MS  = 2500;
static constexpr float BOT_TAKEGEN_MAX_PIECE     = 0.75f; // Share of the take that one piece may hold
static constexpr float BOT_TAKEGEN_SWITCH_CHANCE = 0.06f; // At each sample where a switch is possible
static constexpr float BOT_TAKEGEN_MIN_TRAVEL    = 512.0f;

// The join is blended over this time, and longer for the view when it turns a lot
static constexpr float BOT_TAKEGEN_BLEND_MS         = 500.0f;
static constexpr float BOT_TAKEGEN_BLEND_MS_PER_DEG = 5.0f;

// A new take is too close to another when its outline is this close on average, or when most of it
// runs along one take
static constexpr int   BOT_TAKEGEN_OUTLINE_POINTS = 64;
static constexpr float BOT_TAKEGEN_SAME_OUTLINE   = 64.0f;
static constexpr float BOT_TAKEGEN_ALONG_DIST     = 64.0f;
static constexpr float BOT_TAKEGEN_ALONG_SHARE    = 0.8f;

static constexpr int BOT_TAKEGEN_WALKS_PER_TAKE = 200;

// What blocks a bot, without the players that happen to stand there now
static constexpr int BOT_TAKEGEN_TRACE_MASK = (MASK_PLAYERSOLID | CONTENTS_BOTCLIP) & ~CONTENTS_BODY;

// Time between pressing jump and taking off, as BotSequence::Prepare() looks for it
static constexpr int BOT_TAKEGEN_JUMP_MS = 400;

static float Smoothstep(float s)
{
    s = Q_clamp_float(s, 0.0f, 1.0f);
    return s * s * (3.0f - 2.0f * s);
}

BotTakeGenerator::BotTakeGenerator(
    const std::vector<std::shared_ptr<const BotSequence>>& sources,
    const std::vector<std::shared_ptr<const BotSequence>>& others,
    unsigned int                                           seed
)
    : m_random(seed)
{
    for (const auto& take : sources) {
        const size_t count = take->samples.size();

        if (count < 2) {
            continue;
        }

        Source source;
        source.take = take;
        source.velocity.resize(count);
        source.links.resize(count);
        source.still.resize(count);

        for (size_t i = 1; i < count; i++) {
            const BotSequenceSample& from  = take->samples[i - 1];
            const BotSequenceSample& to    = take->samples[i];
            Vector                   delta = to.origin - from.origin;

            delta.z            = 0;
            source.velocity[i] = delta * (1000.0f / (to.time - from.time));
        }
        source.velocity[0] = source.velocity[1];

        m_sources.push_back(std::move(source));
        m_existing.push_back(MakeOutline(*take));
    }

    for (Source& source : m_sources) {
        for (size_t i = 0; i < source.still.size(); i++) {
            source.still[i] = IsStill(source, (int)i);
        }
    }

    for (const auto& take : others) {
        if (take->samples.size() >= 2) {
            m_existing.push_back(MakeOutline(*take));
        }
    }

    FindLinks();
}

bool BotTakeGenerator::IsStill(const Source& source, int sample) const
{
    const int count = (int)source.velocity.size();

    if (sample < BOT_TAKEGEN_STILL_HALF || sample + BOT_TAKEGEN_STILL_HALF >= count) {
        return false;
    }

    // The velocity is horizontal, so a jump straight up would look still without the ground check
    for (int i = sample - BOT_TAKEGEN_STILL_HALF; i <= sample + BOT_TAKEGEN_STILL_HALF; i++) {
        if (!source.take->samples[i].onGround
            || source.velocity[i].lengthSquared() >= Square(BOT_TAKEGEN_STILL_SPEED)) {
            return false;
        }
    }

    return true;
}

bool BotTakeGenerator::IsPauseEnd(const Source& source, int sample) const
{
    return source.still[sample] && sample + 1 < (int)source.still.size() && !source.still[sample + 1];
}

bool BotTakeGenerator::IsJumpPending(const Source& source, int sample) const
{
    // A jump pressed before a cut and taken off after it would lose its key
    const std::vector<BotSequenceSample>& samples = source.take->samples;

    for (int k = sample; k >= 0 && samples[sample].time - samples[k].time <= BOT_TAKEGEN_JUMP_MS; k--) {
        if (samples[k].upmove > 0) {
            return true;
        }
    }

    return false;
}

int BotTakeGenerator::RemainingMs(const Point& point) const
{
    const BotSequence& take = *m_sources[point.take].take;
    return take.Duration() - take.samples[point.sample].time;
}

void BotTakeGenerator::FindLinks()
{
    // Grid of the samples that can switch, with cells as large as the longest link
    const auto cellOf = [](float v)
    {
        return (int)floorf(v / BOT_TAKEGEN_LINK_DIST);
    };
    const auto keyOf = [](int x, int y)
    {
        return ((int64_t)x << 32) ^ (uint32_t)y;
    };

    std::unordered_map<int64_t, std::vector<Point>> grid;

    const auto canRun = [this](const Source& source, int i)
    {
        const BotSequenceSample& sample = source.take->samples[i];
        const int                count  = (int)source.take->samples.size();

        return i > 2 && i < count - 3 && sample.onGround && sample.stance == BotSequenceStance::Stand
            && source.velocity[i].lengthSquared() > Square(BOT_TAKEGEN_MIN_SPEED) && !IsJumpPending(source, i);
    };
    // Only the last still sample of a pause, where the player moves on: a long pause at the same spot
    // gives one place to switch, not one per sample
    const auto canStand = [this](const Source& source, int i)
    {
        const BotSequenceSample& sample = source.take->samples[i];
        return IsPauseEnd(source, i) && sample.onGround && sample.stance == BotSequenceStance::Stand
            && !IsJumpPending(source, i);
    };

    for (int t = 0; t < (int)m_sources.size(); t++) {
        const Source& source = m_sources[t];

        for (int i = 0; i < (int)source.take->samples.size(); i++) {
            if (canRun(source, i) || canStand(source, i)) {
                const Vector& origin = source.take->samples[i].origin;
                grid[keyOf(cellOf(origin.x), cellOf(origin.y))].push_back({t, i});
            }
        }
    }

    const float cosHeading = cosf(DEG2RAD(BOT_TAKEGEN_LINK_HEADING));

    for (int t = 0; t < (int)m_sources.size(); t++) {
        Source& source = m_sources[t];

        for (int i = 0; i < (int)source.take->samples.size(); i++) {
            const bool running  = canRun(source, i);
            const bool standing = !running && canStand(source, i);

            if (!running && !standing) {
                continue;
            }

            const BotSequenceSample& from = source.take->samples[i];
            const int                cx   = cellOf(from.origin.x);
            const int                cy   = cellOf(from.origin.y);

            for (int dx = -1; dx <= 1; dx++) {
                for (int dy = -1; dy <= 1; dy++) {
                    const auto cell = grid.find(keyOf(cx + dx, cy + dy));
                    if (cell == grid.end()) {
                        continue;
                    }

                    for (const Point& other : cell->second) {
                        const Source&            target = m_sources[other.take];
                        const BotSequenceSample& to     = target.take->samples[other.sample];
                        const Vector             delta  = to.origin - from.origin;

                        if (fabs(delta.z) > BOT_TAKEGEN_LINK_HEIGHT) {
                            continue;
                        }

                        if (running) {
                            if (other.take == t && abs(to.time - from.time) < BOT_TAKEGEN_SAME_TAKE_MS) {
                                continue;
                            }
                            if (!canRun(target, other.sample)
                                || delta.lengthXYSquared() > Square(BOT_TAKEGEN_LINK_DIST)) {
                                continue;
                            }

                            const Vector& va     = source.velocity[i];
                            const Vector& vb     = target.velocity[other.sample];
                            const float   speeds = va.length() * vb.length();

                            if (DotProduct(va, vb) < cosHeading * speeds) {
                                continue;
                            }
                            const float ratio = va.length() / vb.length();
                            if (ratio > BOT_TAKEGEN_SPEED_RATIO || ratio < 1.0f / BOT_TAKEGEN_SPEED_RATIO) {
                                continue;
                            }
                            if (fabs(AngleSubtract(from.yaw, to.yaw)) > BOT_TAKEGEN_LINK_VIEW) {
                                continue;
                            }
                        } else {
                            if (other.take == t || !canStand(target, other.sample)
                                || delta.lengthXYSquared() > Square(BOT_TAKEGEN_STILL_DIST)) {
                                continue;
                            }
                        }

                        // The other take must go on long enough after the switch
                        if (RemainingMs(other) < BOT_TAKEGEN_MIN_PIECE_MS) {
                            continue;
                        }

                        // One link per other take, the closest, so that long pauses at the same spot
                        // do not link every sample to every sample
                        std::vector<Point>& links = source.links[i];
                        const auto          same  = std::find_if(
                            links.begin(), links.end(), [&other](const Point& p) { return p.take == other.take; }
                        );

                        if (same == links.end()) {
                            links.push_back(other);
                        } else if ((m_sources[same->take].take->samples[same->sample].origin - from.origin)
                                       .lengthSquared()
                                   > delta.lengthSquared()) {
                            *same = other;
                        }
                    }
                }
            }
        }
    }
}

size_t BotTakeGenerator::CountLinks() const
{
    size_t count = 0;

    for (const Source& source : m_sources) {
        for (const auto& links : source.links) {
            count += links.size();
        }
    }

    return count;
}

bool BotTakeGenerator::Walk(std::vector<Piece>& pieces)
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);

    pieces.clear();
    if (m_sources.empty()) {
        return false;
    }

    const int target = BOT_TAKEGEN_MIN_MS + (int)(unit(m_random) * (BOT_TAKEGEN_MAX_MS - BOT_TAKEGEN_MIN_MS));

    // Start where a recorded take starts, or where its player starts moving after a pause
    int              take = std::uniform_int_distribution<int>(0, (int)m_sources.size() - 1)(m_random);
    std::vector<int> starts {0};
    {
        const Source& source = m_sources[take];
        for (int i = 1; i < (int)source.still.size(); i++) {
            if (IsPauseEnd(source, i) && RemainingMs({take, i}) >= BOT_TAKEGEN_MIN_PIECE_MS) {
                starts.push_back(i);
            }
        }
    }

    int i       = starts[std::uniform_int_distribution<size_t>(0, starts.size() - 1)(m_random)];
    int first   = i;
    int elapsed = 0;
    // Places already left, so that the take does not switch back and forth at the same spot
    std::vector<Point> left;

    while (true) {
        const Source&      source  = m_sources[take];
        const BotSequence& seq     = *source.take;
        const int          pieceMs = seq.samples[i].time - seq.samples[first].time;
        const int          total   = elapsed + pieceMs;

        if (i >= (int)seq.samples.size() - 1 || (total >= target && source.still[i])
            || total >= target + BOT_TAKEGEN_OVERTIME_MS) {
            pieces.push_back({take, first, i});
            // A last piece cut short right after a switch is left out
            return pieceMs >= BOT_TAKEGEN_MIN_PIECE_MS;
        }

        if (pieceMs >= BOT_TAKEGEN_MIN_PIECE_MS && !source.links[i].empty()
            && unit(m_random) < BOT_TAKEGEN_SWITCH_CHANCE) {
            std::vector<Point> options;

            for (const Point& link : source.links[i]) {
                const auto wasLeft = [&](const Point& p)
                {
                    const BotSequence& other = *m_sources[p.take].take;
                    return p.take == link.take
                        && abs(other.samples[p.sample].time - other.samples[link.sample].time)
                               < BOT_TAKEGEN_MIN_PIECE_MS;
                };

                if (link.take != take && std::none_of(left.begin(), left.end(), wasLeft)) {
                    options.push_back(link);
                }
            }

            if (!options.empty()) {
                const Point next = options[std::uniform_int_distribution<size_t>(0, options.size() - 1)(m_random)];

                pieces.push_back({take, first, i});
                left.push_back({take, i});
                elapsed = total;
                take    = next.take;
                // The sample of the other take stands in for the last one of this take
                i     = next.sample + 1;
                first = i;
                continue;
            }
        }

        i++;
    }
}

bool BotTakeGenerator::IsJoinClear(const Vector& from, const Vector& to) const
{
    // Raised by a step, so that stairs and slopes do not block it
    const Vector  mins(MINS_X, MINS_Y, MINS_Z);
    const Vector  maxs(MAXS_X, MAXS_Y, MAXS_Z - STEPSIZE);
    const Vector  rise(0, 0, STEPSIZE);
    const trace_t trace = G_Trace(
        from + rise, mins, maxs, to + rise, NULL, BOT_TAKEGEN_TRACE_MASK, false, "BotTakeGenerator::IsJoinClear"
    );

    return !trace.startsolid && !trace.allsolid && trace.fraction == 1.0f;
}

bool BotTakeGenerator::Build(const std::vector<Piece>& pieces, BotSequence& take) const
{
    take.samples.clear();

    for (size_t n = 0; n < pieces.size(); n++) {
        const Piece&       piece  = pieces[n];
        const BotSequence& source = *m_sources[piece.take].take;

        Vector offset      = vec_zero;
        float  yawOffset   = 0.0f;
        float  pitchOffset = 0.0f;
        int    timeBase    = -source.samples[piece.first].time;
        int    blendStart  = source.samples[piece.first].time;

        if (n) {
            // The sample before the piece is where the previous piece ended: join them there
            const BotSequenceSample& joint = source.samples[piece.first - 1];
            const BotSequenceSample& last  = take.samples.back();

            offset      = last.origin - joint.origin;
            yawOffset   = AngleSubtract(last.yaw, joint.yaw);
            pitchOffset = last.pitch - joint.pitch;
            timeBase    = last.time - joint.time;
            blendStart  = joint.time;
        }

        const float yawBlendMs = Q_max(BOT_TAKEGEN_BLEND_MS, fabs(yawOffset) * BOT_TAKEGEN_BLEND_MS_PER_DEG);
        bool        blending   = n > 0;

        for (int k = piece.first; k <= piece.last; k++) {
            BotSequenceSample sample = source.samples[k];
            const float       since  = sample.time - blendStart;
            const float       w      = n ? 1.0f - Smoothstep(since / BOT_TAKEGEN_BLEND_MS) : 0.0f;
            const float       wv     = n ? 1.0f - Smoothstep(since / yawBlendMs) : 0.0f;

            sample.time = sample.time + timeBase;
            sample.origin += offset * w;
            sample.yaw   = AngleNormalize360(sample.yaw + yawOffset * wv);
            sample.pitch = Q_clamp_float(sample.pitch + pitchOffset * wv, -89.0f, 89.0f);
            TurnKeys(sample, -yawOffset * wv);

            // Up to the first sample that is back on the recorded track
            if (blending && !IsJoinClear(take.samples.back().origin, sample.origin)) {
                return false;
            }
            blending = w > 0.0f;

            take.samples.push_back(sample);
        }
    }

    const BotSequence& first = *m_sources[pieces.front().take].take;
    take.map                 = first.map;
    take.team                = first.team;
    take.weapon              = first.weapon;
    take.interval            = first.interval;
    return take.samples.size() >= 2;
}

void BotTakeGenerator::TurnKeys(BotSequenceSample& sample, float degrees)
{
    // The view turned by -degrees: turn the keys the other way so that they still push the same way
    const float forward = sample.forwardmove;
    const float left    = -sample.rightmove;
    const float size    = Q_max(fabs(forward), fabs(left));

    if (!size || !degrees) {
        return;
    }

    const float rad = DEG2RAD(degrees);
    const float f   = forward * cosf(rad) - left * sinf(rad);
    const float l   = forward * sinf(rad) + left * cosf(rad);
    const float len = sqrtf(f * f + l * l);

    // Scaled so that the larger key is as pressed as before, which keeps the direction
    const float scale = size / Q_max(fabs(f), fabs(l));

    sample.forwardmove = Q_clamp_int(lroundf(f * scale), -127, 127);
    sample.rightmove   = Q_clamp_int(lroundf(-l * scale), -127, 127);
}

BotTakeGenerator::Outline BotTakeGenerator::MakeOutline(const BotSequence& take)
{
    // Spread by distance travelled, so that pauses do not change the outline of a route
    std::vector<float> travelled {0.0f};

    for (size_t i = 1; i < take.samples.size(); i++) {
        travelled.push_back(travelled.back() + (take.samples[i].origin - take.samples[i - 1].origin).length());
    }

    Outline outline;
    size_t  k = 0;

    for (int i = 0; i < BOT_TAKEGEN_OUTLINE_POINTS; i++) {
        const float at = travelled.back() * i / (BOT_TAKEGEN_OUTLINE_POINTS - 1);

        while (k + 1 < travelled.size() && travelled[k + 1] < at) {
            k++;
        }
        if (k + 1 >= travelled.size()) {
            outline.push_back(take.samples.back().origin);
            continue;
        }

        const float span = travelled[k + 1] - travelled[k];
        const float f    = span > 0.0f ? (at - travelled[k]) / span : 0.0f;
        outline.push_back(take.samples[k].origin + (take.samples[k + 1].origin - take.samples[k].origin) * f);
    }

    return outline;
}

float BotTakeGenerator::TravelXY(const BotSequence& take)
{
    float travel = 0.0f;

    for (size_t i = 1; i < take.samples.size(); i++) {
        travel += (take.samples[i].origin - take.samples[i - 1].origin).lengthXY();
    }

    return travel;
}

float BotTakeGenerator::OutlineDistance(const Outline& a, const Outline& b)
{
    const size_t count = Q_min(a.size(), b.size());
    float        sum   = 0.0f;

    for (size_t i = 0; i < count; i++) {
        sum += (a[i] - b[i]).length();
    }

    return count ? sum / count : 0.0f;
}

bool BotTakeGenerator::IsNew(const BotSequence& take, Outline& outline) const
{
    outline = MakeOutline(take);

    for (const Outline& other : m_existing) {
        if (OutlineDistance(outline, other) < BOT_TAKEGEN_SAME_OUTLINE) {
            return false;
        }
    }

    // Splicing two takes that run side by side along the same corridor makes nothing new
    for (const Source& source : m_sources) {
        int along = 0;

        for (const Vector& point : outline) {
            const bool near = std::any_of(
                source.take->samples.begin(),
                source.take->samples.end(),
                [&point](const BotSequenceSample& s)
                { return (s.origin - point).lengthSquared() < Square(BOT_TAKEGEN_ALONG_DIST); }
            );
            along += near;
        }

        if (along > BOT_TAKEGEN_ALONG_SHARE * BOT_TAKEGEN_OUTLINE_POINTS) {
            return false;
        }
    }

    return true;
}

bool BotTakeGenerator::Generate(BotSequence& take, size_t maxSamples, int maxMs, str& description)
{
    std::vector<Piece> pieces;

    for (int attempt = 0; attempt < BOT_TAKEGEN_WALKS_PER_TAKE; attempt++) {
        if (!Walk(pieces) || pieces.size() < 2) {
            continue;
        }

        int total   = 0;
        int longest = 0;
        for (const Piece& piece : pieces) {
            const BotSequence& source = *m_sources[piece.take].take;
            const int          length = source.samples[piece.last].time - source.samples[piece.first].time;

            total += length;
            longest = Q_max(longest, length);
        }
        if (total < BOT_TAKEGEN_SHORTEST_MS || longest > BOT_TAKEGEN_MAX_PIECE * total) {
            continue;
        }

        Outline outline;
        if (!Build(pieces, take) || take.samples.size() > maxSamples || take.Duration() > maxMs
            || take.Duration() < BOT_TAKEGEN_SHORTEST_MS || TravelXY(take) < BOT_TAKEGEN_MIN_TRAVEL
            || !IsNew(take, outline)) {
            continue;
        }

        m_existing.push_back(std::move(outline));

        description = "";
        for (const Piece& piece : pieces) {
            const BotSequence& source = *m_sources[piece.take].take;

            if (description.length()) {
                description += " + ";
            }
            description +=
                va("%s %.1f-%.1f s",
                   source.name.c_str(),
                   source.samples[piece.first].time / 1000.0f,
                   source.samples[piece.last].time / 1000.0f);
        }
        return true;
    }

    return false;
}
