#pragma once
#include "playerbot_combat_model.h"

namespace BotLearn
{
    // Sustained leaning and sidestepping between gestures. Alternates leaning, strafing and neither in the proportions,
    // durations and directions of the recorded player.
    class Posture
    {
        int      lean = 0, strafe = 0; // -1 left, 1 right
        int      until = 0, last = -1, leanedAt = -1, side = 0;
        uint32_t family = 0;
        float    angle  = 0;
        int      since  = -1;
        bool     travel = false;

    public:
        // Keeps the current posture until it ends, then chooses another. False when the model has too little evidence.
        // While travelling, a strafe turns the view away from the path instead of leaving it.
        bool Advance(const Model& model, const Key& key, int now, uint32_t& seed, bool travelling = false);
        // No room to lean. Stay upright until the next choice.
        void Straighten() { lean = 0; }

        int Lean() const { return lean; }

        int Strafe() const { return strafe; }

        // Degrees between the view and the direction of travel, positive to the left.
        float Glide() const { return angle; }

        bool Fresh(int now) const { return since == now; }

        void MirrorGlide() { angle = -angle; }

        void EndGlide() { angle = 0; }

        // Advance has run recently. A posture left alone for longer has lapsed.
        bool Current(int now) const { return last >= 0 && now >= last && now - last <= 200; }

        bool Leaning(int now) const { return lean && Current(now); }

        // Another movement would break off a lean or a diagonal run.
        bool Busy(int now) const { return (lean || angle) && Current(now); }
    };

    // Moves the view smoothly to a diagonal. When the path bends towards the view, the view stays where it is and the
    // body turns under it, as when a player looks into a corner before rounding it.
    class GlideView
    {
        float offset = 0, spent = 0, goal = 0, path = 0;
        int   last = -1;

    public:
        // Degrees to add to the path direction.
        float Advance(float wanted, float pathYaw, int now);
    };
} // namespace BotLearn
