// playerbot_take_synth.h: Takes made on routes that nobody recorded, moving like the recorded players

#pragma once

#include "g_local.h"
#include "playerbot_sequence.h"

#include <functional>
#include <memory>
#include <random>
#include <vector>

/**
 * @brief How recorded players move, cut from their takes in pieces of 3 seconds.
 *
 * A piece keeps, step by step, how far the player went, how the view turned, the pitch, lean, stance
 * and run key, and how the running direction turned. A new take lays pieces along a route, choosing
 * those whose running direction turns like the route does. The positions come from the route only,
 * so the take goes nowhere a bot could not walk.
 */
class BotTakeStyle
{
public:
    // How far the view goes from the eyes toward a yaw, up to a limit
    using ViewDistance = std::function<float(const Vector& eyes, float yaw)>;

    void   Build(const std::vector<std::shared_ptr<const BotSequence>>& takes);
    size_t NumPieces() const;

    // route: points walked by a bot, on the ground, a few units apart. False when the route is too short.
    // The view, copied from other places, is turned away from walls it would stare at.
    bool Synthesize(
        const std::vector<Vector>& route, std::mt19937& random, const ViewDistance& viewDistance, BotSequence& take
    ) const;

    // Share of the time the view of a take stops on something closer than the open distance
    static float BlockedShare(const BotSequence& take, const ViewDistance& viewDistance);

private:
    struct Step {
        int               time      = 0;    // Milliseconds since the previous step
        float             distance  = 0.0f; // Travelled since the previous step
        float             travelled = 0.0f; // Since the start of the piece
        float             turn      = 0.0f; // Running direction, relative to the start of the piece
        float             yaw       = 0.0f; // View, relative to the start of the piece
        float             pitch     = 0.0f;
        int               lean      = 0;
        BotSequenceStance stance    = BotSequenceStance::Stand;
        bool              run       = true;
    };

    struct Piece {
        std::vector<Step> steps;
        float             startView = 0.0f; // View relative to the running direction, first step
        float             endView   = 0.0f; // Same, last step
        float             moving    = 0.0f; // Share of the steps where the player moves
    };

    void AddTake(const BotSequence& take);

    static Vector Eyes(const BotSequenceSample& sample);
    static void   OpenView(BotSequence& take, const ViewDistance& viewDistance);

private:
    std::vector<Piece> m_pieces;
};
