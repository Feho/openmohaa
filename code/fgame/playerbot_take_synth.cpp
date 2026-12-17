// playerbot_take_synth.cpp: Takes made on routes that nobody recorded, moving like the recorded players

#include "playerbot_take_synth.h"

#include <algorithm>
#include <cmath>

// Length of a piece, and time between the starts of two pieces cut from the same take
static constexpr int BOT_SYNTH_PIECE_MS      = 3000;
static constexpr int BOT_SYNTH_PIECE_STEP_MS = 1000;
// The running direction is measured over this distance, and kept while the player stands
static constexpr float BOT_SYNTH_HEADING_DIST = 24.0f;
static constexpr float BOT_SYNTH_HEADING_MIN  = 8.0f;
// A step that travels less than this is a step standing still
static constexpr float BOT_SYNTH_MOVING_STEP = 3.0f;
// The route direction is measured this far on each side of a point
static constexpr float BOT_SYNTH_ROUTE_HALF = 32.0f;

// Pieces compared for each place on the route. They move as much as one drawn at random, so that
// stops are as frequent as in the takes. More pieces fit the route better but stop more often.
static constexpr int   BOT_SYNTH_CANDIDATES       = 16;
static constexpr float BOT_SYNTH_SAME_MOVING      = 0.1f;
static constexpr int   BOT_SYNTH_COMPARE_STEP     = 6;    // Steps between two compared points
static constexpr float BOT_SYNTH_VIEW_COST        = 0.2f; // Per degree the view would jump between pieces
static constexpr float BOT_SYNTH_MIN_PIECE_TRAVEL = 1.0f;
static constexpr float BOT_SYNTH_END_MARGIN       = 32.0f;
// The view correction is spread over the turns of the view, a little also over its holds
static constexpr float BOT_SYNTH_HOLD_SHARE = 0.05f;

static constexpr int   BOT_SYNTH_MAX_MS    = 25000;
static constexpr int   BOT_SYNTH_MIN_MS    = 8000;
static constexpr float BOT_SYNTH_MIN_ROUTE = 512.0f;
static constexpr float BOT_SYNTH_KEY_SHARE = 0.38f;
static constexpr int   BOT_SYNTH_KEY       = 127;

// The view stops on something closer than this: a wall, a corner
static constexpr float BOT_SYNTH_OPEN_DIST = 128.0f;
static constexpr float BOT_SYNTH_FAR_DIST  = 1024.0f;
// A blocked hold is only turned when this much open space is near: glancing at a close corner is fine,
// staring at a wall with the room behind is not
static constexpr float BOT_SYNTH_OPEN_AREA = 512.0f;
// The view holds while it turns slower than this, for at least this time
static constexpr float BOT_SYNTH_HOLD_SPEED = 40.0f; // Degrees per second
static constexpr int   BOT_SYNTH_HOLD_MS    = 250;
// Turns tried to open a blocked hold, and how much a larger turn costs against a farther view
static constexpr float BOT_SYNTH_OPEN_STEP      = 15.0f;
static constexpr float BOT_SYNTH_OPEN_MAX       = 90.0f;
static constexpr float BOT_SYNTH_OPEN_TURN_COST = 0.5f; // Per 90 degrees, against 1 for the farthest view

namespace
{
    /**
 * @brief A route by distance along it.
 */
    class Route
    {
    public:
        explicit Route(const std::vector<Vector>& points)
            : m_points(points)
        {
            m_travelled.push_back(0.0f);
            for (size_t i = 1; i < m_points.size(); i++) {
                m_travelled.push_back(m_travelled.back() + (m_points[i] - m_points[i - 1]).lengthXY());
            }
        }

        float Length() const { return m_travelled.back(); }

        Vector At(float x) const
        {
            x = Q_clamp_float(x, 0.0f, Length());

            const auto   it   = std::upper_bound(m_travelled.begin(), m_travelled.end(), x);
            const size_t i    = Q_min((size_t)(it - m_travelled.begin()), m_points.size() - 1) - 1;
            const float  span = m_travelled[i + 1] - m_travelled[i];
            const float  f    = span > 0.0f ? (x - m_travelled[i]) / span : 0.0f;

            return m_points[i] + (m_points[i + 1] - m_points[i]) * f;
        }

        float HeadingAt(float x) const
        {
            const Vector delta = At(x + BOT_SYNTH_ROUTE_HALF) - At(x - BOT_SYNTH_ROUTE_HALF);
            return RAD2DEG(atan2f(delta.y, delta.x));
        }

