# Human gameplay imitation for multiplayer bots

**Progress** — 12 of 12 stages implemented. [Stage 12 verification](#stage-12-verification) includes the 32-bot measurements and remaining live checks. Stage 02 verification is complete for the agreed scope. See the [delivery tracker](#9-delivery-plan-and-acceptance-tests) for dependencies, exit checks and remaining verification.

The approved design uses baseline `764bed55`. Sections 1–8 describe the target behavior. The [operator guide](markdown/03-configuration/03-configuration-bots.md#recorded-sequences) describes the recording commands and defaults available today.

## 1. Player experience and scope

A spectator should see different people playing. A cautious rifleman checks a window, overcorrects his aim, fires, ducks back and waits. An aggressive SMG player closes the distance, misses a direction change and keeps firing briefly after a kill. Both can misjudge the situation. Neither can track a hidden opponent using server knowledge.

Learn from actual human movement and decisions across exploration, combat and recovery. Let the controller decide what to do, select a contextually appropriate action and reproduce the gesture through ordinary player controls. Keep the game playable on an empty server, on an unseen map and when the model cannot be loaded.

- Ship this as standard multiplayer bot behavior. Keep the game module self-contained in C++20 with no external service, scripting runtime for learning, GPU or neural network dependency.
- Preserve original clients, networking, assets, mods, script control, expansions and single-player behavior. Only recording compatibility is dropped. Keep changes server-side.
- Preserve mistakes such as premature fire, poor reload timing, missed detections and short-lived fixation. Exclude disruptive behavior such as deliberate blocking, intentional team damage, repeated spawn abuse, exploit routes, self-kill loops and radio spam. Treat ambiguous evidence conservatively. Filtering data must never penalize a player.
- Keep technical tests, model health checks, resource measurements and individual debugging. Exclude automated human-versus-bot realism scoring and blind identification trials. Do not introduce per-feature switches or a master legacy-AI switch.
- Learn from multiple sessions. Never build a replica of one identifiable player. Stable style and difficulty are separate dimensions. A novice can rush and an expert can be cautious.

## 2. Integration with the current game module

All source paths in this section are relative to [code/fgame](../code/fgame/). Read the [controller rules](../code/fgame/AGENTS.md) before changing code.

| Existing owner | Baseline and change |
| --- | --- |
| [playerbot_master.cpp](../code/fgame/playerbot_master.cpp), `g_bot.cpp` | Keep manager and player lifecycle ownership. Own one shared learner per server game instance. Bind each controller to a stable configured bot identity. |
| [playerbot.cpp](../code/fgame/playerbot.cpp), `playerbot.h` | Extend grouped controller state and intent values. Keep the frame pipeline and player command submission. |
| `playerbot_movement.cpp`, `playerbot_rotation.cpp` | Own path execution and turning respectively. Consume bounded local motion and angular requests. |
| `playerbot_profile.*`, `playerbot_strategy.cpp` | Extend profile defaults and strategic choices. Keep weapon selection and spawn persistence under existing owners. |
| `playerbot_beliefs.*`, `playerbot_tactical_memory.*` | Preserve individual suspicion and team reservations. Separate persistent map tendencies from temporary evidence about a particular opponent. |
| [playerbot_sequence.cpp](../code/fgame/playerbot_sequence.cpp), `playerbot_sequence.h` | Reuse `NoticeUsercmd`, `Frame`, `AddSample`, lifecycle and manual playback. Replace text serialization and split observation from patrol eligibility. |
| `playerbot_places.*`, `playerbot_travel.*`, `playerbot_look_clips.*` | Score reachable waypoints, adapt local path gestures and retain stationary look clips. Automatic patrol playback uses same-team human tracks alongside learned navigation. |
| `gamecmds.cpp`, `gamecvars.*` | Retain manual `botseq` tools, add administrator-only learning operations and remove obsolete generator parameters. |
| `player.cpp`, `weapon.cpp` and authoritative gameplay event producers | Observe accepted shots, damage, deaths, weapon changes and relevant sound events. Verify the actual emission paths for each weapon class before attaching hooks. |

### Frame contract

1. Event handlers enqueue observations or update bounded durable evidence. They never steer the bot. Decay beliefs and refresh attention in `RefreshPerceptionState()`. Keep `BuildPerceptionSnapshot()` read-only.
2. Run `UpdateModeTransitions()`. The combat, hazard and tactical intent builders advance their own state. Query the shared read-only model only when scheduled. Advance an active gesture on every server frame.
3. `ResolveIntents()` arbitrates each channel. In descending priority, enforce physical validity, explicit script ownership, perceived immediate danger, critical objectives, tactics, learned execution and incidental gestures. Preserve the existing `ApplyScriptControl()` pass and validate its final result. Do not introduce a second resolver.
4. `ExecuteResolvedCommand()` owns final movement goals, aim directives, lean, run and attack requests. Preserve subsequent movement, rotation, stance, use, weapon checks and submission through `G_ClientThink`. Reserve direct sequence commands for explicit manual playback after migration.
5. On death, disconnect, team change, script takeover or map unload, release the affected plans, reservations, held buttons and pending actions. Preserve only the memories with an explicit longer lifetime in section 7.

### Proposed modules and interfaces

Use matching headers and sources where useful. Keep one definition of each responsibility. Reuse an existing class when it already owns the behavior.

| Proposed module | Interface and responsibility |
| --- | --- |
| `playerbot_combat_record` | `ObserveCommand`, `ObserveEvent`, `CloseWindow` capture combat and ordinary movement on the same timeline. |
| `playerbot_combat_analysis` | `ExtractEpisodes`, `ExtractGestures` convert bounded windows into weighted observations, with unknown fields preserved. |
| `playerbot_combat_model` | `Accumulate`, `Estimate`, `SampleTransition` maintain conditional distributions and confidence. |
| `playerbot_combat_clips` | `Insert`, `FindCandidates`, `Adapt` manage shared combat and patrol fragments. |
| `playerbot_combat_learning` | `Tick`, `Publish`, `Load`, `Save` own budgets, immutable generations, persistence and recovery. |
| `playerbot_combat_aim`, `playerbot_combat_motion` | `AdvanceAim`, `AdvanceMotion` return requests for the intent builders. They never write commands directly. |
| `playerbot_attention`, `playerbot_personality` | `AdvanceAttention`, `BuildStyle`, `AdvanceStress` manage individual state. |

## 3. Capture and provenance

At baseline, `g_bot_autorecord` defaults to 0. Mode 1 records humans and mode 2 also records bots. Existing takes can span 25 seconds. The automatic recorder drops takes under 8 seconds or 256 horizontal units and rotates by route diversity. The starting weapon, attack command and health decrease cannot establish what weapon fired, who was hit or whether an opponent was noticed.

Capture before idle trimming, mark removal, minimum travel checks and route rotation. Preserve a stationary sniper duel, a short fatal encounter and a long quiet approach. Continue to feed the transitional patrol reader through its own eligibility filters. Never train from replay output.

### Collection policy

- Enable human learning by default. Allow administrators to suspend capture. No automatic player notification or individual opt-out is included. Store no player names, account identifiers, IP addresses, chat, voice content or persistent human IDs. Do not claim that trajectories are anonymous. Document the retained fields and retention settings for operators.
- Determine actor source from authoritative server state. Human actions against humans receive full initial weight. Human actions against bots receive reduced weight, initially 0.5. Exclude actions by bots, scripted actors, generated sequences and unknown sources from all training, including gaze, geography and style. Bot positions can describe the context of a human action. Keep diagnostic recordings separate. Manual recordings are diagnostic by default.
- Use transient connection-generation keys in memory to handle reused entity slots and cap contributions. Remap subjects to local IDs on each sequence. Never persist the connection key. Record only relevant opponents and allies in bounded interaction windows. Avoid a permanent whole-map timeline.
- Use a bounded pre-event ring, initially 2 seconds. Open a combat window on plausible contact, attack, damage or relevant sound. Extend it until 3 seconds after the last relevant event. Split long encounters at the storage limit with overlap for analysis and a single owner for each event. Sample routine movement separately from the same stream. Flush useful partial windows on death or disconnect.
- Record simulation time in milliseconds and a within-tick event order. Align participants on the same clock. Never interpolate across respawns, teleports, map changes or gaps. Flag incomplete intervals. Keep the short-term ring even when raw file retention is disabled, then release it after extraction.

### Observation schema

| Record | Required data |
| --- | --- |
| Sequence | Schema, source and purpose, map and geometry revision, game mode, gameplay rules fingerprint, tick information and local participant table |
| Actor sample | Local ID, time, origin, velocity, view yaw and pitch, movement keys and buttons, stance, ground state, lean, health, active weapon, clip and reserve ammo, reload state |
| Perceptible context | Relative bearing, elevation, range, apparent movement, visible body regions, exposure intervals, audible cues, nearby cover and available exits, with validity flags |
| Events | Command edge, accepted shot, projectile, impact, damage amount and cause, death, weapon switch, reload, sound, objective change and discontinuity |
| Interaction | Local source and target when known, attack correlation ID, event order, team relationship, inferred focus and confidence |

Use authoritative line-of-sight and sound rules with bounded sampling. Record unknown when a trace is skipped. Separate observable cues from outcome labels. A visible player may be unnoticed. An attack press can be dry fire. A health decrease may be fall damage. A projectile can land after a weapon switch. Correlate pellets and delayed damage with the originating shot when possible. Never infer a precise visual reaction from an ambiguous encounter or expose outcome labels to the live decision code.

## 4. Data contracts and persistence

The following C++ sketches describe in-memory ownership and units. Game types and proposed enums need their normal declarations. Serialize fields individually.

```cpp
enum class ActorSource : uint8_t { Unknown, Human, Bot, Script, Generated };

struct Sample {
    uint32_t timeMs;
    uint16_t localActor;
    uint16_t weapon;
    Vector origin, velocity;
    float yawDeg, pitchDeg, lean;
    int8_t forward, right, up;
    uint32_t buttons, stateFlags, validFields;
    int32_t health, clip, reserve;
};

struct Context {
    uint64_t rulesKey;
    uint32_t knownFields;
    uint16_t weaponFamily, phase, previousAction, mode;
    float distance, bearingDeg, targetSpeed, healthRatio, ammoRatio;
    float exposureMs, pressure, coverLeft, coverRight;
};

struct GestureStep {
    uint16_t deltaMs;
    float along, lateral, yawResidualDeg, pitchResidualDeg;
    uint32_t heldButtons, pressedButtons, releasedButtons;
};

struct Gesture {
    Context start;
    uint32_t id, durationMs, constraints;
    uint16_t action, styleBucket;
    std::vector<GestureStep> steps;
};

struct ActiveGesture {
    uint32_t generation, gestureId, elapsedMs, nextStep;
    float timeScale;
    bool mirrored;
};
```

Carry actor source in the participant table and provenance counts in trained aggregates. Keep validity bits for missing inputs. Store action edges separately from held states so a short press survives resampling. Keep a bounded copy of an active plan or pin its generation until completion. Never retain a pointer into an evicted vector.

### One versioned binary container

Use one reader and writer for automatic and manual sequences, fragments and model snapshots. A file kind selects required sections. Proposed v1 layout, little-endian, no native padding, IEEE 754 binary32 for floats.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | 4 bytes | ASCII `BHI1` |
| 4 | u16 | Schema version, initially 1 |
| 6 | u16 | Kind, 1 sequence, 2 fragment library, 3 model |
| 8 | u32 | Section count |
| 12 | u64 | Exact total file size in bytes |
| 20 | u32 | CRC-32/ISO-HDLC over the entire file with this field zeroed |
| 24 | repeated | Section header of u16 type, u16 flags, u32 byte length, u32 record count followed by that payload |

Assign sections 1 metadata, 2 participants, 3 samples, 4 events, 5 contexts, 6 gestures, 7 distributions and transitions, 8 spatial data, 9 model manifest. Require metadata everywhere, participants and samples for sequences, gestures for libraries, distributions and manifest for models. Mark optional sections with flag bit 0. Length-prefix variable records and UTF-8 strings. Freeze record field order, units, limits and enum values alongside a golden file in stage 1. Bump schema on incompatible changes.

Check file cap, version, kind, arithmetic overflow, counts, section bounds, checksum, required sections, time ordering, finite values, actor references and map compatibility before publication or playback. Skip unknown optional sections only. Reject incompatible, corrupt or duplicate required sections with a rate-limited diagnostic. Ignore legacy text takes, including old `gen_` and `syn_` files. Never delete or overwrite them implicitly. Use a distinct namespace for new writes. Treat imports as untrusted input. Restrict paths to the server's writable learning directory and reject traversal. A checksum detects corruption, not provenance. Only an administrator can supply a trusted seed model with declared human sources.

### Lifecycle and resource accounting

- Keep active, candidate and last known good generations. Build candidates incrementally every few minutes, initially every 180 seconds of simulation. Validate before publication. Publish only at a frame boundary. Keep current decisions stable through an update.
- Write immutable generation files first. Verify by reopening, then atomically replace a small active manifest on the same filesystem. Check engine filesystem support. If atomic replacement is unavailable, use two independently checksummed manifest slots with increasing generation counters and select the newest complete valid generation on startup. Never discard the previous good state before verifying the new one.
- On invalid values, broken references or persistent runtime invariant failures, quarantine the candidate and restore the previous healthy model. On resource pressure defer work first. On missing files or total failure use generic controller behavior. No rollback depends on a realism score.
- Optional raw retention uses a bounded circular store with administrator-set age and size. Proposed default retains only processed fragments and aggregates after extraction. Explicit manual recordings remain separate from automatic eviction. Enforce a total disk quota including temporary writes and rollback data. Refuse a write with diagnostics if protected data leaves insufficient space.
- Keep global transferable movement, weapon and attention statistics separate from map-specific spatial layers. Fingerprint canonical gameplay values such as movement speed, damage, weapon definitions, ammo rules, respawn and mode. Never hash entire server configuration or secrets. Share only compatible dimensions across rules. Invalidate geometry-dependent data on map change of revision.

## 5. From recordings to behavior

### Segment and label

Derive overlapping phases from events and state changes. A player can evade while firing or skip acquisition when already aiming. Preserve pre-contact checks, detection opportunity, acquisition, engagement, evasion, contact loss, cover, re-engagement, resolution and post-combat actions. Also sample noncombat travel, doors, stairs, corners, arrival, sound investigation and waiting.

Infer focus from angular alignment, motion, shot direction and timing. When candidates are tied, keep target-independent gestures only. Estimate reaction from plausible first exposure to a directed correction, with separate sound-led and pre-aimed cases. Measure aim residuals relative to a plausible visible target direction. Treat disappearance as loss of evidence. Preserve misses, losses, risky pushes and premature reloads. Avoid counting truncated encounters as deliberate disengagements.

Cut at meaningful changes in motion, view, stance and action edges. Initial search windows are 100–300 ms for small corrections, 150–400 ms for reversals, 300–900 ms for strafes, 200–600 ms for hit responses, 400–1,200 ms for peeks and 500–2,000 ms for retreats. Adapt to observed durations. Keep jump preparation through landing and preserve reload and lean transitions. Reject partial gestures requiring missing entry state.

### Update distributions and style

```text
for each newly closed interval in simulation order
    resolve source and reject excluded actions
    split by life, discontinuities and incompatible rules
    extract episodes, local gestures and eligible map observations
    for each observation
        weight = sourceWeight * evidenceQuality * remainingSessionAllowance
        skip when weight is zero or evidence is invalid for this label
        update conditional histograms and recent action transitions
        offer diverse gestures to bounded stratified reservoirs
        accumulate per-session style features in memory
at a batch boundary
    merge capped contributions into long-term and recent statistics
    validate the candidate, then publish at a safe frame boundary
```

- Cap each session's total and per-context contributions. Start with a per-session reservoir per stratum and normalize its accepted weight to at most one session unit per batch. Carry the remaining overall allowance across batches during the connection. Count a contributing session once per bucket, even across batches. Discard its temporary key on disconnect. Reconnects cannot be reliably deduplicated without a persistent identity.
- Maintain long-term weighted histograms, a decaying recent component and a separate diverse gesture reservoir. Start with a recent share capped at 25% and a 24-hour active-play half-life. Decay by `2^(-elapsed / halfLife)`. Retain rare valid gestures when evicting redundant ones. Keep successful and unsuccessful outcomes.
- Build joint style summaries from session features including lean, aggression, burst length, corrections, exposure, movement, weapon preference and retreat. Group similar summaries with bounded incremental clustering. Require multiple contributing sessions before publishing a style, initially three. Sample a coherent style vector from the aggregate. Discard individual summaries after merging. No persistent human profile.
- Estimate action transitions conditioned on phase, previous action, recent sequence, weapon, range, pressure, style and mode. Smooth sparse counts toward a compatible broader bucket using `(count + k * prior) / (total + k)`, initially `k = 8`. Back off short history first, then fine behavioral bins, then weapon variant to family. Never relax physical requirements, information boundaries or incompatible rules.
- For each decision compute effective support `n = sum(w)^2 / sum(w*w)` with zero for empty input. Combine `n / (n + 30)` with evidence quality and session diversity. Cap confidence when observations come from few sessions. Use confidence as the probability of choosing the learned distribution over a generic one. Empty support always takes the generic path. Do not average incompatible actions. These constants are calibration starting points.

### Retrieve and adapt a gesture

```text
on scheduled decision or invalidated plan
    determine intent from perceived state, task and individual style
    sample a compatible action using learned confidence and recent history
    fetch a bounded candidate pool indexed by action, phase and weapon family
    reject invalid stance, weapon, geometry, timing and rules
    compute normalized feature distance over jointly known dimensions
    penalize missing evidence, recent repeats and excessive transformation
    keep the nearest k eligible entries with stable ID tie breaks
    sample using exp(-distance / temperature) * quality * novelty
    transform and test the local path of the selected gesture
    retry within budget, otherwise return a generic action
each simulation frame
    recheck ownership, collision, visible evidence and pending interruptions
    advance elapsed time, consuming button edges once
    return motion, aim and action requests to the intent builders
```

Start with at most 64 candidate evaluations, 8 nearest neighbors and 2 geometry attempts per query. Scale continuous differences by robust per-feature ranges with a positive floor. Use wrapped angles, categorical mismatches and normalized weighted mean distance. Require positive temperature and a minimum set of known features. Fall back on empty or zero-weight sets. Use a seeded per-bot random stream and stable iteration order.

Store horizontal steps in target-relative axes for combat and path-relative axes for travel. Reconstruct the basis from current perceived bearing or path tangent. Keep lateral motion and lean consistent when mirroring. Combat steps discard recorded angles and trigger edges before execution. Start with time scale 0.85–1.15. Preserve engine speed, weapon cadence and jump physics. Trace the player hull and check footing, headroom, lean space and navigation reachability. Refuse routes through walls, closed doors or unsafe drops. Replan on obstruction. Never teleport or overwrite world positions.

## 6. Combat and ordinary movement

### Aim, attention and timing

Use current perception as the sole input for enemy state. Gate detection by exposure, angular eccentricity, movement, occlusion, distraction and existing profile skill. Maintain one focus, competing cues and a pending switch time. A stimulus must first be perceived. Schedule a reaction once per meaningful change. Account for delays already imposed by spotting. A newly perceived hazard outranks normal plans when its response is ready. A bot can notice a grenade too late. Stop physically invalid movement immediately.

Learn bounded measurements for each weapon variant and distance band from visible contacts, view samples and trigger edges. Track the perceived target with finite angular speed, acceleration and discrete braking. Scale smooth tracking error to the apparent target size. Keep profile rotation for sparse contexts. Check final horizontal and vertical alignment before requesting bullet fire. Sample response, burst duration and pause timing from learned statistics blended with profile settings. Preserve engine weapon spread and cooldowns. This replaces the angular gesture playback described in the historical stage notes below.

On contact loss, retain last known position, uncertainty and elapsed time. Choose among holding an exit, searching alternative sides, chasing a visibly wounded target, flanking or disengaging. Never update from an unseen transform. A short break in visibility should not reset all recognition. Permit brief follow-through after loss or elimination. Stop on invalid weapon state, script takeover or a friendly crossing the firing line.

### Weapons, cover and interruptions

| Context | Joint behavior to learn |
| --- | --- |
| Bolt-action and semi-automatic rifles | Exposure, cycling, cadence, correction between shots |
| SMGs and automatic rifles | Approach, lateral tracking, burst length, recoil and pauses |
| Scoped weapons | Settling time, sight lines, re-peeking and relocation |
| Shotguns and pistols | Closing distance, urgent swaps, panic and finishing attempts |
| Launchers and grenades | Observed lead, legal trajectory, timing and safe clearance using actual mod rules |

Keep engine checks for ammo, fire mode, switching, reload, cooldown and use. Gate attack requests independently of aim playback. A recorded button edge never guarantees a shot. Use generic weapon handling for unknown classes.

For a peek, find reachable cover, verify that an eye or lean offset exposes a plausible sight line, approach, expose, aim or fire, retreat and wait. Recheck cover before repeating. After incoming damage vary side, height or location. Preserve bounded mistakes such as exposing too long. Limit repeated failed actions and invalidate plans that make no progress.

Handle changes through three interruption paths. Cancel illegal steps immediately. Defer a perceived tactical change until its sampled response time. Finish a short committed gesture when still safe and useful. Recompute from the current pose after an interruption. Discard stale attack edges and pending target IDs. No autonomous return to a point on a prerecorded track.

### Patrol and exploration

Keep destination choice and pathfinding autonomous. Learn spatial preferences from human visits, directed traversals, pauses, gaze, stance, jumps, shortcuts, defensive locations and successful passages. Aggregate into bounded map cells or navigation regions with elevation separation. Keep separate counters for exposure and frequency so a busy crossing is not automatically considered dangerous. Reject impossible shortcuts using live reachability checks.

Score reachable routes using travel cost, task urgency, human preference, temporary risk, congestion and recent reuse. Bound learned bonuses so loops cannot indefinitely improve a route. Encourage different approaches by nearby allies while allowing deliberate group pushes. Draw local motion for running, checking behind, lean, door entry, stair movement, quiet listening, scanning windows and investigating sounds. A player may occasionally jump, switch weapons or look at a fallen enemy when supported by data and safe for the current task.

## 7. Memory, style and team play

| Lifetime | State and reset rules |
| --- | --- |
| Frame or gesture | Bounded local motion and button edges. Release on cancellation. |
| Encounter or life | Attention, contact estimates, active feints, pressure and short-term commitments. Clear invalid entity references immediately. |
| Match | Approximate dangerous crossings, prior death circumstances, temporary confidence, frustration and perceived opponent habits. Keep appropriate danger through respawn. Remove opponent-specific evidence on disconnect or slot reuse. Reset on match end. |
| Across maps and restarts | Stable bot style seed and base traits, shared aggregate model and compatible map knowledge. Never persist current player locations or transient opponent identity. |

Derive a deterministic seed from configured bot identity and a server seed. Persist the selected base traits for that bot across model updates. Use the existing difficulty settings to condition reaction, tracking, mistakes and tactical competence. Treat rookie through expert as behavioral descriptions, without requiring new menu values. Preserve perceptual limits at every level. Weapon specialization, aggression, caution, camping, cooperation and lean frequency vary independently of skill where data supports it.

Stress rises with perceived surprise, injury, multiple threats, low ammunition or a near miss. Decay toward baseline over time. Bound its effect on tracking, hesitation and retreat. Kills and repeated deaths can temporarily change risk tolerance, weapon choice or desire to revisit a location. No permanent drift toward a single winning style.

- Associate repeated sightings and deaths with approximate places. Pre-aim a familiar window or avoid an exposed street. Never reveal an unseen killer's location. Allow extended camping, intermittent checks, relocation, occasional baiting and feigned retreats when evidence supports them.
- Use only audible cues and elapsed time for footsteps, reloads and explosions. Learn to walk quietly, stop to listen or move under masking noise. No access to an opponent's private ammo counter.
- Coordinate through visible actions, team reservations and plausible delayed, imprecise reports. Radio messages are optional, rate-limited and respect game settings. No instantaneous shared enemy list. Permit imperfect covering, flanking, following and support during reloads.
- Condition strategy on publicly available score, time, survivors and objectives. In free-for-all disable team coordination. In team deathmatch support allies and distribute routes. In round play value survival. In objective modes prioritize planting, defense and defusal. In Tug of War favor progression and defense. In Liberation consider rescue and guarding. Consume verified map or script affordances. If an interaction is not exposed, honor script orders and use ordinary navigation. Never assume every map provides an autonomous objective planner.

## 8. Operations and budgets

Proposed `botlearn` commands are server administrator operations. Keep `botseq record`, `play`, `stop`, `cancel` and `list` for explicit diagnostics. Provide readable inspection of binary records. Retire generator commands and obsolete autonomous patrol diagnostics. Preserve useful single-source look diagnostics without adding comparative scoring.

| Operation | Contract |
| --- | --- |
| `status`, `stats [weapon]`, `profiles` | Report generation, resource counters, coverage, provenance, confidence, skips and aggregate style information. |
| `inspect <bot>` | Show focus, stress, intent, selected gesture, distance, remaining time and fallback reason to the administrator only. Off by default. |
| `freeze`, `resume` | Suspend capture and updates, discard pending raw windows and keep serving the current model. Resume with fresh windows. Preserve administrator policy across restarts. |
| `validate`, `export`, `import` | Check structure and invariants. Export portable aggregates and approved fragments, excluding raw sessions and local identity. Stage compatible imports before publication. |
| `rollback`, `reset` | Restore a verified generation or return to an empty model. Require explicit destructive intent for reset and keep manual recordings out of scope. |

Keep resource limits, raw retention and collection policy configurable. Reconcile `g_bot_autorecord` with that single policy during migration. Preserve a diagnostic-only bot capture path. Running without collection must still allow use of an imported model. Document command permissions and active defaults with the implementation.

| Initial target | Enforcement and measurement |
| --- | --- |
| 64 MiB additional shared memory | Account for rings, indices, vectors, allocator capacity, staging and pinned generations. Report per-bot state separately. Share unchanged blocks between generations. |
| 250 MiB total managed storage | Count staging, protected recordings, snapshots and optional raw data. Enforce byte limits before writes. |
| 20,000 retained gestures | Enforce both count and byte caps. Whichever fills first wins. |
| Under 1 ms mean extra work per server frame with 32 bots | Instrument capture, analysis, queries, adaptation and publication. Measure paired runs under identical map, tick rate and scripted load. Report mean, p95, worst frame and machine details. |
| 5–10 searches per second per bot | Stagger by bot identity. Advance current motion and safety checks every frame. |

Use bounded work queues on the game thread. Amortize analysis, indexing, validation and file writes. Avoid full-library scans during play. Under pressure defer training and persistence, reduce query frequency, then use generic decisions. Reject excess windows with counted reasons. Do not drop safety checks or block a frame waiting for a model. These targets require measurement. They are not existing benchmarks.

## 9. Delivery plan and acceptance tests

Each row is a separately buildable, playable change. Integrate in order. Dependencies identify the capabilities each stage consumes. Until a replacement passes its technical checks, keep the corresponding generic behavior available internally.

| Stage | Status | Work and dependencies | Exit checks |
| --- | --- | --- | --- |
| 01. Recording foundation | Implemented | Extract `MakeOutline`, `OutlineDistance` and their types from `BotTakeGenerator` while route rotation needs them. Remove `playerbot_take_generator.*`, `playerbot_take_synth.*`, synthesis route collection, command dispatch, help and unused parameters. Implement the shared container and migrate manual and automatic reads and writes together. | Round-trip a jump, lean and button edges. Play a new recording. Rotate at a small cap. Ignore old files without modifying them. Confirm no dangling generator references and normal autonomous play on an empty map. |
| 02. Human observation | Implemented | On 01, attach synchronized context and event collection before patrol filtering. Bound rings and split windows. | Capture a stationary duel, short death, dry fire, weapon swap, delayed projectile and environmental damage. Verify event attribution, unknown labels, slot reuse and no training contributions from bots. |
| 03. Learning and storage | Implemented | On 02, implement phases, conditional counts, style aggregation, decay, session limits, snapshots and administrative lifecycle. | Check batch equivalence with a fixed clock, support backoff, freeze, restart, export, incompatible import, full disk, truncated snapshot and rollback. |
| 04. Gesture library | Implemented | On 03, index, search, mirror, resample and adapt fragments. | Deterministic seeded selections, preserved edges, legal mirrored lean, missing features, invalid floor, blocked route and safe eviction during playback. |
| 05. Aim and reaction | Implemented | On 03–04, integrate tracking, reaction timers and target switches into perception and rotation. | Exercise lateral reversals, low cover, brief occlusion, lost targets, surprise and two simultaneous threats. Verify no hidden tracking, duplicate reaction delay or doubled scatter. |
| 06. Combat motion | Implemented | On 04–05, add strafes, hit reactions, cover entry, peek cycles, reloads and weapon changes. | Exercise a blocked retreat, grenade, interrupted reload, friendly crossing and death mid-gesture. Verify legal fire cadence and released controls. |
| 07. Autonomous travel | Implemented, verification open | On 03–04 and 06, add map preferences, local travel gestures and gaze. Replace autonomous whole-take starts and resume. | Traverse stairs, doors and corners, investigate a sound, break off to fight and resume from current position. Repeat on an unseen map. Manual playback still works. |
| 08. Tactical choices | Implemented, verification open | On 05–07, implement holding, pursuit, flank, quiet approach, relocation and bounded feints. | Check alternative exits, suspected sniper window, sound-only pursuit and repeated failed peeks. No infinite retries or knowledge of unseen movement. |
| 09. Attention and style | Implemented, verification open | On 03, 05 and 08, extend basic perception with divided attention, stable traits, temporary stress and contextual walking and running. | Verify stable identity across restart, independent skill and style, reaction under surprise, gradual recovery and reset of temporary state. |
| 10. Danger and adaptation | Implemented, verification open | On 07–09, extend beliefs with individual danger and temporary opponent habits. | Repeat a death at a crossing, respawn, disconnect the suspected opponent, reuse the slot and end the match. Check each memory lifetime. |
| 11. Team and objectives | Implemented, verification open | On 08–10, integrate delayed reports, route allocation, mode policy and script interactions. | Exercise solo, team, round and objective play, expansion modes where assets permit, a script-controlled bot and an unsupported custom objective. Verify no team reports in free-for-all. |
| 12. Consolidation | Implemented, verification open | On all earlier stages, retire obsolete takeover and resume code, redundant gaze and pause heuristics, duplicated scatter, dead variables and stale references. Retain generic fallbacks and manual tools. | Run the full technical suite, 32-bot profiling, long-running quota tests, map rotation and restart tests. Verify an empty model, frozen collection, corrupt storage and partial coverage remain playable. |

### Stage 01 verification

- [x] Migrated manual and automatic takes to [BHI1 sequence files](../code/fgame/playerbot_recording.cpp) under `bots/learning/<map>/`. Removed generation and synthesis while retaining route comparison for rotation. Only automatic human takes feed patrols and look clips. Automatic patrol files remain opt-in.
- [x] Passed the guarded build and [CTest fixture](../tests/bot_recording/test.cpp). The [golden take](../tests/bot_recording/jump.bhi) round-trips jump, lean and button edges. Tests also cover corrupt files, invalid references, time gaps and optional sections.
- [x] Recorded and played a new take on an isolated `dm/mohdm4` server. At a one-take cap, the second automatic recording replaced the first. The manual take and a legacy `.seq` file stayed unchanged. The 25-second automatic take occupied 23,136 bytes.
- [x] Exercised autonomous play without human clients on `dm/mohdm4` and bot reentry on `dm/mohdm3` and `dm/mohdm6` in free-for-all. Checked team joins on `dm/mohdm4` and objective map loading on `obj/obj_team1`. The latter logged missing flak sound aliases.
- [ ] Verify original-client playback and script orders. The server runs used bots as recording subjects. Stage 02 covers live human capture and event attribution on original and custom maps.

### Stage 02 verification

- [x] Added [server observation hooks](../code/fgame/playerbot_observation.cpp) before patrol filtering and [bounded in-memory windows](../code/fgame/playerbot_combat_record.cpp). Mode 3 was the default at this stage. Mode 1 now also saves human patrol tracks by default. Mode 3 observes humans in memory and leaves automatic patrol file writes off. Mode 0 discards pending observations.
- [x] Passed the guarded build and both CTest fixtures. [Synthetic observation cases](../tests/bot_recording/observation.cpp) cover a stationary encounter, attack input without a shot, early death, delayed damage after a weapon change, pellet attribution, environmental damage, slot reuse, context changes, overlap ownership and capacity limits.
- [x] Ran four bots without human clients on isolated free-for-all maps `dm/mohdm4`, `dm/mohdm3` and `dm/mohdm6`. The console reported zero human samples, shots, damage events and windows even when diagnostic bot takes were enabled. Mode 0 reported capture off. On team deathmatch `dm/mohdm4` and objective `obj/obj_team1`, bots joined both teams and the default mode created no files. The objective fixture again reported missing flak sound aliases.
- [x] Joined an isolated WSL2 server from a Windows Allied Assault client on `dm/mohdm4` in free-for-all with three bots. Capture resumed after disconnect and reconnect in the same slot. Final counters showed 2,511 samples, 3,008 traces, 100 shots, 31 damage events and 9 deaths involving the human. Of 27 closed windows, 16 remained queued and 11 had been evicted. No track overflow, skips or automatic files were reported in mode 3.
- [x] Used the server-only `botseq events on` trace on isolated `dm/mohdm4` with a Windows Allied Assault client and three bots. Saw head-only and full visibility, reload start and end, two empty-clip attack presses during reload without shots, and damage followed by death with the same attack ID. Grenade 35 launched at 141,600 ms and impacted at 144,600 ms after a weapon change. `freezecontrols` closed the window, held sampling at 645 across two checks and allowed sampling to resume after release. Final totals were 2,573 samples, 2,956 traces, 84 shots, 29 damage events, nine deaths and 31 windows without overflow or eviction.
- [x] Extended the [event fixture](../tests/bot_recording/observation.cpp) for checked visibility, empty-clip commands, reload transitions, discontinuity, binding retention and mine outcomes. A successfully placed mine carries the original shot on its trigger. Scripted mine damage without a trigger has unknown source. Reviewed melee, heavy and projectile paths. Fake bullets, use, defuse and the empty special-projectile implementation do not count as accepted damaging shots.
- [x] Replaced precache-dependent variant IDs with weapon model hashes. The rules key includes sorted weapon, projectile, ammo and item TIKI definitions, game, mode, tick rate, movement, realism, team damage, respawn and weapon restrictions. Changing the Thompson clip size from 30 to 29 in a temporary overlay changed the key. Switching maps under matching rules preserved it.
- [x] Joined an isolated `dm/mohdm4` free-for-all with two Windows client instances operated by one tester and no bots. Set `sv_maxclients 4` before loading the map because the server defaults to one human slot. Saw 403 full and 19 head-only contacts. Both clients scored kills. Attacks 13, 40 and 46 each had one ordered shot, damage and death with matching weapon and target attribution. Before reconnect, 16 buckets counted both sessions across three batches. After slot 1 disconnected and rejoined, three shared buckets counted a third session. This tests connection accounting, not distinct human identities.
- [x] Tested a copy of `z_blutstein.pk3` on an isolated `obj/Blutstein` objective server with the original Pak0–Pak5 archives. The Flak 88 objective initialized and three bots joined both teams with zero human samples or learning updates. A Windows client joined the Allies. One round captured 218 samples, 246 traces, six shots, seven damage events and one death across four windows with no evictions, overflow or skips. The trace showed torso-only and full visibility. Shots 16 and 18 matched outgoing damage. Attack 27 matched incoming damage and death in order.
- Expansion testing, scripted mines and uncommon fire modes are outside the agreed verification scope. Short lives and environmental damage have deterministic fixture coverage. Script-only changes outside the fingerprinted definitions still require separate learning homes.

### Stage 03 verification

- [x] Added [episode extraction](../code/fgame/playerbot_combat_analysis.cpp), [conditional transitions and style groups](../code/fgame/playerbot_combat_model.cpp) and [BHI1 model storage](../code/fgame/playerbot_learning_store.cpp). The game drains two windows per ordinary frame. Exact weighted bin sums preserve discrete counts. Each session has a 4,096-weight allowance and 1,024 context slots. Each bucket accepts at most one unit per batch and four per session. A quarter of the 4,096 model slots are reserved for broader contexts. Style groups stay in memory until three contributing sessions. Raw windows and connection keys never enter snapshots. Live bot decisions are unchanged.
- [x] Passed `just check-bots` and all three CTest suites. The [learning fixture](../tests/bot_recording/learning.cpp) checks fixed-clock batch equivalence, support backoff, half-life, provenance, style thresholds, limits, freeze persistence, restart, export, incompatible import, invalid numbers, quota exhaustion, failed staging, Linux short writes, truncation and rollback. Disk exhaustion was simulated with quotas and a process file-size limit.
- [x] The Windows client on `dm/mohdm4` produced a 142-bucket, 17,978-byte snapshot. A second batch reached the initial 256-context session limit and skipped ten updates. Increased the limit and reserved broader contexts. Verified freeze, resume, export, import and rollback. A fresh process restored frozen generation 5 with 212 buckets, 26,798 bytes, mean support 5.45 and mean confidence 0.048. Unconfirmed reset left it intact. Confirmed reset and rollback restored the prior counts. A 54-sample manual recording survived both commands and played to completion with zero training updates.
- [x] Four bots with rifles banned produced zero human contributions on `dm/mohdm4`, `dm/mohdm3` and `dm/mohdm6`. Freeze carried across map load. Team and objective runs on `dm/mohdm4` and `obj/obj_team1` used distinct keys and joined both teams. The objective fixture still logged missing flak sound aliases.
- [x] The two-client run recorded 3,799 samples, 46 shots, 13 damage events and three deaths in 69 windows with no capture skips, overflow or eviction. Validated generation 4 and independently checked its export checksum and 610 buckets. Found 39 single-session fire-only buckets with unit weight and zero bot weight across the model. The learner reported 5,361 accepted updates, 24 skipped updates and zero failures after repeated manual saves.
- [x] On Blutstein, generation 1 validated with 92 buckets and 11,678 bytes after 377 accepted updates, zero skips and zero failures. A new round loaded the same generation. A forced restart flushed pending work and validated generation 2 with 97 buckets under the same rules key.
- [x] Truncated a copy of the active generation to 16 bytes. The dedicated server reported the damage, loaded the previous verified slot, imported the compatible export and rejected the same import after a weapon restriction changed.
- [ ] Verify long-session saturation with human capture. Stage 12 measured bot-only frame times and isolated synchronous publication costs separately.

### Stage 04 verification

- [x] [Gesture extraction and retrieval](../code/fgame/playerbot_combat_clips.cpp) use owned human labels, up to four fragments per detailed session context and immutable steps shared across model copies. Selection checks at most 64 entries, samples among eight neighbors and tests at most two transformed routes. No match leaves the generic controller in charge. The movement adapter traces hull, headroom, floor and lean space and checks navigation. Live intent builders still use their existing behavior.
- [x] Model section 6 carries one BHI1 kind 2 library with metadata and length-prefixed section 6 records. Aggregate-only models still load. To keep a single 1 MiB snapshot including 4,096 buckets, retention stops at 2,048 gestures or 480 KiB of records. Each record costs 44 bytes plus 40 per step, with at most 64 steps. A plan copies one gesture. The count and byte limits apply to encoded records, excluding indices, allocation overhead and temporary serialization buffers.
- [x] Passed `just check-bots` and all four CTest suites. The [gesture fixture](../tests/bot_recording/clips.cpp) checks provenance, ownership, seeded selection, missing evidence, mirrored lean, ordered edges, jump landing, rejected floor and route probes, eviction, malformed records, export, import and rollback. The saturation case held 2,014 gestures in 491,416 payload bytes and 4,096 buckets in a 1,007,671-byte snapshot.
- [x] An original Windows client and three bots exercised isolated `dm/mohdm4` free-for-all. Counters reached 1,454 samples, 1,494 traces, 89 shots, 12 damage events, one death and 19 windows without overflow or eviction. Generation 5 validated with 403 buckets and 191 gestures, including 83 target-relative fragments, 31 fire, four lean and three jump labels. The 135,821-byte snapshot reloaded and validated on `dm/mohdm3` and `dm/mohdm6`. Team `dm/mohdm4` and objective `obj/Blutstein` validated separate empty models under different rules keys. All servers stopped cleanly.
- [ ] Exercise the engine traces and live plan interruptions when intent builders start using gestures in stages 05–07. Script orders and manual playback were not retested here. Expansion checks remain outside the agreed scope. Measure total memory, long-session retention and 32-bot frame time including synchronous snapshot work.

### Stage 05 verification

- [x] [Aim and reaction](../code/fgame/playerbot_combat_aim.cpp) use a single response deadline per perceived threat, including time spent spotting. A visible challenger within 60% of the current target distance can take focus when its deadline expires. Damage supplies a directional cue. Loss stops automatic fire, cancels the gesture and leaves a cached sighting. Recognition lasts 350 ms. The controller retains up to 12 visible points per bot and queries for a compatible angular correction at most once per 150 ms. One owned plan supplies residuals and can extend the initial trigger gate. Profile scatter and generic rotation smoothing are skipped during learned frames.
- [x] Passed `just check-bots` and five CTest suites. The [aim fixture](../tests/bot_recording/aim.cpp) covers reaction deadlines, competing targets, short and long recognition gaps, delayed lateral reversals, low cover, angle wrap, speed and acceleration limits, trigger timing, stale evidence and weapon changes.
- [x] Ran four bots on isolated `dm/mohdm4` with a copy of the 191-gesture generation from stage 04. Debug output logged 3,506 learned aim frames across 42 gesture IDs. Scripted hold and look remained active during combat, then movement resumed after clear and release. The generation validated with zero new human samples and zero accepted updates. Empty models validated on free-for-all `dm/mohdm3`, team `dm/mohdm6` and objective `obj/Blutstein`. All servers stopped.
- [ ] Verify a controlled friendly crossing during stage 06. Cover, surprise, brief occlusion and competing threats still need controlled client trials. The stage 05 runtime checks used bots. Manual playback, expansions and the 32-bot performance budget were not retested.

### Stage 06 verification

- [x] [Combat motion](../code/fgame/playerbot_combat_motion.cpp) samples transitions after the response deadline. Each bot owns at most one movement plan and its crossed edges. Searches are spaced 320–379 ms apart in addition to the angular search schedule. Mirroring keeps movement, lean and angular residuals together. Grounded steps use the perceived entry bearing, current displacement and fresh hull, footing and navigation checks. A short move into verified cover can lead to one peek, return and wait. Failed checks drop the plan and back off for 350 ms, increasing to 1,500 ms after repeated failures.
- [x] Passed `just check-bots` and all six CTest suites. The [motion fixture](../tests/bot_recording/motion.cpp) exercises mirrored movement, interrupted reload, weapon replacement, grenade and script priority, death, sight loss, hit response, a complete peek and a blocked return. It checks the fire gate with simulated cooldown and friendly crossing inputs. Switch observations use the outgoing weapon. A sampled equipment transition can outlast the available gesture data. The controller checks the current inventory for an alternative gun because BHI1 has no destination weapon.
- [x] Ran four bots on isolated `dm/mohdm4` with generation 5, rules `9658152941218621531`. The first run logged 76 motion frames across 10 gesture IDs through engine route checks. Slot 7 received hold and look orders, died and resumed autonomous movement after respawn. A second run validated the same model on `dm/mohdm4` and `dm/mohdm3` (403 buckets, 191 gestures, 84,884 payload bytes, 135,821 snapshot bytes). Team `dm/mohdm6` and objective `obj/Blutstein` validated empty models. No training updates or write failures were reported. Both servers stopped.
- [ ] The saved library contains 83 target-relative fragments and no reload, switch or evade gestures. Collect more human examples and verify equipment actions, cover, incoming damage, grenade interruption, friendly crossing and weapon cadence with controlled clients. Manual playback, banned weapon recovery, expansions and 32-bot performance remain unverified in this stage.

### Stage 07 verification

- [x] [Spatial preferences](../code/fgame/playerbot_places.cpp) use 192 × 192 × 80 cells keyed by map name and BSP checksum within each rules model. Only owned, grounded human samples contribute. A connection can contribute 4,096 samples across 256 cells, at most 32 per cell. Section 8 stores up to 768 cells per model at 48 bytes each. Each stores a representative position, visits, samples, visible enemy contact, pauses, crouch and jump inputs, arrival directions and gaze directions. At capacity, existing cells still receive observations. New cells wait for a fresh model.
- [x] Idle patrol scores short approaches using distance, progress toward the belief goal, human arrivals and visits, contact frequency, current suspicion and teammate proximity. Four recent choices are excluded. At most three candidates receive hull, footing and path tests every three seconds. Only direct approaches within one step of the starting elevation qualify. Longer or obstructed routes fall back to ordinary navigation.
- [x] [Local travel](../code/fgame/playerbot_travel.cpp) searches every 350–449 ms while eligible. Travel, stair, corner and investigation queries use the current path tangent. Movement keeps jump, ladder, collision, player yield and stuck handling. An interruption discards the plan. Manual live playback retains sound, threat, damage, grenade and script interruption. Automatic starts, resume, patrol status and the unused mark trimming controls were removed.
- [x] Passed `just check-bots` and all seven suites, including `jump.bhi`. The [travel fixture](../tests/bot_recording/travel.cpp) covers geometry and floor isolation, overlap, provenance, contribution caps, route rejection, stale steps, interruption, fresh entry and fallback. Saturation with 4,096 buckets, 2,014 gestures and 768 places produced 1,044,547 bytes under the 1 MiB cap.
- [x] Isolated FFA runs on `dm/mohdm4`, `dm/mohdm3` and `dm/mohdm6` loaded generation 5 for rules `9658152941218621531` with 403 buckets, 191 gestures, 84,884 gesture payload bytes and zero places. The older snapshot re-encoded to 135,833 bytes. Four bots on `dm/mohdm4` logged 71 travel frames across nine gesture IDs with engine traces. Logs showed listening, investigation interrupted by combat and returns to idle. A manual two-second take completed with mean position error 4.6 units and zero stance mismatch. A hold order interrupted live approach, followed by look and release orders and resumed movement. An empty team model on `dm/mohdm6` (rules `9658078343802316891`) validated with generic movement and engagement. No accepted updates or write failures were reported. All servers stopped.
- [x] Human FFA capture on `dm/mohdm4` with three rushers and mode 3 produced 10,205 samples and 124 windows. No windows remained queued or were evicted, skipped or overflowed. The validated generation 9 model contains 1,230 buckets, 219 places, 739 gestures, 320,236 gesture payload bytes and 485,899 snapshot bytes. The session added BAR and M2 frag gestures. Only older gesture IDs appeared during the original play interval.
- [x] Retested isolated copies with three gunners, mode 0, FFA rules `9658152941218621531` and timescale 4. Confirmed active BAR variant `1453167779` in each comparison. Generation 5 logged no travel steps on `dm/mohdm4`. Generation 9 logged 292 travel frames across 20 new IDs there and 200 across 16 new IDs on `dm/mohdm3`. Both maps logged sound investigation. The second map had no eligible destinations. Runs differed in duration and loadouts. These counts establish use and transfer only.
- [x] Moved the step-height filter ahead of the three route checks. A repeat on `dm/mohdm4` logged two issued goals, both reached within 48 units, and 19 fallbacks. A subsequent Stage 08 run showed a bot leave combat, choose a learned waypoint from its logged position and interrupt the move for a sound.
- [ ] Check individual doors, corners and stairs with a controlled client on both maps and ask how the movement looks. Server logs cannot establish a visual improvement.

### Stage 08 verification

- [x] [Search decisions](../code/fgame/playerbot_tactics.h) use rules and the bot's random stream. They work with an empty model. After the existing response deadline, a lost head-only or elevated sighting can prompt a hold. Other options include pursuit, a lateral approach, relocation under pressure and a short withdrawal followed by a hold. The search uses cached position and aim. It issues each goal once, permits one alternate approach and ends within 3.5 seconds of the sighting. A move without 24 units of progress in 900 ms counts as a failed approach. Two failed cover cycles disable further peeks for the current focus.
- [x] Passed `just check-bots`, including all eight suites and the movement allowlist. The [tactics fixture](../tests/bot_recording/tactics.cpp) exercises alternative sides, window holds, stalled pursuit, quiet sound approach, relocation, feint and expiry. The [motion fixture](../tests/bot_recording/motion.cpp) checks the failure limit and reset. The travel fixture checks that higher floors cannot exhaust the route budget.
- [x] Isolated gunner runs validated generation 9 on both FFA maps with zero accepted updates and zero failures. Logs showed hold, pursuit and feint choices on `dm/mohdm4` and flank and relocation choices on `dm/mohdm3`. Team `dm/mohdm6` with machine guns banned (`dmflags 33554432`) validated an empty model under rules `8457032266944276571`. Gunners joined both teams, moved, engaged and used a rocket. All servers stopped.
- [ ] Verify actual exit paths, a suspected sniper window, sound alone, blocked peeks, hidden opponent movement and script takeover with controlled clients. Check objective and expansion modes and measure 32-bot frame time and memory. Live logs show decisions and cannot establish every maneuver completed.

### Stage 09 verification

- [x] [Attention and personality](../code/fgame/playerbot_attention.h) derive the profile draw, initiative, caution and concentration from the configured bot name and server seed. Profile timing and accuracy remain independent inputs. Occupied attention slows passive spotting. Surprise, competing targets and damage raise stress. The same reaction clock accounts for hesitation and time already spent spotting. Tracking lag can increase by up to 80 ms. Stress affects relocation and drops by 0.12 per second. Takeover, death and spawn clear transient state.
- [x] [Pace](../code/fgame/playerbot_pace.h) uses owned human samples during travel and recent sound investigation. Each context gets up to 64 samples per session within the existing overall allowance. Optional BHI1 model section 5 adds 52 bytes including framing. In patrol then investigation order, each record holds four binary32 weights (walk, run, recent walk, recent run) and a u32 session count. Earlier models start with zero support. The saturated fixture reached 1,044,599 bytes with 2,014 gestures and 491,416 gesture payload bytes.
- [x] Passed the movement allowlist and all nine suites via `just check-bots`. The [attention fixture](../tests/bot_recording/attention.cpp) covers repeatable traits, distraction, surprise, recovery, time reset, filtered samples, legacy and invalid snapshots, confidence, session caps and context changes. Four synthetic sessions per model produced 90 learned walks and 90 learned runs respectively in 100 matched draws. The rest used generic behavior.
- [x] Isolated FFA runs loaded generation 9 under rules `9658152941218621531` with 1,230 buckets, 219 places, 739 gestures and no pace evidence. On `dm/mohdm3` all four bots repeated their traits after reloading the map. Logs showed acquisition, stress, kills and renewed engagement. Team `dm/mohdm6` with `dmflags 33554432` validated an empty model under rules `8457032266944276571`. Gunners joined both sides and used sniper weapons. Capture was off. All test servers stopped.
- [x] On `dm/mohdm4` two one-bot runs imported copies of generation 9 with synthetic all-walk or all-run weights (640 samples, ten sessions each). During seconds 10–40, walk commands occurred on 318 of 344 moving path frames versus 0 of 462. Median observed horizontal speeds were 149 and 176 units/s respectively. The run button changed five and zero times across consecutive 50 ms samples. Routes and interruptions differed. These extreme inputs test the direction of the effect.
- [ ] Verify sustained gait from fresh human capture and assess appearance with a client. Exercise two controlled threats, surprise during listening, script takeover and return, objective and expansion modes, and 32-bot performance.

### Stage 10 verification

- [x] [Match memory](../code/fgame/playerbot_match_memory.h) uses 692 bytes per bot on the Linux test build. Twelve injury or death locations affect patrol zone and learned waypoint scores. The straight segment to a candidate approximates exposure and can differ from the actual route. Nearby hits within three seconds count once per burst. Death upgrades the injury. Risk fades over two minutes and caps at 0.85. Respawn releases the patrol target lock and keeps danger. Death no longer raises enemy suspicion or queues a return to the last known attacker.
- [x] Sixteen opponent and place pairs use recognized visual contact only. A second sighting after a gap of at least three seconds can favor an existing open running gaze direction. The bonus fades over one minute from the earlier contact. No extra traces, target selection or attack commands. Disconnect, slot assignment and team change invalidate the affected habits. Intermission clears and closes match memory. New controllers start empty.
- [x] The [fixture](../tests/bot_recording/match_memory.cpp) covers burst filtering, repeated deaths, elevation, alternate approaches, independent bots, decay, continuous sight, blocked directions, disconnect, slot reuse, team changes, eviction and match end. All ten suites and the movement allowlist passed via `just check-bots`.
- [x] An isolated four-bot TDM run on `dm/mohdm4` validated generation 14 under rules `9658078343802316891` with 2,547 buckets, 415 places and 1,137 gestures. Capture was off. One bot logged death risk 0.45 and later 0.66. Reducing the population to two and restoring four reused slots 4 and 5. A frag limit triggered a map reload.
- [x] Isolated FFA on `dm/mohdm3` validated generation 9 under rules `9658152941218621531` with 1,230 buckets, 219 places and 739 gestures. Intermission logged cleanup for four controllers. After map reload the next match recorded fresh danger. Both test servers stopped.
- [ ] Verify a controlled repeated window sighting and resulting glance, route choices after repeated deaths, a human reconnect, script takeover and 32-bot frame time. The TDM run did not log a repeated position.

### Stage 11 verification

- [x] [Team coordination](../code/fgame/playerbot_team.h) uses a 2,560-byte shared board on the Linux test build. A sender can share a recognized sighting in a 384 × 384 × 128 area. Reports become available after 900–1,400 ms and expire three seconds later. Each listener takes at most the newest unread report per update. Reports raise suspicion up to 0.35. Visible allied fire can suggest a direction to cover. Patrol destinations have renewable 1.5-second reservations and a bounded scoring penalty.
- [x] [Objective decisions](../code/fgame/playerbot_team.cpp) consider the team compass, score, remaining time, surviving allies, bomb side, planted state and [map orders](markdown/03-configuration/03-configuration-bots.md#team-coordination-and-map-objectives). The bot checks reachability before claiming a task and backs off after a failed approach. Only an explicit interaction entity in the normal player Use area enables objective Use. The map controls success. Reports and reservations are transient.
- [x] The [team fixture](../tests/bot_recording/team.cpp) covers delay, quantization, expiry, self and team filters, rate limits, renewal, release, disconnect, late pressure, last survivor caution, bomb role changes, missing markers and expansion policy. The movement allowlist and all eleven suites passed via `just check-bots`.
- [x] In isolated four-bot runs with capture off, FFA `dm/mohdm3` validated generation 9 under rules `9658152941218621531` and recorded 19 focus changes with zero team reports. TDM `dm/mohdm4` validated generation 14 under `9658078343802316891` and logged 12 queued reports and 11 receptions. Round play on the same map validated empty rules `434705520578455643`, logged seven queued reports and six receptions, then restarted the round. These are aggregate events across bots, not delivery rates.
- [x] Custom `obj/Blutstein` validated empty rules `9658079938434754651`. Without map guidance bots patrolled and fought. Temporary guard orders yielded to scripted hold and look, resumed after release and ended on clear. A compass marker alone produced a guard assignment. Two bots reached temporary scripted defusal positions and activated two separate `trigger_use` callbacks. The test scripts ran only in the isolated overlay. Both test servers stopped. The copied model directories matched the originals after testing.
- [ ] Verify a complete map-specific planting and defusal cycle, coordinated movement with human teammates, and frame cost with 32 bots. Expansion assets were unavailable for live Tug of War and Liberation tests. The custom fixture logged missing player model assets. The FFA map reported an unsupported `sunflare` world event during loading.

### Stage 12 verification

- [x] The guarded build, all 11 CTest suites and patch whitespace checks passed. The [aim fixture](../tests/bot_recording/aim.cpp) checks travel gaze priority and scatter eligibility. Generic scatter depends on a visible point directive. Reaction holds and learned corrections bypass it. Running glances fill unclaimed path views. Disabling them also disables the old random side scan. Arrival clips and generic pauses share one cooldown.
- [x] Stage 07 removed autonomous whole-take starts and resume. Manual playback still clears the approach path when stopped. Removed duplicate overwatch flags, the unused look timestamp and three settings with no readers in the tree (`g_bot_strafe_interval`, `g_bot_strafe_random_interval`, `g_bot_tactical_break_dist`). BHI1 and the golden jump recording are unchanged.
- [x] The [learning fixture](../tests/bot_recording/learning.cpp) reopens storage across 1,024 three-minute batches, equivalent to 51.2 simulated hours. A protected take and both slots survive 64 one-byte quota overruns. A separate disposable 3 MiB store rotated a copy of the TDM model for 512 publications, verifying the previous generation each time. The two snapshots and commits occupied 1,664,466 bytes.
- [x] With no concurrent build, the 512 synchronous `Store::Publish` calls took 19.779 ms mean, 21.280 ms p95 and 24.175 ms worst. A separate run during compilation peaked at 73.633 ms, longer than one 20 Hz tick. These timings exclude observation analysis, batch merging and the controller frame.
- [x] An empty four-bot TDM server validated generation zero and remained frozen across rotation from `dm/mohdm4` to `dm/mohdm3`. With the final module and 32 bots, generation 14 remained frozen through `restart`. Switching to FFA on `dm/mohdm6` loaded generation 9 for rules `9658152941218621531` with 739 gestures and zero pace sessions in both contexts. Bots acquired targets after restart and `botlearn resume` restored collection.
- [x] Truncating only the latest TDM snapshot in a disposable copy recovered validated generation 13. While frozen, the server recorded and listed a manual 81-sample bot take, completed playback with mean position error 2.6 units and stopped a live approach on request. Truncating both copies loaded a valid empty model with one reported failure. A temporary map script interrupted the manual approach with hold and look orders. After release the bots issued fallback patrol decisions and accepted another live playback request.

#### 32-bot frame measurements

Linux x86-64 on WSL2, AMD Ryzen 5 5600H, 12 logical CPUs, 3.75 GiB guest RAM, GCC 13.3 Release. Both modules used the same temporary dedicated server with a monotonic timer around `ge->RunFrame`. The timing excludes console output of the samples. Runs are listed in execution order. Each run started in an isolated home with original archives, TDM on `dm/mohdm4`, 20 Hz, four empty human slots, 32 bots, capture off, bot debug off and no custom orders. All bots joined before frame 36. Discard the first 300 frames and take the next 1,000. The load is autonomous and encounters vary. The timer used `CLOCK_MONOTONIC` before and after the game call in `SV_Frame`. Report the arithmetic mean, the 950th sorted sample and the maximum in milliseconds. RSS comes from `/proc/<pid>/smaps_rollup` and fixed sizes from `sizeof(BotController)`.

| Game module | Mean ms | p95 ms | Worst ms | Process RSS KiB | Fixed bytes per controller |
| --- | ---: | ---: | ---: | ---: | ---: |
| Baseline `764bed55`, first run | 3.209 | 4.258 | 6.718 | 83,676 | 2,832 |
| Stage 12 before unused settings and overwatch cleanup | 3.116 | 4.101 | 6.893 | 86,000 | 4,640 |
| Stage 12 final | 4.663 | 6.177 | 9.314 | 85,952 | 4,624 |
| Baseline `764bed55`, repeat | 3.125 | 4.094 | 5.334 | 83,688 | 2,832 |
| Stage 12 final, repeat | 2.978 | 4.191 | 7.085 | 85,952 | 4,624 |
| Stage 12 final, repeat | 2.978 | 4.191 | 7.085 | 85,952 | 4,624 |

The two final runs used identical module binaries. Compared with the repeat baseline between them, mean cost changed by +1.538 ms and −0.147 ms. The first exceeded the 1 ms target. The variation warrants longer controlled runs before declaring the budget met.

Generation 14 under rules `9658078343802316891` validated with 2,547 buckets, 415 places and 1,137 gestures using 491,108 of 491,520 payload bytes. A separate glibc allocator probe measured 1,777,760 additional heap bytes after loading the shared model and copying the learner candidate, rising to 3,699,248 with an encoded buffer and decoded staging model retained. Fixed controller sizes exclude dynamic plans and navigation. RSS is a live process sample.

- [ ] Measure concurrent human capture, query rates, analysis, publication stalls and peak shared and dynamic per-bot memory under sustained play. The bot-only measurements cannot establish the full 64 MiB bound or worst-case frame budget. Earlier controlled human and expansion checks remain open.

### Gesture availability

Rejection counters on `dm/mohdm4` TDM with generation 17 showed that learned gestures rarely started. Sparse weapon data replaced the confidence of its weapon class, examples required the exact weapon variant, and no held lean had ever been stored.

- [x] Confidence never falls below the broader level used as its prior. Movement and view examples carry over within a weapon class when the exact variant has none, with trigger buttons removed. Fire, reload and switch examples stay exact. Probability of an action without a usable example moves to the remaining movement actions, while equipment actions keep their learned rate.
- [x] A lean that outlasts the window is stored with a closing release. Existing models contain few lean examples and gain them from new play.
- [x] Three paired runs of eight bots, 245 simulated seconds each at timescale 5 with capture off. Share of bot time with a learned gesture rose from 1.7–2.2% to 7.3–9.9% for travel, from at most 0.1% to 0.8–1.2% for combat motion and from 0.2–0.4% to 1.9–3.5% for aim. Deaths per minute were 7.4–8.1 before and 6.6–7.4 after.
- [ ] Generation 17 has no machine gun class (BAR, MP44) or heavy class examples. Bots with those weapons still use generic movement. Collect human play with them and judge the result visually.

### Gesture length

Extraction stopped at fixed times (400 ms for most actions, 600 ms for strafes), and routine windows split every two seconds without keeping the preceding play. Stored lengths in generation 17 piled up at those limits.

- [x] A gesture now lasts until the player changes the action, for at most two seconds. Gaps under 100 ms do not end it. Looking around, leaning or firing during a strafe stays part of it. The window that sees the end stores the gesture once per phase. Each window keeps 2.2 seconds of earlier play for this.
- [x] Poses that interpolation reproduces within one unit and one degree are dropped, with segments of at most 250 ms. All control edges stay. The snapshot format is unchanged.
- [x] A blocked movement can keep its first part when that lasts at least 300 ms and ends safely. A longer move into cover stops just behind it.
- [x] The [clips fixture](../tests/bot_recording/clips.cpp) feeds scripted 350–5,000 ms strafes through the recorder at 40 offsets. It kept 185 of 200, each with the exact length. The others ended within about 100 ms of a window boundary.
- [x] Two 180-second simulated runs per model on `dm/mohdm4`. With a scripted library of 700–1,900 ms moves, median travel playback was 750–800 ms. It stayed at 400 ms with generation 17, whose gestures were already cut.
- [ ] Check stored lengths after new human play and judge the result visually. Older cut gestures remain until newer ones replace them.

### Running view

- [x] Removed the scripted side glances of moving bots. They swung the view 30–90° about once a second and made spectating unpleasant. The view follows a learned travel gesture or stays along the path. In two paired runs per build on `dm/mohdm4`, running bots looked off their path 15–16% of the time, down from 39–41%. Corners and learned gestures account for part of the rest.
- [ ] Repeated sightings in `BotBeliefs::MatchMemory` only biased those glances. They are still recorded and no longer change behavior. Use them in another decision or remove them.

### Sustained posture

Spectated BAR bots flicked left and right instead of holding leans. In generation 27, machine gun leans had a median length of 1,850 ms, 45% reached the two-second limit and most went right. Bots leaned for a median of 200–350 ms, evenly on both sides. Learned gestures covered 11–14% of combat time, and about 90% of combat sidesteps came from the older random strafe. Each gesture was also mirrored at random.

- [x] `playerbot_posture.*` alternates leaning, sidestepping and neither, with the shares, lengths and directions of the recorded player. It replaces the random combat strafe and lean, and also leans on ordinary paths. A lean cut by the extraction limit is extended by drawing further examples, up to eight seconds. After a lean the side stays the same for four seconds. With too little evidence the older behavior remains.
- [x] Gestures keep the recorded direction. Bots skip movements under 400 ms. New gestures wait for the end of a lean.
- [x] Three runs of eight BAR bots per build on `dm/mohdm4`, about four simulated minutes each, with the same seeds. With an enemy in sight, leaning rose from 27–31% to 51–60% of the time, 64–79% to the right instead of 46–62%. Median lean length rose from 200–350 to 850–1,050 ms, including leans cut by losing sight. Sidestep changes fell from 36–49 to 8–12 per minute. Learned combat gestures now cover 2–3% of that time.
- [ ] Judge the result visually. The choice of side ignores nearby cover.

### Diagonal movement

Players often hold forward and a strafe key together, to round a corner or look elsewhere. In generation 29, two thirds of the BAR strafing time was 35–60° away from the view. Bots almost never did this. Only 3 of 30 untargeted BAR strafes passed the playback limits, because a diagonal leaves the path by more than 48 units.

During patrol and investigation, the view follows the path between recorded gestures unless another aim directive takes priority. Learned leans still apply. Keep `g_bot_run_gaze 1` to use the recorded view during travel gestures.

The earlier `GlideView` experiment converted sustained strafes into sideways looks between gestures. Spectators saw frequent turns even in narrow corridors and small rooms, so the controller no longer applies those offsets.

- [x] Three runs of eight BAR bots on `dm/mohdm4` per build during the experiment, about 14–16 bot minutes of patrol movement each, with the same seeds. Time spent running at least 35° away from the view rose from 14–17% to 26–29%. Mean view speed was 60–65 degrees per second before and 63–67 after. Sudden turns stayed at 65–71 per minute.
- [ ] Check in spectator mode that bots look ahead between gestures in corridors and small rooms while retaining recorded turns during gestures.

### Controller maintenance and server checks

The frame pipeline and final command submission remain in `playerbot.cpp`. The same controller now defines its combat perception and engagement methods in `playerbot_combat.cpp`, sound and reaction methods in `playerbot_investigation.cpp`, patrol and overwatch methods in `playerbot_patrol.cpp`, grenade methods in `playerbot_grenades.cpp` and script controls in `playerbot_script.cpp`. The guarded build checks movement side effects across all `playerbot*.cpp` files.

`BotPriority` holds the channel rules used by `ResolveIntents`. An active grenade escape owns movement even if combat also requests a destination. The script pass remains last. `BotHistory` records categorical changes after this pass. See the [server commands and survey settings](markdown/03-configuration/03-configuration-bots.md#automatic-tactical-positions).

Use `BotSpatial` for direct bot collision traces and path availability tests. It records frame peaks and level totals. Reserve optional batches before running them. The 128-trace allowance is shared across the level each frame. Survey work takes at most 68 of these traces. Existing movement, perception and obstacle checks continue when the optional budget is exhausted. Separate engine sight tests, actual path construction and the internals of Detour are outside these counters.

The survey interleaves polygon indices to cover more of a tile early. A 128 × 128 × 96 cell keeps a candidate with a long sightline and low or rear cover. These are geometric hints. Existing live team memory checks the path, reach, score, occupancy and reuse delay. Recast path tests reject partial paths. Overwatch approach checks include elevation and reuse a matching active route for up to 500 ms. A failed check or lost path triggers a fresh check on the next frame.

Run the following checks after configuring a build with tests enabled.

```sh
just check-bots
just test-bot-server 8 dm/mohdm4 --survey
just test-bot-server 8
just test-bot-server 16
just test-bot-server 32
```

The server recipe uses Python 3, GNU timeout and the original Pak0–Pak5 archives. It runs offline at 20 Hz with a fresh temporary home, four human slots and capture off. It checks team joins, the candidate count and a decision history from slot 4. The survey variant makes every eligible patrol choice tactical. It requires a generated position to be selected and reports how many selected slots logged arrival. Encounters vary, so run several trials before drawing conclusions about play quality or performance.

The timing sample uses 360 engine frames after the first 100 and all joins. The integer-millisecond `com_speeds` field `gm` includes the server simulation loop and ping updates. It can cover multiple simulation ticks and differs from the earlier timer around `ge->RunFrame`. The benchmark includes progressive survey work and does not wait for the full map to be scanned.

#### Tactical survey verification

The guarded build and 15 CTest suites passed. Accelerated offline TDM runs with eight bots completed the survey on `dm/mohdm3` (1,007 candidates), `dm/mohdm4` (1,480) and `dm/mohdm6` (466). The server switched from the first map to the third in the same process. A separate normal-speed `--survey` run on `dm/mohdm4` selected seven team slots and logged arrival at five during the check.

The table reports one 360-frame sample per build and population on `dm/mohdm4` with default patrol settings and the Release build. The reference used the module from `e2fe81f6` with the same timing protocol and no checks for the new commands. All times are milliseconds. There was other activity on the host, including overlapping local server runs. These are smoke measurements. They cannot establish a speedup or a worst-case budget.

| Bots | Reference mean | Reference p95 | Survey build mean | Survey build p95 | Survey build max |
| --- | ---: | ---: | ---: | ---: | ---: |
| 8 | 0.38 | 1 | 0.49 | 1 | 2 |
| 16 | 1.18 | 2 | 1.13 | 2 | 3 |
| 32 | 2.54 | 4 | 2.30 | 3 | 5 |

Human clients, scripted objectives, legacy navigation, expansions and custom maps remain unverified for this change.

### Voluntary combat cover

`playerbot_cover.h` owns the decision thresholds and approach, hold and cooldown timers. `playerbot_cover.cpp` uses the contact observed in `RefreshAttackState`, submits a combat intent and rechecks the chosen posture. `playerbot_cover_query.cpp` checks up to seven candidates against live geometry. Each attempt reserves at most eight traces, and a recheck reserves two. The shared directional masks in `playerbot_tactical_map.h` only suggest a candidate. The local search works with an empty cache. Combat decisions run before the background survey spends the remaining optional allowance.

`just check-bots` includes the cover policy, query and tactical map fixtures. Run `just test-bot-server 32 dm/mohdm4 --cover` for an accelerated TDM check. It uses a 250 ms fixed time step per engine frame with 20 Hz simulation ticks and reports observed plans, confirmed shelter, crouching and reload states. It requires at least one confirmed shelter. Map layout and random encounters affect counts. Use the ordinary server recipe for timing.

### Local visual playtest

Run `just playtest` from the repository root and connect with `connect 127.0.0.1:12214` in the client console. The recipe builds the bot module and dedicated server, then combines the original archives with the maps, mods, scripts and bot profiles from `~/dev/MOHAA_PN_server/main` in a temporary directory. It starts eight bots on `dm/mohdm4` in team deathmatch without forcing a profile. Use `just playtest dm/mohdm3 3` for three bots on another map. Set `MOHAA_DIR` to the directory containing `main` if the original archives are outside `~/MOHAA` and `~/dev`. Set `PLAYTEST_ASSETS` to override the PN server root. The recipe leaves the production server configuration inactive. Use `just server-clean` for the original archives alone.

Check the startup output for a valid model and collection status. Mode 1 collects human play and saves automatic patrol recordings. Spectating alone adds no movement samples. After disconnecting, enter `botlearn save`, `botlearn validate`, `botlearn stats` and `quit` at the server console. The next launch reuses `.playtest/main/bots/learning/`. A fresh checkout starts empty. Keep the entire private directory backed up before cleaning ignored files. Each launch replaces `.playtest/server.log`, which can contain client information and console input.

### Chained patrol tracks

A completed patrol track can lead straight into another one. `playerbot_take_selection.h` lists entry points along each track and scores them by distance, turn, arrival direction, speed and stance. The choice is weighted at random among the best entries, one per track. A bot that already moves along the recorded direction joins within 40 units without stopping, or 24 when it has passed the entry point, after a hull trace.

In team modes a bot skips a track that would cross a teammate's running track at about the same time. A chain also needs a walk of at most 480 units along the navigation mesh, since a nearby entry can be a long way around a wall.

The `bot_take_selection` fixture covers entry points, scoring, ranking and crossings. In six 75-second TDM matches with 8 bots on `dm/mohdm4` and 127 usable tracks, 62 chains reached their entry in 0.5 s (median) and 2.2 s at most. 29 of them joined without stopping, and no playback was blocked. With 32 bots, four matches with chaining had 8 blocked playbacks and four without had none, so crowded maps still need work. The mean game time per frame did not rise. How it looks to a player is not verified yet.

### After a fight

Bots can replay what a human did in the seconds after the last shot, once they killed an enemy or gave up a search. `Extract` keeps the quiet time after a shot until the player runs off, up to six seconds, and drops moments with a jump, a grenade or a use press. `Cost` weighs the outcome, the recorded spot, duration against caution, stance and weapon. A route is checked with hull, ground and lean traces from the shared budget over several frames, then the bot falls back to playing the moment in place.

After a kill the bot still looks for another enemy for 250 ms. Departures within 600 ms are not replayed, so lingering is overrepresented among the moments and `g_bot_aftermath_chance` makes up for it.

Recordings gained an optional section with weapon, kill and reload events. Earlier readers skip it.

The `bot_aftermath` and `bot_recording` fixtures cover extraction, choice, adaptation and the new section. How it looks to a player, and events recorded from a human rather than from a bot, are not verified yet.

On `dm/mohdm4` with 16 bots, 52 TDM matches of 100 to 105 seconds were compared, half of them with the feature off. A bot that got a kill died within five seconds in 22.5% of cases with it and 18.8% without. The 95% interval of the difference runs from -0.5 to 8 points, so a small increase is not ruled out. Mean game time per frame was the same. Half of the moments that ended early did so on a visible enemy, and few play on their recorded spot.

### Implementation and verification workflow

1. Read the current controller guidance and run `just --list`. Keep movement side effects within the existing allowlist. Refresh CMake with `just reconfigure` after adding or removing translation units. Use `just bots` for guarded builds and `just check-bots` for guarded builds, CTest and whitespace checks.
2. Add deterministic fixtures to the project's test setup for pure data, decoding, weighting, geometry and time advancement. Include malformed lengths, unsupported versions, overflow, non-finite numbers, missing sections, invalid local IDs and discontinuities. Fuzz only the local data parser with bounded synthetic fixtures if needed.
3. Exercise an isolated server with `just server-clean dm/mohdm4 1` when original assets are available. Also use `dm/mohdm3` and `dm/mohdm6`, then team, objective, expansion and custom fixtures with appropriate assets and game types. Never write test data to production. Record skipped environments explicitly.
4. For each stage report build status, deterministic fixture results, maps and rules exercised, resource counters, unresolved failures and fallback behavior. Verify original clients and script orders still work. Do not use kill counts or a human-likeness score as release gates.
5. Update the progress summary, stage status and verification notes with each stage. Keep unchecked items visible until verified. Update controller documentation and command help as code changes land.

### Combat exposure and approach risk

The voluntary cover plan permits one checked exposure after settling. The server applies a simplified horizontal lean to the bot's eye offset using the actual movement angle, a 28.7-unit pivot and camera clearance. It omits client bob and view interpolation. The optional budget includes up to seven traces per lean probe, four per standing probe and two for the eye offset. Perception and normal weapon checks still govern firing.

Personal match memory combines the incident location and a short directional estimate by taking their maximum per injury. The latter uses two widening samples at 128 and 320 units towards incoming gunfire, fading over 12 seconds. Patrol and search use the same bounded risk. A search compares up to three lateral goals and one surveyed retreat per side, checking ground, bans and reachability before issuing movement. A protected intermediate stop must add at most 15% straight-line distance and cannot extend the 3.5-second deadline.

Use `just test-bot-server 32 dm/mohdm4 --cover` for aggregate exposure, return, flank, relocation and intermediate waypoint counts. A return request alone does not confirm protection. The check counts a fresh shelter message for the same bot before its next plan. Encounters vary, so individual maneuvers may be absent from a short run. Add `--samples 1200` for a longer run within the recipe’s 120-second timeout. The tactics, match memory, cover and cover query fixtures exercise deterministic policy and clearance cases.

### Stepping back out

A bot whose own sidestep or retreat hid the enemy returns to where it last stood in view of it, instead of searching as if the enemy had left. It waits 0.3 to 1 s depending on caution, and 1 to 1.5 s longer when wounded or nearly out of ammunition, reloading if needed. It then steps out aiming at the last seen point and watches for 1 to 1.5 s before the ordinary search starts with its full duration. A hit while hidden cancels it. It is not used while the bot works on an objective.

With `g_bot_debug_reaction 1` the server prints `repeek in` and `ends repeek`. A repeek without an end line means the enemy came back in sight, or that the fight was cut short by a grenade, an order or a death. The tactics fixture covers timing and limits. How it looks in the game and how often it happens are not verified yet.

### Multiplayer team coordination

Run `just test-bot-server 32 dm/mohdm4 --team --samples 750` for accelerated TDM. The check requires a delayed report to reach a teammate. It counts receptions per listener, support watches, role assignments during searches and rejected sector candidates. A moving, wounded ally counts in both watch categories. A flank assignment is a decision before path validation. It does not confirm arrival. Use ordinary timing runs separately.

- `playerbot_support.h` limits a visible teammate to one responder. The observer retains the original bearing and may pause only on idle frames. Hostile damage in `Player::Pain` can cue witnesses of a human or bot. Each affected slot has a 750 ms notification cooldown. Visibility checks draw on the optional spatial budget.
- `playerbot_roles.h` matches one of four recently delivered reports to the listener's own sighting. A shooter can reserve the hold role for an area it already reported after the radio delay. A search can reserve a hold or flank for 1.5 seconds. Losing a route, reacquiring the target or handing over control releases search roles. The normal search lifetime still applies.
- `playerbot_team.h` scores nearby patrol destinations and checks observation sectors on the same floor. In round and objective play the live team counts adjust route caution and restrict flanking when outnumbered. No teammate's target pointer, movement history or learned combat record enters the shared board.
