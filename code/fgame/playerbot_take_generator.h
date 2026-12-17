// playerbot_take_generator.h: New takes spliced from recorded ones, where their tracks meet

#pragma once

#include "g_local.h"
#include "playerbot_sequence.h"

#include <memory>
#include <random>
#include <vector>

/**
 * @brief Makes new takes out of the recorded takes of one map.
 *
 * A new take follows a recorded take, then switches to another one where both players ran the same way
 * at the same spot, or where both stood still, and so on. The switch is blended over half a second,
 * and a player hull is traced along the blend so that it cannot go through a wall. Every step of
 * the result was played by a person, only the joins are made up.
 */
class BotTakeGenerator
{
public:
    // sources: the recorded takes. others: takes to stay different from, such as earlier generated ones.
    BotTakeGenerator(
        const std::vector<std::shared_ptr<const BotSequence>>& sources,
        const std::vector<std::shared_ptr<const BotSequence>>& others,
        unsigned int                                           seed
    );

    size_t CountLinks() const;

    // Points spread by distance over the track of a take, to compare takes with each other
    using Outline = std::vector<Vector>;
    static Outline MakeOutline(const BotSequence& take);
    // Average distance between the points of two outlines
    static float OutlineDistance(const Outline& a, const Outline& b);

    // Fills take with a new take that is not too close to the sources, the others, or the takes made
    // before, and within the limits of a take file. description tells which pieces it is made of.
    // False when no new take was found.
    bool Generate(BotSequence& take, size_t maxSamples, int maxMs, str& description);

private:
    struct Point {
        int take   = 0;
        int sample = 0;
    };

    struct Piece {
        int take  = 0;
        int first = 0;
        int last  = 0;
    };


    struct Source {
        std::shared_ptr<const BotSequence> take;
        std::vector<Vector>                velocity; // Horizontal velocity arriving at each sample
        std::vector<std::vector<Point>>    links;    // Points this sample can switch to
        std::vector<bool>                  still;    // The player stands still around this sample
    };

    void FindLinks();
    bool IsStill(const Source& source, int sample) const;
    bool IsPauseEnd(const Source& source, int sample) const;
    bool IsJumpPending(const Source& source, int sample) const;
    int  RemainingMs(const Point& point) const;

    bool Walk(std::vector<Piece>& pieces);
    bool Build(const std::vector<Piece>& pieces, BotSequence& take) const;
    bool IsJoinClear(const Vector& from, const Vector& to) const;
    bool IsNew(const BotSequence& take, Outline& outline) const;

    static void    TurnKeys(BotSequenceSample& sample, float degrees);
    static float   TravelXY(const BotSequence& take);

private:
    std::vector<Source>  m_sources;
    std::vector<Outline> m_existing; // Outlines of the sources, the others and the takes made so far
    std::mt19937         m_random;
};
