#pragma once
#include "playerbot_combat_clips.h"
#include "playerbot_places.h"
#include "playerbot_pace.h"
#include <map>
#include <optional>
#include <tuple>

namespace BotLearn
{
    constexpr size_t MaxBuckets = 4096, MaxStyles = 8;
    enum class Phase : uint8_t {
        Travel,
        Wait,
        Approach,
        Exposure,
        Acquire,
        Engage,
        Evade,
        Lost,
        Cover,
        Reengage,
        Resolve,
        Recovery,
        Investigate,
        Stairs,
        Arrival,
        Check,
        Count
    };
    enum class Action : uint8_t {
        None,
        Hold,
        Advance,
        Retreat,
        Strafe,
        Turn,
        Jump,
        Duck,
        Lean,
        Fire,
        Reload,
        Switch,
        Count
    };
    constexpr size_t Actions = size_t(Action::Count);

    template<typename... T>
    constexpr uint32_t Mask(T... actions)
    {
        return ((1u << unsigned(actions)) | ...);
    }

    using Histogram = std::array<float, Actions>;
    using Traits    = std::array<float, 8>;

    struct Key {
        uint32_t family = 0, weapon = 0;
        Phase    phase    = Phase::Travel;
        Action   previous = Action::None, history = Action::None;
        uint8_t  range = 0, pressure = 0, style = 0;
        bool     operator==(const Key&) const = default;

        bool operator<(const Key& other) const
        {
            return std::tie(family, weapon, phase, previous, history, range, pressure, style) < std::tie(
                       other.family,
                       other.weapon,
                       other.phase,
                       other.previous,
                       other.history,
                       other.range,
                       other.pressure,
                       other.style
                   );
        }
    };

    struct Observation {
        Key    key;
        Action action;
        float  quality;
        bool   versusBot;
        Traits traits;
        size_t record = 0, focus = 0;
        Pace   pace = Pace::Generic;
    };

    std::vector<Observation> ExtractEpisodes(const BotCapture::Window& window);

    struct Bucket {
        Histogram total {}, recent {};
        float     squares = 0, quality = 0, bots = 0;
        uint32_t  sessions = 0;
    };

    struct Cluster {
        Traits   mean {};
        uint32_t sessions = 0;
    };

    struct Estimate {
        Histogram probability {};
        float     support = 0, confidence = 0;
    };

    struct Model {
        uint64_t                 rules = 0, generation = 0, elapsed = 0;
        std::map<Key, Bucket>    buckets;
        std::vector<Cluster>     styles;
        Library                  gestures;
        Places                   places;
        std::array<PaceStats, 2> pace {}; // patrol, investigation

        void     Decay(uint64_t ms);
        Estimate Query(Key key) const;
        // Mass of wanted actions without a usable example moves to the wanted actions that have one.
        Action SampleTransition(Key key, float gate, float draw, uint32_t wanted = 0, uint32_t usable = 0) const;
        std::optional<Traits> SampleStyle(float draw) const;
    };

    class Learner
    {
        struct Pending {
            Histogram counts {};
            float     weight = 0, quality = 0, squares = 0, bots = 0;
            float     used         = 0;
            unsigned  observations = 0, gestures = 0;
        };

        struct Session {
            PlaceSession            places;
            std::array<unsigned, 2> paceSamples {};
            std::map<Key, Pending>  pending;
            Traits                  traits {};
            float                   weight = 0;
        };

        std::map<uint64_t, Session> sessions;
        std::vector<Cluster>        provisional;
        void                        Flush(Session& session);

    public:
        Model    candidate;
        uint64_t accepted = 0, skipped = 0;

        void Accumulate(const BotCapture::Window& window);
        bool Disconnect(uint64_t session);
        void Merge(uint64_t ms);
    };

    std::string Encode(const Model& model);
    bool        Decode(std::string_view bytes, uint64_t rules, Model& result);
} // namespace BotLearn
