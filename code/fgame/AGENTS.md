# Bot System Guide

This directory contains the current multiplayer bot system. Use this file as the working contract when changing bot behavior in `code/fgame/`.

## Scope

The active bot system lives primarily in:

- `playerbot.h` / `playerbot.cpp`: `BotController`, intent types, mode transitions, event hooks, frame updates, weapon selection, spawn/death handling.
- `playerbot_movement.cpp`: pathing, obstacle handling, jump logic, attractive nodes.
- `playerbot_rotation.cpp`: aim and turn dynamics.
- `playerbot_beliefs.h` / `playerbot_beliefs.cpp`: belief-map storage and patrol targeting.
- `playerbot_strategy.h` / `playerbot_strategy.cpp`: strategy helpers layered on top of controller state.
- `playerbot_profile.h` / `playerbot_profile.cpp`: `BotProfile` and `BotProfileManager` — per-bot behavioral parameters loaded from `main/bots/profiles/*.cfg`.
- `playerbot_tactical_memory.h` / `playerbot_tactical_memory.cpp`: `BotTacticalMemory` — overwatch spot storage and scoring, shared across both teams per map.
- `playerbot_sequence.h` / `playerbot_sequence.cpp`: recorded sequences — `BotSequenceManager` (recorder, `.bhi` files, `botseq` command) and `BotSequencePlayback` (track following, executed through `BotTacticalMode::Sequence`).
- `playerbot_places.*` collects owned human samples by map, geometry and elevation. `PatrolWaypoint` scores nearby approaches and tests the best candidates before issuing a normal move goal. Keep visits and exposure separate.
- `playerbot_travel.*` owns the current path-relative gesture. Query with `target=false` and use the same entry tangent for adaptation, clearance and execution. Resolve travel below combat, hazards, scripts, manual playback and reaction looks. Always run `MoveThink` for travel. Its return value permits refinement only on ordinary path frames. Keep jump and obstacle handling in movement. Discard interrupted plans and choose again from the current pose.
- `playerbot_view.h` defines aim directives. Resolve travel gaze only on an unclaimed path view. Without a gesture the view stays along the path. Do not add scripted side glances while moving, they make spectators sick. Keep the path view when `MoveThink` vetoes refinement. Only apply profile scatter to a visible combat point.
- `playerbot_door.h` finds the way around the leaf of an open rotating door, without engine code. The navigation mesh ignores doors, so paths can go through a leaf. `BotMovement::StartDoorDetour` checks the way with hull traces. Without room, `ShouldUseOpenDoor` lets `CheckUse` close the door.
- `playerbot_look_clips.h` / `playerbot_look_clips.cpp`: `BotLookClips` — look-around clips cut from the takes of every map (bot stands still, turns through 45° or more), and the turn/hold measures that compare bot look-arounds with them (`botseq lookclips`).
- `playerbot_recording.*` owns the BHI1 container and sequence codec. The golden fixture is `tests/bot_recording/jump.bhi`. Change the schema version for incompatible changes.
- `playerbot_observation.*` samples multiplayer humans before patrol filtering. It receives authoritative weapon, damage, death, sound and objective events. `playerbot_combat_record.*` owns the bounded tracks, local participant IDs and closed windows. Keep these records out of live bot decisions. Run `botseq capture` at the server console for aggregate counters.
- `g_bot_autorecord` defaults to 1 for human observation and patrol recording. Mode 0 disables automatic capture. Mode 3 persists human aggregates and short local gestures without raw combat windows. Modes 1 and 2 also write human patrol takes, with diagnostic bot takes in mode 2.
- `playerbot_combat_analysis.cpp` extracts overlapping phases and human action transitions. `playerbot_combat_model.*` owns bounded session counts, provisional style groups and read-only estimates. Never serialize connection keys or publish a style from fewer than three sessions.
- `playerbot_combat_clips.*` extracts owned human actions before the observation window is released. The model shares immutable gestures across generations. `Library::Adapt` requires a clearance callback (use `CheckRoute` in the game) and returns an owned plan or no match. Prefer an exact weapon example. Otherwise borrow movement and view from the same weapon class, with trigger buttons removed. Fire, reload and switch examples stay exact. `ExtractGesture` follows an action from the pose before it to its real end, with a 100 ms tolerance (250 ms between trigger pulls) and a two-second limit. It returns nothing while the action continues, so the next window can take it from its retained history. Use `Shorten` to cut a plan. Pass `Usable` to `SampleTransition` so an action without an example does not waste the attempt. Consume ordered transitions once through intent builders.
- `playerbot_combat_aim.*` owns the sampled response clock, pending switch, delayed visible points and active angular correction. `RefreshAttackState` is the sighting boundary. Use cached `lastAim` and `lastPos` on loss. Aim-only selection checks angular compatibility and discards all motion and controls. Never reuse that check for movement. `TrackAngles` consumes the resolved correction with a speed and acceleration limit. Skip profile scatter and `TurnThink` for that directive.
- `playerbot_posture.*` owns leaning and sidestepping between gestures, in combat and on ordinary paths. Durations, sides and shares come from stored examples. Call it through `AdvancePosture` on each frame that uses it, since it lapses after 200 ms. Do not start a gesture during a lean, and do not mirror gestures at random. On ordinary paths, only apply the lean between gestures. A sampled strafe neither offsets the path view nor blocks the next travel gesture.
- `playerbot_combat_motion.*` owns one local combat plan per bot. Build requests from the delayed sighting after the response deadline. Use `CheckRoute` on the adapted route and from the current pose on every step. Only a verified cover cycle can continue on cached evidence. A motion frame owns its joint angular correction. Release the separate aim plan without clearing sighting history. Cancel movement on takeover, weapon change, lost focus or failed clearance.
- `playerbot_tactics.h` owns the bounded search after sight loss. Advance it in `AdvanceSearch` only after reaction and verified cover motion permit. Probe from the current pose toward cached `lastPos` and `lastAim`. Keep one alternate, a fixed lifetime from the last sighting and separate movement recovery. Reset on takeover or renewed visibility. Failed peek counts survive brief occlusion and clear on focus change.
- `BotTactics::Repeek` steps back out when the bot's own movement hid the enemy. `RefreshAttackState` notes where the bot stood while it saw the enemy, `FindRepeekSpot` compares static sight lines to the last seen point, and `AdvanceRepeek` waits, moves and watches before `AdvanceSearch`. Never trace to the enemy's current position. Two attempts without a new sighting at most. Clear it wherever the search is cleared for a new life, kill or takeover.
- Carry `MotionRequest` through combat intent and resolution. Apply it in `BotMovement::ApplyMotion` using final view yaw after rotation. Path movement owns other autonomous frames. Keep script commands, hazards, manual sequences and engine weapon checks authoritative. A learned fire pause can suppress a legal request. Switch actions use the outgoing variant for learning and a valid alternative from inventory at execution.
- `playerbot_learning.cpp` drains observations through the game-thread lifecycle and handles server-only `botlearn` commands. `playerbot_learning_store.*` validates BHI1 model snapshots and two commit slots under the writable learning directory. `playerbot_container.h` shares section framing with the sequence codec. Keep aggregates separate from patrol files and avoid exposing raw events to controllers.
- Automatic takes last up to 25 s. The manager rotates `rec_NNN` files by route diversity at `g_bot_autorecord_max` per map. Only automatic human takes feed stationary look clips. Automatic patrols use same-team human tracks via `playerbot_patrol_takes.*` and share the choice with tactical positions and ordinary navigation. `playerbot_take_selection.h` scores the entry points of a take from the bot's position and motion. `TryChainPatrolTake` starts the next take in the frame where one completes, after refreshing team tasks. `BotSequencePlayback::CanFlowIn` alone decides whether the bot joins without stopping. `MeetsAllyTake` keeps teammates off crossing tracks, without it chained bots block each other in narrow places. Preserve live and rehearsed playback and the BHI1 codec.
- `playerbot_aftermath.h` cuts and adapts what humans did after their last shot, without engine code. `playerbot_aftermath_moments.h` stores the moments, filled by `BotLookClips::Refresh` from uncut takes. `playerbot_aftermath.cpp` runs them: `FightEnded` draws once per fight, `RefreshAftermath` starts, `EndSequence` reports every end. Check routes with `CheckRoute` and reserve traces first. Use `InterruptSequence` for stimuli, so that an interrupted patrol take can still be rejoined. Team state stays alive during an aftermath, unlike during other sequences.
- `playerbot_master.cpp`: controller manager ownership and ticking.
- `g_bot.cpp` / `g_bot.h`: bot creation, restoration, removal, and game-facing glue.