    private:
        std::vector<Vector> m_points;
        std::vector<float>  m_travelled;
    };
} // namespace

void BotTakeStyle::Build(const std::vector<std::shared_ptr<const BotSequence>>& takes)
{
    m_pieces.clear();

    for (const auto& take : takes) {
        AddTake(*take);
    }
}

size_t BotTakeStyle::NumPieces() const
{
    return m_pieces.size();
}

void BotTakeStyle::AddTake(const BotSequence& take)
{
    const std::vector<BotSequenceSample>& samples = take.samples;
    const size_t                          count   = samples.size();

    if (count < 2) {
        return;
    }

    // Running direction at each sample: toward where the player is a little later
    std::vector<float> heading(count, 0.0f);
    bool               known      = false;
    size_t             firstKnown = count;

    for (size_t i = 0; i < count; i++) {
        size_t j = i;
        while (j + 1 < count && (samples[j].origin - samples[i].origin).lengthXY() < BOT_SYNTH_HEADING_DIST) {
            j++;
        }

        const Vector delta = samples[j].origin - samples[i].origin;
        if (delta.lengthXY() > BOT_SYNTH_HEADING_MIN) {
            heading[i] = RAD2DEG(atan2f(delta.y, delta.x));
            if (!known) {
                firstKnown = i;
            }
            known = true;
        } else if (i) {
            heading[i] = heading[i - 1];
        }
    }

    if (!known) {
        return;
    }
    for (size_t i = 0; i < firstKnown; i++) {
        heading[i] = heading[firstKnown];
    }

    for (size_t a = 0; a + 1 < count; a++) {
        if (a && samples[a].time < samples[a - 1].time + BOT_SYNTH_PIECE_STEP_MS
            && (samples[a].time / BOT_SYNTH_PIECE_STEP_MS) == (samples[a - 1].time / BOT_SYNTH_PIECE_STEP_MS)) {
            continue;
        }

        Piece  piece;
        float  turn      = 0.0f;
        float  yaw       = 0.0f;
        float  travelled = 0.0f;
        int    moving    = 0;
        bool   grounded  = samples[a].onGround;
        size_t b         = a + 1;

        for (; b < count && samples[b].time - samples[a].time <= BOT_SYNTH_PIECE_MS; b++) {
            const BotSequenceSample& from = samples[b - 1];
            const BotSequenceSample& to   = samples[b];
            Step                     step;

            grounded &= to.onGround;
            turn += AngleSubtract(heading[b], heading[b - 1]);
            yaw += AngleSubtract(to.yaw, from.yaw);

            step.time     = to.time - from.time;
            step.distance = (to.origin - from.origin).lengthXY();
            travelled += step.distance;
            step.travelled = travelled;
            step.turn      = turn;
            step.yaw       = yaw;
            step.pitch     = to.pitch;
            step.lean      = to.lean;
            step.stance    = to.stance;
            step.run       = to.run;
            moving += step.distance > BOT_SYNTH_MOVING_STEP;
            piece.steps.push_back(step);
        }

        if (b >= count || !grounded || piece.steps.empty() || travelled < BOT_SYNTH_MIN_PIECE_TRAVEL) {
            continue;
        }

        piece.startView = AngleSubtract(samples[a + 1].yaw, heading[a + 1]);
        piece.endView   = AngleSubtract(samples[b - 1].yaw, heading[b - 1]);
        piece.moving    = (float)moving / piece.steps.size();
        m_pieces.push_back(std::move(piece));
    }
}

