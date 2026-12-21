#pragma once

class Player;
class Vector;

namespace BotCover
{
    enum class Result {
        Found,
        None,
        Deferred
    };

    // The threat is a remembered aim point. No contact entity or live enemy state is needed.
    Result Find(Player& player, const Vector& threat, Vector& goal, bool& crouch, unsigned offset = 0);
    Result Recheck(Player& player, const Vector& threat, const Vector& goal, bool crouch);

    // A low wall allows standing up. A full-height shelter requires a clear
    // lean to the preferred side or the opposite one. Does not authorize fire.
    Result Peek(Player& player, const Vector& threat, bool crouch, int& lean);

    // Check both heights in the same stance. A rail obscuring the head alone
    // and a low wall shielding just the torso are both insufficient.
    template<typename Probe>
    bool Protected(Probe& probe, bool crouch)
    {
        return probe.Hidden(crouch, true) && probe.Hidden(crouch, false);
    }

    template<typename Probe>
    Result EvaluatePeek(Probe& probe, bool crouch, int& lean)
    {
        // Two protection rays, standing clearance and either one sight ray
        // or a head sweep and a sight ray for each side.
        if (!probe.Reserve(crouch ? 4 : 7)) {
            return Result::Deferred;
        }
        if (!Protected(probe, crouch) || !probe.CanStand()) {
            return Result::None;
        }
        int side = crouch ? 0 : (lean < 0 ? -1 : 1);
        if (!probe.CanLook(side)) {
            if (crouch || !probe.CanLook(-side)) {
                return Result::None;
            }
            side = -side;
        }
        lean = side;
        return Result::Found;
    }

    template<typename Probe>
    Result Evaluate(Probe& probe, bool& crouch)
    {
        // At most four hull traces (sweep, two supports and landing) and
        // four sight lines. Never interpret a partial test as an obstruction.
        if (!probe.Reserve(8)) {
            return Result::Deferred;
        }
        if (!probe.Reachable()) {
            return Result::None;
        }
        if (Protected(probe, false)) {
            crouch = false;
        } else if (Protected(probe, true)) {
            crouch = true;
        } else {
            return Result::None;
        }
        return Result::Found;
    }
} // namespace BotCover