## Core Architecture

Each bot is a `Player` plus a `BotController`.

- `g_bot.cpp` creates or restores the bot entity.
- `BotControllerManager` creates one `BotController` per bot player and ticks it every frame.
- `BotController::Think()` builds a `usercmd_t` and `usereyes_t`, then forwards both into `G_ClientThink`.
- `Player` delegates feed lifecycle and combat events back into the controller:
  - `delegate_spawned`
  - `delegate_killed`
  - `delegate_damage`
  - `delegate_gotKill`
  - `delegate_stufftext`

Keep controller logic server-side and deterministic. Avoid UI-style or menu-style flows in bot code unless the `Player` API requires it.

## Data Ownership Rules

Preserve the current separation of responsibilities:

- Durable combat/tactical/perception state updates belong in `BotController` refresh/advance stages.
- Per-frame decisions belong in `BotController` intent builders and resolver code.
- Motion/path execution belongs in `BotMovement`.
- Aim smoothing and turn behavior belong in `BotRotation`.
- Spatial suspicion and patrol memory belong in `BotBeliefMap`.
- Weapon selection and spawn persistence belong in `BotController` and `g_bot.cpp` (via userinfo).

Grouped state structs in `playerbot.h` exist to avoid partial resets. Prefer extending those structs over scattering new ad hoc fields across the controller.