bool BotTakeStyle::Synthesize(
    const std::vector<Vector>& points, std::mt19937& random, const ViewDistance& viewDistance, BotSequence& take
) const
{
    take.samples.clear();

    if (points.size() < 2 || m_pieces.empty()) {
        return false;
    }

    const Route route(points);
    if (route.Length() < BOT_SYNTH_MIN_ROUTE) {
        return false;
    }

    std::uniform_int_distribution<size_t> anyPiece(0, m_pieces.size() - 1);

    float x       = 0.0f;
    int   time    = 0;
    float view    = 0.0f; // View relative to the route direction, where the last piece ended
    bool  started = false;

    BotSequenceSample first;
    first.origin = route.At(0);

    while (x < route.Length() - 1.0f && time < BOT_SYNTH_MAX_MS) {
        // Draw a piece for how much it moves, then fit the route among pieces that move as much
        const float  moving   = m_pieces[anyPiece(random)].moving;
        const Piece *best     = nullptr;
        float        bestCost = 0.0f;

        for (int tries = 0, found = 0; tries < BOT_SYNTH_CANDIDATES * 20 && found < BOT_SYNTH_CANDIDATES; tries++) {
            const Piece& piece = m_pieces[anyPiece(random)];

            if (fabs(piece.moving - moving) >= BOT_SYNTH_SAME_MOVING
                || x + piece.steps.back().travelled > route.Length() + BOT_SYNTH_END_MARGIN) {
                continue;
            }
            found++;

            const float startHeading = route.HeadingAt(x + piece.steps.front().travelled);
            float       cost         = 0.0f;
            float       routeTurn    = 0.0f;
            float       lastHeading  = startHeading;
            int         compared     = 0;

            for (size_t k = 0; k < piece.steps.size(); k += BOT_SYNTH_COMPARE_STEP) {
                const float heading = route.HeadingAt(x + piece.steps[k].travelled);

                routeTurn += AngleSubtract(heading, lastHeading);
                lastHeading = heading;
                cost += fabs(routeTurn - (piece.steps[k].turn - piece.steps.front().turn));
                compared++;
            }
            cost /= compared;
            if (started) {
                cost += BOT_SYNTH_VIEW_COST * fabs(AngleSubtract(piece.startView, view));
            }

            if (!best || cost < bestCost) {
                best     = &piece;
                bestCost = cost;
            }
        }

        if (!best) {
            break;
        }

        if (!started) {
            first.yaw   = AngleNormalize360(route.HeadingAt(0) + best->startView);
            first.pitch = best->steps.front().pitch;
            take.samples.push_back(first);
            started = true;
        }

        // The view keeps the turns and holds of the piece, from where it is now. The gap to where the
        // player looked relative to the route at the end is hidden in the turns of the piece.
        const float startYaw  = take.samples.back().yaw;
        const float endX      = Q_min(x + best->steps.back().travelled, route.Length());
        const float endTarget = route.HeadingAt(endX) + best->endView;
        const float drift     = AngleSubtract(endTarget, startYaw + best->steps.back().yaw);

        float weightSum = 0.0f;
        float lastYaw   = 0.0f;
        for (const Step& step : best->steps) {
            weightSum += fabs(step.yaw - lastYaw) + BOT_SYNTH_HOLD_SHARE;
            lastYaw = step.yaw;
        }

        float weight = 0.0f;
        lastYaw      = 0.0f;
        for (const Step& step : best->steps) {
            BotSequenceSample sample;

            weight += fabs(step.yaw - lastYaw) + BOT_SYNTH_HOLD_SHARE;
            lastYaw = step.yaw;

            x = Q_min(x + step.distance, route.Length());
            time += step.time;

            sample.time     = time;
            sample.origin   = route.At(x);
            sample.yaw      = AngleNormalize360(startYaw + step.yaw + drift * weight / weightSum);
            sample.pitch    = step.pitch;
            sample.lean     = step.lean;
            sample.stance   = step.stance;
            sample.run      = step.run;
            sample.onGround = true;
            take.samples.push_back(sample);

            if (x >= route.Length()) {
                break;
            }
        }

        view = AngleSubtract(take.samples.back().yaw, route.HeadingAt(x));
    }

    if (take.Duration() < BOT_SYNTH_MIN_MS) {
        take.samples.clear();
        return false;
    }

    OpenView(take, viewDistance);

    // Keys that push the way the take goes, seen from the view
    for (size_t i = 0; i < take.samples.size(); i++) {
        BotSequenceSample& sample = take.samples[i];
        const Vector       delta =
            take.samples[Q_min(i + 1, take.samples.size() - 1)].origin - take.samples[i ? i - 1 : 0].origin;

        sample.forwardmove = sample.rightmove = sample.upmove = 0;
        if (delta.lengthXY() < BOT_SYNTH_MOVING_STEP) {
            continue;
        }

        const float angle   = DEG2RAD(RAD2DEG(atan2f(delta.y, delta.x)) - sample.yaw);
        const float forward = cosf(angle);
        const float right   = -sinf(angle);

        sample.forwardmove = forward > BOT_SYNTH_KEY_SHARE  ? BOT_SYNTH_KEY
                           : forward < -BOT_SYNTH_KEY_SHARE ? -BOT_SYNTH_KEY
                                                            : 0;
        sample.rightmove   = right > BOT_SYNTH_KEY_SHARE  ? BOT_SYNTH_KEY
                           : right < -BOT_SYNTH_KEY_SHARE ? -BOT_SYNTH_KEY
                                                          : 0;
    }

    return true;
}

