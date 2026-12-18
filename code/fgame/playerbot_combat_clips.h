#pragma once
#include "playerbot_combat_record.h"
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <string_view>

class Player;
class BotMovement;

namespace BotLearn
{
    enum class Phase : uint8_t;
    enum class Action : uint8_t;
    struct Observation;

    struct Stratum {
        Action   action {};
        Phase    phase {};
        uint32_t family                           = 0;
        bool     operator==(const Stratum&) const = default;

        bool operator<(const Stratum& b) const
        {
            return std::tie(action, phase, family) < std::tie(b.action, b.phase, b.family);
        }
    };

    struct Features {
        enum {
            Health  = 1,
            Ammo    = 2,
            Range   = 4,
            Bearing = 8
        };

        uint8_t known  = 0;
        float   health = 0, ammo = 0, range = 0, bearing = 0;
        Action  previous {};
    };

    struct Step {
        uint16_t ms = 0;
        // Cumulative offsets from entry. Positive lateral is player right.
        float    along = 0, lateral = 0, height = 0, yaw = 0, pitch = 0, lean = 0;
        uint32_t held = 0, pressed = 0, released = 0;
        uint8_t  stance   = 0;
        bool     grounded = true, jump = false, reloading = false;
    };

    struct Gesture {
        Stratum           key;
        Features          features;
        uint32_t          id = 0, weapon = 0;
        float             quality = 1;
        bool              target = false, versusBot = false;
        std::vector<Step> steps;
    };

    struct Query {
        Stratum  key;
        Features features;
        uint64_t rules  = 0;
        uint32_t weapon = 0, lastId = 0;
        uint8_t  stance = 0;
        bool     target = false, mirror = false;
        float    scale = 1, temperature = .5f;
        uint16_t availableMs = 2000;
        uint16_t minimumMs   = 0; // Skip shorter movements. Played in a row they look like twitching.
    };

    // Steps are in the requested basis. The last segment also requires a navigation check.
    using Clearance = std::function<bool(const Step&, const Step&, bool)>;
    Clearance CheckRoute(Player& player, BotMovement& movement, float basisYaw);

    struct Plan {
        Gesture  gesture;
        float    scale   = 1;
        size_t   next    = 0;
        unsigned elapsed = 0;
        // Elapsed server milliseconds since entry. Return each crossed edge in order.
        std::optional<Step> Advance(unsigned ms, std::vector<Step>& edges);
    };

    class Library
    {
        using Entry = std::shared_ptr<const Gesture>;
        std::map<Stratum, std::vector<Entry>> groups;
        std::set<std::pair<size_t, Stratum>>  sizes;
        uint64_t                              rules  = 0;
        uint32_t                              serial = 0;
        size_t                                count = 0, bytes = 0;
        void                                  Add(Gesture g);

    public:
        static constexpr size_t MaxCount = 2048, MaxPayload = 480 * 1024, MaxSteps = 64;

        size_t Count() const { return count; }

        size_t Bytes() const { return bytes; }

        bool Insert(uint64_t key, Gesture g);
        // Examples of an action in every phase. Family 0 covers all weapons.
        std::vector<Entry> Examples(Action action, uint32_t family, bool untargeted) const;
        // Bit per action with an example that fits the query pose, ignoring the query action and route.
        uint32_t            Usable(Query query) const;
        std::optional<Plan> Adapt(const Query& query, uint32_t& seed, const Clearance& clear) const;
        std::string         Encode(uint64_t key) const;
        bool                Decode(std::string_view data, uint64_t key);
    };

    // Covers the whole action, from the pose before it to its end or two seconds. Returns nothing while the action
    // continues past the window. The entry record identifies the action when several observations share it.
    std::optional<Gesture>
    ExtractGesture(const BotCapture::Window& window, const Observation& obs, size_t *entry = nullptr);

    // Keep the first steps of a movement and release any lean. False when the remainder would not end safely.
    bool Shorten(Gesture& gesture, size_t count);
} // namespace BotLearn