## Intent Pipeline Expectations

The current runtime path is layered:

- `RefreshPerceptionState()` is the durable state update pass for attack/curious/grenade/patrol tracking.
- `BuildPerceptionSnapshot()` is read-only and gathers condition results plus short-lived reaction data from current state.
- `UpdateModeTransitions()` updates explicit engagement/tactical/hazard modes for debug visibility and state cleanup.
- `AdvanceCombatStateAndBuildIntent()`, `BuildHazardIntent()`, and `AdvanceTacticalStateAndBuildIntent()` each produce a per-frame intent value while advancing their owned controller state.
- `ResolveIntents()` is the single place that decides precedence between layers.
- `ExecuteResolvedCommand()` is the only place that should write final move goals, aim directives, lean/run flags, and attack buttons.

Avoid direct movement or rotation writes from perception/event handlers. Event handlers should update durable state, belief state, enemies, timers, or short-lived reaction inputs, then let the next frame's resolver decide the final command.

## Layer Ownership Rules

Keep layer responsibilities explicit:

- Combat owns target choice, fire requests, combat strafing, crouch/lean preferences, and combat-facing aim targets.
- Tactical owns idle patrol, curious investigation movement, overwatch anchoring, and non-combat look behavior.
- Hazard owns safety-driven movement overrides such as grenade avoidance.
- Movement and rotation remain execution backends; they should consume resolved requests, not absorb competing decisions from multiple call sites.

If two features need the same output, resolve the conflict in `ResolveIntents()` instead of letting both write directly to `movement`, `rotation`, or `m_botCmd`.

For bot-controller movement changes, run the guarded helper from the repository root:

```bash
just bots
```

For the fuller build, CTest, and patch-whitespace check, run `just check-bots`. These recipes invoke `misc/check-bot-build.sh`, which enforces the direct `movement.*` side-effect allowlist before building `game` with Ninja and redirecting compiler output to `build.log`. Update the allowlist only when a new direct movement mutation is intentionally part of the execution/script/lifecycle boundary.

## Spawn, Respawn, and Persistence

Current behavior:

- Weapon selection is handled in `BotController` (`CheckValidWeapon`, `FindWeaponWithAmmo`).
- Model and team are persisted across map restarts via `G_SaveBots`/`G_RestoreBots` in `g_bot.cpp`, which saves and restores the full `userinfo`.
- The bot keeps its initial model instead of re-randomizing on each death.

If you change spawn behavior, verify all of:

- first spawn
- normal death/respawn
- team join / auto-join
- bot restore paths

Weapon selection must remain compatible with the strings accepted by `Player::EventPrimaryDMWeapon`.

## Belief Map Rules

The belief map is persistent bot memory for likely enemy presence.

- Initialize it from map spawn bounds.
- Seed it from enemy spawn points on spawn.
- Update suspicion from sounds and sightings. Keep personal danger and repeated recognized sightings in `BotBeliefMap::match`. Score approaches and existing gaze rays only. Never sample an unseen attacker’s transform.
- Preserve danger through respawn. Forget opponent habits on disconnect, slot assignment, relocation and team change. Close match memory at multiplayer intermission. Keep it out of team tactical memory and learning snapshots.
- Decay and visibility clearing happen every frame.

If you add new perception inputs, prefer feeding the belief map rather than adding separate one-off patrol heuristics.

## Teams and objectives

- `playerbot_team.*` owns delayed team reports, route claims, mode policy and objective intent. Publish only recognized visible contacts. Consume approximate reports as suspicion. Never share a target pointer or expose these records to learning. Disable coordination in FFA.
- Keep claims short and release them at takeover, death and slot changes. Match the team compass selection in `Player`. Only a named interaction entity from `level bot_setobjective` may request autonomous objective Use. Require `Player::canUse(entity, true)`, preserve ordinary button processing and let the map script decide success. Preserve direct bot script controls and manual sequences.