Vector BotTakeStyle::Eyes(const BotSequenceSample& sample)
{
    const float height = sample.stance == BotSequenceStance::Stand  ? DEFAULT_VIEWHEIGHT
                       : sample.stance == BotSequenceStance::Crouch ? CROUCH_VIEWHEIGHT
                                                                    : PRONE_VIEWHEIGHT;
    return sample.origin + Vector(0, 0, height);
}

float BotTakeStyle::BlockedShare(const BotSequence& take, const ViewDistance& viewDistance)
{
    int blocked = 0;

    for (const BotSequenceSample& sample : take.samples) {
        blocked += viewDistance(Eyes(sample), sample.yaw) < BOT_SYNTH_OPEN_DIST;
    }

    return take.samples.empty() ? 0.0f : (float)blocked / take.samples.size();
}

/*
 * The view of a piece was right where it was recorded, not on this route, so it may stare at a wall
 * while the room is open behind. Each blocked hold of the view is turned toward the farthest view
 * nearby, and the turns between holds are stretched to get there, as a player would turn further.
 */
void BotTakeStyle::OpenView(BotSequence& take, const ViewDistance& viewDistance)
{
    std::vector<BotSequenceSample>& samples = take.samples;
    const size_t                    count   = samples.size();

    struct Hold {
        size_t first  = 0;
        size_t last   = 0;
        float  offset = 0.0f;
    };

    const auto holding = [&samples](size_t k)
    {
        const int dt = samples[k].time - samples[k - 1].time;
        return fabs(AngleSubtract(samples[k].yaw, samples[k - 1].yaw)) * 1000.0f <= BOT_SYNTH_HOLD_SPEED * Q_max(dt, 1);
    };

    std::vector<Hold> holds;
    for (size_t i = 1; i < count;) {
        if (!holding(i)) {
            i++;
            continue;
        }

        size_t last = i;
        while (last + 1 < count && holding(last + 1)) {
            last++;
        }

        if (samples[last].time - samples[i - 1].time >= BOT_SYNTH_HOLD_MS) {
            holds.push_back({i - 1, last, 0.0f});
        }
        i = last + 1;
    }

    if (holds.empty()) {
        return;
    }

    // The nearest view along a hold, from its start, middle and end
    const auto holdDistance = [&](const Hold& hold, float offset)
    {
        const size_t points[] = {hold.first, (hold.first + hold.last) / 2, hold.last};
        float        nearest  = BOT_SYNTH_FAR_DIST;

        for (size_t k : points) {
            nearest = Q_min(nearest, viewDistance(Eyes(samples[k]), samples[k].yaw + offset));
        }
        return nearest;
    };

    for (Hold& hold : holds) {
        if (holdDistance(hold, 0.0f) >= BOT_SYNTH_OPEN_DIST) {
            continue;
        }

        float bestScore = -1.0f;
        for (float turn = BOT_SYNTH_OPEN_STEP; turn <= BOT_SYNTH_OPEN_MAX; turn += BOT_SYNTH_OPEN_STEP) {
            for (float offset : {turn, -turn}) {
                const float distance = holdDistance(hold, offset);

                if (distance < BOT_SYNTH_OPEN_AREA) {
                    continue;
                }

                const float score = distance / BOT_SYNTH_FAR_DIST - BOT_SYNTH_OPEN_TURN_COST * turn / 90.0f;
                if (score > bestScore) {
                    bestScore   = score;
                    hold.offset = offset;
                }
            }
        }
    }

    // Holds keep their offset, the turns between them go from one offset to the next
    size_t next = 0;
    for (size_t i = 0; i < count; i++) {
        while (next < holds.size() && holds[next].last < i) {
            next++;
        }

        float offset;
        if (next >= holds.size()) {
            offset = holds.back().offset;
        } else if (i >= holds[next].first || !next) {
            offset = holds[next].offset;
        } else {
            const Hold& from = holds[next - 1];
            const Hold& to   = holds[next];
            const float span = samples[to.first].time - samples[from.last].time;
            const float f    = span > 0.0f ? (samples[i].time - samples[from.last].time) / span : 1.0f;

            offset = from.offset + (to.offset - from.offset) * f;
        }

        samples[i].yaw = AngleNormalize360(samples[i].yaw + offset);
    }
}