## Stuck Detection and Zone Banning

`BotMovement` runs a sliding-window stuck check every second. When the bot's total displacement over the window falls below a threshold it is considered stuck. On getting stuck the movement layer calls back into `BotController`, which records a `BotBannedZone` (`m_bannedZones[]`) centered on the current position. Path planning skips waypoints whose closest approach falls inside any active banned zone. Bans expire after `BOT_BANNED_ZONE_DURATION_MS`; the oldest slot is recycled when the fixed-size array is full.

Key invariants:
- Stuck detection lives in `BotMovement`; zone recording lives in `BotController`.
- Do not add new stuck workarounds outside this path — feed them through the same ban mechanism.
- Chase recovery (re-engaging an enemy after losing LOS) is separate from stuck recovery and is managed in `AdvanceCombatStateAndBuildIntent()`.

## Weapon Selection API

`Player::EventPrimaryDMWeapon` accepts these strings: `"shotgun"`, `"rifle"`, `"sniper"`, `"smg"`, `"mg"`, `"heavy"`, `"landmine"`, `"auto"`. A banned category leaves `pers.dm_primary` empty without error — callers must retry with `"auto"` if the first attempt fails (check `pers.dm_primary[0]` after the event).

## Cvar-Dependent Initialization

Global constructors in fgame run before `G_InitCvars()` registers cvars. Any class that reads cvar values at construction time will see null pointers. Defer cvar reads to a method called from `BotManager::Init()` (or equivalent post-cvar hook), not from the constructor.

## Bot Profile System

Each bot is assigned a `BotProfile` at first spawn (`m_bFirstSpawn`) and retains it for its lifetime. Profiles are loaded by `BotProfileManager::LoadProfiles("bots/profiles")` called from `BotManager::Init()`.

- Profile files live in `main/bots/profiles/*.cfg` — flat `key value` format, `//` and `#` comments
- `BotProfileManager::PickProfile()` uses a stable weighted draw in sorted profile filename order; `g_bot_profile_override` forces a named profile for testing
- The default profile (used when no files exist) is populated from live `g_bot_*` cvar values inside `LoadProfiles()`, preserving any server-operator tuning
- Profile fields cover: aim tuning (fed into `BotRotation` via `SetAimParameters()`), combat timing, weapon preference, crouch chance, and aim spread
- Weapon preference falls back to `"auto"` if the preferred category is banned — see Weapon Selection API above

## Attention and pace

- Build `Personality` from the bot name and `g_bot_style_seed` once at first spawn. Keep these draws independent of difficulty, model publication, slot changes and the per-life random stream. Never use a human identity.
- Advance `Attention` in perception. Sample hesitation once inside the existing reaction clock after visibility or damage evidence. Preserve recognition grace, delayed sightings and cached contact limits. Stress and pace choices clear on takeover and life boundaries.
- `playerbot_pace.h` checks intended gait against horizontal velocity and expected unimpeded speed. Use `ps.walking` only for ground contact. Store capped aggregate weights in optional model section 5. Resolve pace on ordinary paths and discard incompatible gestures. Apply the run button only when `MoveThink` permits refinement. Preserve listening, quiet approach and higher priority commands.

## Editing Guidance

When changing bot behavior:

- Trace the full lifecycle, not just the local method.
- Check interactions with `Player` respawn and weapon-selection code.
- Preserve debug cvar behavior where it already exists.
- Prefer small, explicit state additions or intent fields over hidden side effects.
- Keep snapshot construction read-only. If state must advance, do it in the explicit refresh/advance stages instead of query helpers.
- Keep decisions as data where practical: compute intent first, mutate engine-facing objects at the edge.
- Make impossible combinations harder to represent by extending the explicit mode/intent structs instead of adding unrelated controller booleans.
- Keep comments factual and short. The bot code already carries a lot of historical commentary.

## Verification Checklist

After meaningful bot changes, validate at least these cases:

- `./misc/check-bot-build.sh` passes for bot-controller movement changes.
- Bot spawns and joins a team.
- Bot receives a valid weapon and can recover from banned weapon categories.
- Bot respawns without losing required persistent state.
- Bot still acquires enemies, moves, and fires.
- No delegate registration/removal regressions were introduced.
- No belief-map initialization regressions were introduced on fresh map load.

If you touch weapon selection or bot restore, also verify invalid or unsupported weapon strings in `CheckValidWeapon`.
