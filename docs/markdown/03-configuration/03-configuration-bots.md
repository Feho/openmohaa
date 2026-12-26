# Bot settings

## Global settings

### `g_bot_initial_spawn_delay`

- **Default**: 0
- **Type**: float (seconds)

#### Description

This sets how long the game should wait before spawning bots after loading a new map.

#### Usage

- `0`: Bots spawn instantly at map start (default).
- `5`: Bots spawn 5 seconds after the map begins.

#### Notes

- Applies only once when a new map has finished loading. It is not triggered on restarts or between rounds.
- Doesn't affect individual bot respawns during gameplay.

## Altering behavior

There is no skill system yet, however some settings can be modified to alter bot difficulty:

### Personal match memory

Bots remember where they were hurt or killed for up to two minutes, including across respawns. Repeated danger lowers the patrol score for approaches through that area. The bot can still cross it.

This works with capture off. Each bot keeps its own history in memory until match end. Nothing is written to the learning model. Set `g_bot_debug_reaction 2` briefly to log local risk at death, repeated sightings and match cleanup. A repeated sighting alone does not establish that the bot looked back.

### Team coordination and map objectives

In team modes, bots share approximate areas where they saw an enemy after a delay of 0.9–1.4 seconds plus the listener’s next update. Reports only influence suspicion. A bot can also cover the direction a visible teammate fires. Patrols favor destinations outside areas already claimed by teammates. Round play gives more weight to danger, especially for the last survivor. A team trailing in the final 45 seconds takes more risks. Free-for-all disables team coordination.

One idle bot can briefly watch the direction a visible teammate is facing after the teammate fires within 1,024 units or takes hostile damage within 768 units. This also works for human teammates. The bot waits 150–330 ms and watches for up to 750 ms, or 1.2 seconds for an advancing or wounded ally. It avoids stopping directly in front of the shooter. The cue does not identify a target or authorize a shot.

After losing sight, a bot can coordinate with a teammate covering the reported area. It needs a recent delayed report that matches its own last sighting. One bot can watch while another tries a side route. In round and objective modes, outnumbered bots avoid flanking. Nearby overwatch positions favor different viewing directions. Patrol waypoints within 256 units of an allied reservation receive a distance penalty.

Set `g_bot_debug_reaction 2` to see `support watch ally` and `search role` decisions. With `g_bot_debug_tactical_spots 2`, the `conflicts` field counts rejected observation posts.

Objective, Tug of War and Liberation can use the current team compass marker. One bot per side can claim an objective approach. The bomb side and planted state inform planting, guarding and defusal. A marker permits approach and observation only. If the map provides no usable guidance, bots continue ordinary play.

Map authors can register one task per side using `level bot_setobjective <team> <task> <stand> <look> [usable]`. Both vectors are world positions. Choose a reachable standing position and a point to face. Teams are `allies` and `axis`. The available tasks in debug number order are `plant` (1), `defuse` (2), `guard` (3), `advance` (4) and `rescue` (5). For example, a map script with a bomb trigger can assign these tasks when the bomb is armed.

```text
level bot_setobjective axis defuse local.stand local.look local.bomb_trigger
level bot_setobjective allies guard local.cover local.entrance
```

Only supply an entity for an interaction. Guard takes no entity. The bot holds Use for up to ten seconds while the supplied entity is in the normal player Use area. The map script owns the result and should replace or clear the task when the objective changes.

```text
level bot_setobjective axis clear
level bot_setobjective allies clear
```

Explicit tasks also work in Team Deathmatch and Team Rounds. Free-for-all ignores them. To assign a carrier and an escort independently, pass a bot player entity in place of the team. Renew each individual order every half second while needed. It expires after two seconds, on death or on a team change. A personal task overrides the team task for that bot and leaves the shared team slot available.

```text
level bot_setobjective local.carrier plant local.stand local.look local.bomb_trigger
level bot_setobjective local.escort guard local.cover local.entrance
```

Use `level bot_setobjective local.carrier clear` to cancel an individual assignment immediately.

Orders are scoped to this level. Direct bot script controls take priority. After release the bot evaluates the current task again. Use `g_bot_debug_reaction 2` briefly to see queued and received reports, assignments, arrivals and Use attempts. Check the map’s own trigger or objective state to confirm completion.

### `g_bot_style_seed`

The default is `1`. The server uses this integer and the bot's name at first spawn to select a weighted profile and stable traits. Keep names, profile files and seed unchanged to repeat the selection across restarts. Bots with identical names share the same draws. Set `g_bot_profile_override` to force a profile. Its reaction and aim settings can change independently of the bot's initiative, caution and concentration.

During play a competing threat or unexpected sighting can delay a reaction. Injury also raises stress. Stressed bots track with more delay and may relocate after losing sight. Stress fades over about eight seconds from its maximum and clears on respawn.

After killing the enemy it was fighting, a bot keeps its view in place for about 0.25 to 0.65 seconds before it turns to another one, and its next shot waits as long. Profiles with a longer `reactionMinDelay` and less focused bots take longer. With `g_bot_debug_reaction 1`, the server console logs this wait.

With a submachine gun or a machine gun, a bot that was firing when its enemy died keeps firing for 50 to 90% of that time, whoever made the kill. It stops early if its view turns away, a teammate steps into the line of fire, the clip runs out, or it has a grenade to avoid. `g_bot_debug_reaction 1` logs this too.

### `g_bot_attack_burst_min_time`

- **Default**: 0.1
- **Type**: float (seconds)

#### Description

Minimum time to pause firing (burst).

### `g_bot_attack_burst_random_delay`

- **Default**: 0.5
- **Type**: float (seconds)

#### Description

Random time added to pause firing (burst).

### `g_bot_attack_continuousfire_min_firetime`

- **Default**: 0.5
- **Type**: float (seconds)

#### Description

Minimum duration of continuous firing.

### `g_bot_attack_continuousfire_random_firetime`

- **Default**: 1.5
- **Type**: float (seconds)

#### Description

Random time added to the continuous firing duration.

### `g_bot_attack_react_min_delay`

- **Default**: 0.2
- **Type**: float (seconds)

#### Description

The minimum delay before shooting, measured from the first perception of the threat. Time spent spotting counts toward the delay. Bot profiles can override this value.

### `g_bot_attack_react_random_delay`

- **Default**: 1.0
- **Type**: float (seconds)

#### Description

Random delay added before shooting the enemy.

### `g_bot_attack_spreadmult`

- **Default**: 1.0
- **Type**: float

#### Description

Scales the fallback aim offset for a visible opponent. A profile can override it with `aimSpreadMult`. Learned aim corrections bypass the offset. The weapon still applies its own spread.

#### Usage

- Lower values (< 1.0): More accurate, more likely to land headshots.
- Higher values (> 1.0): Less accurate, more likely to miss their target.

### `g_bot_turn_speed`

- **Default**: 15
- **Type**: float (degrees)

#### Description

The rate of degrees per second when turning.

### `g_bot_investigate_max`

- **Default**: 2
- **Type**: integer

#### Description

The maximum number of bots that investigate sounds coming from the same area at the same time. The nearest bots are picked first.

#### Usage

- `0`: Bots never investigate sounds.
- Higher values: More bots go and check the same area.

### `g_bot_investigate_radius`

- **Default**: 2048
- **Type**: float (units)

#### Description

The maximum distance at which a bot investigates a sound. Bots that notice a sound without investigating it can glance toward it while stationary.

### `g_bot_instamsg_chance`

- **Default**: 5
- **Type**: integer

#### Description

The chance at which the bot sends an instant message when shooting.

#### Usage

- 0: Disable.
- higher values: Less frequent messages.

### `g_bot_instamsg_delay`

- **Default**: 5.0
- **Type**: float (seconds)

#### Description

The minimum delay between instant messages.

## Recorded sequences

### `botseq`

#### Description

Records how a player moves (walking, crouching, jumping, leaning, looking around) and makes a bot reproduce it. Recordings retain button states and press and release edges. Playback uses the movement and view track and does not replay attacks.

#### Usage

- `botseq record [name] [player]`: Starts recording. The same command stops and saves. Without a name, the take is called `take_001`, `take_002` and so on. An existing take is never overwritten.
- `botseq cancel [player]`: Stops recording without saving.
- `botseq events on|off` toggles a server-console trace of events in closed windows. It starts off. Server logs can retain these details. Turn it off after diagnostics.
- `botseq capture` reports aggregate observation counts, queued windows, evictions and overflows to the server console only. Counters reset when automatic collection stops or the map unloads.
- `botseq list`: Shows each take’s duration, team, starting weapon, human or bot source and manual or automatic capture mode.
- `botseq play <name|last> [bot] [live]`: A bot walks to the start point, then plays the take. Without a bot name or client number, the nearest one is used. The bot ignores enemies, unless `live` is given: it then stops playing when it sees an enemy, gets hurt, hears a relevant nearby sound or is near a grenade. Script control interrupts either playback mode.
- `botseq patrol` shows team, availability, completions, failures, interruptions and resumes for patrol tracks.
- `botseq lookclips [reset]` reports stationary look clips and bot look-around measurements. The optional reset clears bot measurements.
- `botseq stop [bot]`: Stops the playback.

To record with a single key:

```
bind F5 "botseq record"
```

#### Notes

- Players can only use the command when cheats are enabled on the server (loading the map with `devmap` does it). It is always available from the server console.
- From the server console, the player to record must be named when there are several of them.
- A take lasts up to 60 seconds. Recording is cancelled when the player dies, changes team, teleports, or uses a ladder, a vehicle or a turret.
- Players are obstacles for the bot: step away from the recorded path before watching the playback.
- When the playback ends, the distance between the bot and the recorded path is printed.
- The server writes binary takes to `main/bots/learning/<map>/<name>.bhi` under its home directory. Legacy `.seq` files are ignored and left in place.
- Takes retain the map, team, starting weapon, frame interval, source and capture mode, timed positions, view angles, movement, stance, ground state, lean, buttons and attack or damage marks. They omit player names and connection identifiers. Trajectories can still identify players.
- Automatic patrol files last up to 25 seconds. The server discards takes under 8 seconds or 256 horizontal units of travel. At `g_bot_autorecord_max` (default 300 per map, range 1–999), the server favors distinct routes. With one slot it keeps the newest eligible take. Lowering the cap does not delete existing files.
- Automatic recordings share the rotation pool. Manual takes remain until removed by the operator. Only automatic human recordings supply stationary look clips. Use `botseq play` for explicit playback of diagnostic recordings.

### Patrol choices

Every five seconds at most, a free bot can choose a recorded track, a tactical position or ordinary navigation with learned waypoints and gestures. Existing combat, investigations, grenade avoidance, scripts, objectives and occupied positions take priority.

| Setting | Default | Effect |
| --- | --- | --- |
| `g_bot_patrol_take_chance` | 0.5 | Probability of trying a nearby human track. Set to 0 to disable automatic playback. |
| `g_bot_patrol_tactical_chance` | 0.2 | Probability of seeking a tactical position such as a script's `bot_addtacticalpoint`. Limited to the share left after tracks. |
| `g_bot_patrol_take_distance` | 768 | Maximum distance to the entry point in world units. |
| `g_bot_patrol_take_resume` | 1 | Allow rejoining after combat or grenade avoidance within 20 seconds and 512 units, with at least three seconds left to play. |
| `g_bot_patrol_take_chain` | 0.75 | Probability of looking for another track within 384 units as soon as one is completed. Set to 0 to return to an ordinary patrol choice each time. |
| `g_bot_take_mark_margin` | 1500 | Milliseconds excluded on each side of a shot or hit when building patrol tracks. Set to 0 to keep all samples. |

At the defaults, ordinary navigation gets 30% of choices. If no track is usable, the split becomes 40% tactical and 60% ordinary. Missing tactical positions fall back to ordinary navigation. These are probabilities per decision, not time shares.

Bots use automatic human recordings from the current map and their own team. Each track is reserved during playback and any pending rejoin. A completed track rests for 60 seconds. Three consecutive playback failures retire it until the next map load.

A bot can enter a track at its start or about every second along it, as long as at least five seconds and 256 units of travel remain. It favors entries that are near, ahead of it and close to its own direction, speed and stance. When it already moves the way the recording does, it joins without stopping and its view turns to the recorded one within 0.7 seconds. Otherwise it stops to align first. The bot avoids its last three recordings unless nothing else is available, and never chains into them. In team modes it also skips a track that would cross a teammate's at about the same time. Chaining gives way to combat, sounds under investigation, grenades, scripts and team tasks.

`botseq patrol` counts how often each track was chained and entered midway. With `g_bot_debug_state 1`, the server console logs each chain with its entry time, distance and turn, then whether the bot entered from its run or from a stop.

Half the time the bot commits to the track, ignoring sounds and unseen damage. Otherwise it can break off to investigate a nearby threat or react to damage. Both modes yield to a visible enemy or nearby grenade. The original choice survives a rejoin. Explicit `botseq play` keeps its own playback rules.

### `g_bot_suppress_chance`

Default **0.6**. Probability that a bot with a submachine gun or a machine gun fires bursts where an enemy just went out of sight, before it searches for it. Cautious bots and machine gunners do it more often. Set to **0** to disable.

The bot decides once, a quarter of a second after losing sight, then stays in place and fires short bursts for 1.2 to 2.6 seconds at the last position it saw. It needs 40% of a clip to start and keeps 20% of it. The range must be 300 to 2,000 units, with no obstacle in the first 60% of the way and no teammate near the line of fire. It stops when it sees an enemy, gets hurt or has a grenade to avoid, and waits at least five seconds before doing it again.

`g_bot_debug_reaction 1` logs the start and end.

### `g_bot_aftermath_chance`

Default **0.7**. Probability that a bot lingers after killing an enemy, or after a search for a lost enemy found nothing. It then replays what a recorded human did right after the last shot, for up to six seconds. The value is a mean. Cautious bots linger more often and choose longer moments, bold bots less often and shorter ones. Set to **0** to send bots straight back to patrol.

The moments come from the automatic human recordings of all maps. A bot close to where one was recorded, facing the same way, prefers to replay it there. Otherwise the moment is turned toward the last known enemy position, with up to 30 degrees of extra pivot when something is in the way. If no movement fits, the bot stays in place and keeps the view, stance and lean only.

A visible enemy, damage, a nearby grenade, shots within 1,000 units, steps within 700 units, a script or a team objective ends it at once. Bots skip it with a team task, on an observation post, or in team modes when an ally within 512 units is already doing it. During it, a bot reloads only below 60% of a clip, after a short delay. The usual reload rule applies the rest of the time. Afterwards the bot rejoins the patrol track that the fight interrupted if it is close, or looks for another one.

New recordings also keep the weapon fired, kills with the victim's position, and the start of reloads, without names. After a kill, bots prefer moments known to follow a kill. Older recordings remain usable.

`botseq patrol` prints the number of moments and how they were played and ended. `g_bot_debug_state 1` logs each decision.

### Automatic tactical positions

In team modes with bots and a valid Recast mesh, the server surveys reachable surfaces in the background. No map edits or human recordings are required. The survey checks standing clearance and compares eight horizontal sightlines with nearby obstacles behind the player and at crouch height. It samples up to four ground polygons per simulation frame. A shared, in-memory cache retains up to 4,096 candidates for this level. It starts empty on the next map, even if the underlying navigation mesh came from disk.

When choosing an overwatch position, bots first query available team spots including authored points. If that fails, they can check up to two nearby survey candidates against current path availability and the usual sightline and score thresholds. A successful candidate enters the team's normal reservation and revalidation system. A bot can still use the original window search and ordinary patrol when there are no candidates. Legacy navigation skips the survey. Map-specific objective interactions still use the map script.

### Server console checks

- `botlearn status` includes the shared tactical candidate count and a completion flag. A zero flag means the survey has not finished or is inactive. These candidates are separate from learned places. Spatial totals and per-frame peaks count calls through the bots' trace and path-test interface. Reserved traces are worst-case allowances for optional work. Deferred batches did not fit the remaining allowance. Required movement and perception queries can exceed the optional budget.
- `bothistory 4` prints up to 32 changes in the resolved decisions for the bot in entity slot 4, oldest first. Times are level milliseconds. The history covers engagement, tactical and hazard modes, movement clearing, movement and aim requests, script control and visible contact. It records requests after script overrides, before execution. Use the actual entity number, which can differ from the bot's displayed name.
- `g_bot_debug_tactical_spots 1` logs the team and slot when a newly surveyed position is selected. Selection alone does not establish that the bot reached the position.

### Automatic observation

The multiplayer server uses `g_bot_autorecord` for both in-memory observation and optional patrol files. The default is **1**. Set it to **0** to disable automatic capture, discard pending windows and cancel automatic takes. Manual recordings remain available.

| Value | Human observation in memory | Automatic patrol files |
| --- | --- | --- |
| 0 | Off | Off |
| 1 (default) | On | Humans |
| 2 | On | Humans and diagnostic bots |
| 3 | On | Off |

The server samples human movement and controls, position, velocity, view, stance, health, active weapon, ammunition and reload state. It records visible contacts, audible cues, nearby cover and exits, objective changes, shots, impacts, damage and deaths. Other players can appear as context. Bot actions receive no training weight. The recorder keeps map and gameplay settings and uses temporary actor IDs. It does not collect player names, account IDs, addresses, chat or voice content. Movement paths can identify individuals.

The recorder keeps two seconds of recent history per human. Contact, an attack, relevant sound or damage extends a combat window until three seconds after the last trigger. Long encounters split at ten seconds with two seconds of overlap. Each track holds up to 512 records. The server keeps up to 16 closed windows in memory and evicts the oldest first. The learner processes up to two closed windows per normal frame and flushes outstanding work on disconnect and map cleanup. It discards raw combat windows after analysis.

### Human learning

**Modes 1–3 persist aggregates and short human gestures by default.** The server stores conditional action counts, recent weights, evidence quality, bot-opponent weight, session counts and supported style averages. It does not write connection keys, raw combat timelines or individual style vectors. A style needs three contributing sessions. Reconnecting can count as a new session. Bots can use a compatible published model for aim, trigger timing and combat movement even when capture is off or frozen.

**Walking and running** are learned separately for ordinary travel and movement after hearing an enemy. The server checks movement input, the run button and actual speed against the expected speed with the equipped weapon. It excludes stationary, blocked, airborne, crouched, ladder, zoomed and forced slow movement. Each connection contributes up to 64 qualifying samples per context. A single session contributes at most about 23% confidence, even after half an hour. Older snapshots start with no pace samples.

To teach pace, enable `g_bot_autorecord 3` before playing. After disconnect, run `botlearn save`, `botlearn validate` and `botlearn stats` at the server console. Check the walk share and confidence for each context. Bots can keep a choice for 2.4 seconds on an ordinary path. Combat, hazards, script orders, manual playback, stopping to listen and the quiet final approach take priority. With little evidence bots often use their usual movement.

During ordinary navigation bots choose their own patrol destinations. Human visits and approaches can influence a nearby waypoint when the map name and geometry match. Bots verify clearance and reachability before using it. On unfamiliar maps, compatible short movement and gaze gestures can still transfer. Bots keep their usual navigation when evidence is sparse or a route is blocked. After a fight they plan from their current position unless rejoining a recorded track.

`botlearn status` reports the number of spatial cells across all maps in the active model. The limit is 768. Snapshots created before spatial learning start with zero cells. Set `g_bot_debug_reaction 2` briefly to log active travel weapon variants, travel steps and waypoint decisions. The waypoint lines show eligible and rejected candidates, the starting position, the issued destination and arrival within 48 units. A fallback means ordinary patrol chose the route.
### `g_bot_use_learning`

**Default**: `1`

Set to `0` to make bots ignore the learned human model: gestures, aim parameters, patrol places and walking preferences. Change it at any time from the server console to compare both behaviors. A gesture already under way can take up to about two seconds to finish. Learning from human play continues and saved data is not changed. Use `botlearn freeze` to pause learning instead.

### Running gaze and stationary looks

With `g_bot_run_gaze 1` (default), an accepted travel gesture can guide the view along an ordinary path. Between gestures, a patrolling or investigating bot looks along its path. Sounds and remembered positions can change the destination without turning the camera away from the path. Set `g_bot_run_gaze 0` to keep the view on the path during gestures too. The bot still follows its path, investigates sounds and reacts to threats. Movement gestures can still run. Full sequence playback retains the recorded view.

At a patrol stop, `g_bot_look_clips 1` (default) lets the bot use a stationary look from an automatic human patrol recording. If no clip fits, it looks toward likely activity or scans nearby. A short corner stop starts by looking along the new path.

### Combat behavior

Bots preserve recognition for up to 350 ms of lost visibility. They stop automatic fire on sight loss and keep the last observed aim point for follow-through. A substantially closer visible threat can draw focus after a sampled response delay.

The server learns turn speed, acceleration, time to first trigger press, tracking lag, aim scatter, trigger alignment, burst duration and pauses by weapon variant and distance. Range bands 1, 2 and 3 cover distances below 256, from 256 to below 1,024 and at least 1,024 game units. Each connection contributes up to 64 samples per measure and band for each weapon. Earlier snapshots retain their existing data and start with empty aim statistics. New human play supplies these measurements.

The controller uses profile rotation until it has six weighted speed samples or eight weighted scatter samples in the current context. It then steers toward a delayed sighting, estimates lateral movement and brakes as it approaches the target. Each parameter blends with the bot profile according to the available evidence. Combat movement clips supply movement and posture only. Before requesting primary bullet fire, the bot checks both axes of the final view against the apparent size of the visible target. Weapon spread, cooldowns and friendly fire checks still apply.

With enough compatible human examples, bots can also strafe, crouch, lean, react to hits and pause between shots. A short move behind cover can lead to a peek and retreat. Bots check the route from their current position and abandon blocked steps. Script orders and grenade avoidance take priority.

Bots can also seek cover during an engagement without demonstration data or map annotations. After recognizing a visible threat at least 128 units away, a bot may retreat at 35% health or less or with an empty magazine and ammunition available. During the second after registering damage, the thresholds widen to 65% health, a magazine at most one fifth full (rounded up), or a pistol, SMG or shotgun beyond 800 units. A bot at point-blank range keeps its ordinary combat options.

Between bursts a nearly stationary bot with ammunition can duck behind a low wall even at full health. This requires a recognized opponent at least 400 units away, a shot request 100–599 ms ago, a protected crouch and room to stand back up with a clear view of the remembered threat. This option never sends the bot looking for a new position.

For a retreat, the bot first checks whether ducking in place would help. It can also use a nearby surveyed post or a short lateral or backward move within 144 units. Each candidate needs a clear approach, supporting ground and a nearby obstruction between the last observed threat and both head and torso. The check estimates protection from one direction. It does not simulate bullet penetration or guarantee safety from another attacker.

A retreat lasts up to 1.5 seconds, followed by a pause of up to 1.3 seconds. Bots can keep firing during the approach if the weapon permits. Once protected, they can request a reload with a magazine at most half full. An observed reload can extend the pause to 3.5 seconds.

After 350 ms a loaded bot may stand above low cover or lean around a corner once. It prefers the opposite side after a previous lean when both sides are clear. A clear view of the remembered point only allows the movement. Firing still requires a visible opponent and the usual reaction and aim checks. The bot tries to get back into cover after 650 ms or sooner on injury, an empty magazine or an unsafe opening. It holds for another 500 ms on return.

A changed target or weapon, lost path, failed protection check, grenade avoidance, an active script or another higher-priority action can end the retreat. A completed or abandoned plan normally has a three-second cooldown. The bot continues ordinary combat when it cannot find cover.

Set `g_bot_debug_tactical_spots 1` to see `cover start`, `cover sheltered`, `cover reloading`, `cover peek lean` and `cover return visible` in the server console. The second message requires the intended posture and a fresh check at the bot's actual position. The third reports the weapon's reload state. Its `requested` flag indicates whether this maneuver issued a reload request. Lean 0 indicates standing up. A return request followed by a second shelter confirmation indicates a successful return.

Each bot remembers the direction of incoming bullets and pellets for up to 12 seconds. The direction comes from damage, without a shooter position or range. The existing injury and death locations fade over two minutes. Patrols and combat searches estimate danger along straight segments, so the estimate can differ from the actual path around obstacles.

After losing sight, a bot can watch the last visible opening, pursue the last known position, try a side route, relocate after damage or briefly back away and wait. These choices work without training data. A search lasts at most 3.5 seconds from the last sighting and allows one alternate route. A risky pursuit can turn into a flank. Bots compare both sides for distance and danger, favor shelter on retreat and run across exposed approaches. A long approach can include a single covered stop of up to 300 ms within the same search deadline. Two failed learned cover cycles stop further learned peeks against the current focus. Bots investigating a sound keep walking within 320 units after the initial walk timer expires.

At `g_bot_debug_reaction 2`, search lines give the chosen action, side, whether the bot tried an alternate and the age of the sighting in milliseconds. Use these lines to check decisions. Verify the resulting movement in play.

A learned reload or weapon change is a request. The game checks weapon state, ammunition and inventory. During a focused encounter the server counts exact changes between weapon variants by range band. The server records the outgoing clip (empty, 1–5 rounds, 6 or more, or unknown) and enemy damage within 600 ms. A different pressure context receives one quarter of the matching weight. Older examples without clip or pressure data retain their range-specific weight.

Every 500 ms during visible combat, a bot can choose an available firearm with ammunition from those examples, independently of its movement and firing gestures. A recent shot does not prevent this choice. The chance per check is capped at 35%. A request expires after 500 ms. If the gun is firing, the bot releases the trigger for one frame before queuing the switch with the engine. Losing sight, a new target or a script takeover cancels a pending request. The controller protects an engine switch already in progress. A loaded pistol stays in hand until another decision changes it. Models without any equipment records use the generic switch rate and weapon ranking. Set `g_bot_debug_reaction 2` to compare `switch request`, `switch issued` and `switch equipped` lines.

Bots learn primary throws of the stock M2 frag and Steilhandgranate from visible contacts and for up to 8 seconds after the last clear sighting within a recorded combat window. A switch alone cannot enable throws. Teach each variant in combat at medium or long range. One weighted launch in a band makes that variant eligible. A complete observation against a bot contributes 0.5 while visible or 0.25 after contact is lost. More launches and matching weapon changes raise the selection chance up to 28% per check. Visible and remembered contacts have separate 2.5-second check intervals. A grenade decision can interrupt a movement gesture or a firing burst. Bots release the trigger before holstering a firing gun, allow up to 500 ms to issue the change and retain the selection during the handoff for up to 3.5 seconds. Bots try to return to the previous gun if it still has ammunition. Both contact types share a ten-second cooldown after an approved launch and a 1.5-second delay after cancellation.

A bot can start or finish a throw toward the last point it saw while the same opponent remains its focus. A hidden opponent's movement does not update that point. The sighting must still be fresh when the projectile leaves the weapon. Hearing a noise alone does not qualify. The debug log reports sighting age in milliseconds at selection and launch.

Grenade memory survives the end of a firearm search. The chance of choosing a throw is multiplied by 100%, 80%, 50% and 25% in successive two-second intervals after sight loss. A target running at 180 game units/s or more ages twice as fast. For a stationary target below 40 units/s with evidence of cover, the final 25% interval extends to 12 seconds. A noticed shot or footstep from the same opponent within 384 units of the estimate can update the approximate point and restore up to 80% confidence. Sounds cannot create a contact or extend the 8 or 12 second deadline. Footsteps remove the cover extension. Seeing the remembered area clear cancels the estimate. The bot checks that the contact is still valid at release. Firearm aim and search never use this estimate.

The bot reads the primary projectile TIKI's speed, vertical impulse, gravity multiplier and multiplayer lifetime. It uses server gravity and reserves 0.6 seconds before expiry when checking a low arc over horizontal distances above 480 and up to 1,600 game units. It checks clearance, distance to allies and their predicted positions before selection and again when the weapon animation launches the projectile. A late cancellation can consume ammunition. Checks cover the initial flight only. Bounces and later changes of direction by teammates can change the outcome. Unsupported charge-dependent or shooter-velocity-dependent projectile settings disable learned throws. Secondary throws and smoke grenades have no learned launch behavior. At `g_bot_debug_reaction 2`, look for `switch`, `frag selected` (speed and lifetime), `frag issued`, `frag trigger`, `frag launch allowed` and `frag recovery` (delay and return weapon) in the server log.

Use `g_bot_debug_reaction 1` for bot traits, focus changes, remaining reaction time and stress. Level `2` logs pace choices when evidence exists. Pace 0 uses ordinary behavior, 1 walks and 2 runs. Level `3` adds per-frame run input and observed horizontal speed on moving path frames. For primary bullet fire, level `2` logs the aim mode, target slot, horizontal and vertical errors and tolerances in degrees, and whether the controller allows fire. The engine can still reject the shot. Motion lines show the gesture ID, forward and lateral displacement in the target frame and the equipment action number (0 for none, 10 for reload, 11 for switch). Return it to `0` after testing to limit console output.

### Storage and administration

Each gesture retains 100–2,000 ms of local movement, relative view angles, lean, stance, jump, ground and reload state, held buttons and button changes. Entry context includes the action, previous action, phase, weapon, health, available clip count, visible target range and bearing when known, evidence quality and bot-opponent flag. These movement patterns may be identifying. The server keeps up to four gestures per connection per detailed context, 64 per action, phase and weapon family, and 2,048 or 480 KiB of gesture records per model, whichever fills first. It rotates examples from the largest groups. Snapshot validation, rollback, export and import cover the gestures and aggregates together. Older aggregate-only snapshots load with an empty library.

The server checks for a batch every 180 seconds of simulation and saves changes on clean shutdown. Models are shared across maps with matching game, mode, tick rate, gameplay settings and weapon and ammunition definitions. Each rules key has two snapshot slots in the writable `bots/learning/` directory. The server starts with the latest verified generation or an empty model if neither slot passes validation. A failed save leaves the active model available. The directory limit `g_bot_learning_mb` defaults to 250 MiB and is read when a rules key loads. It includes staging files, protected takes, imports and exports. Free space before retrying a refused write. The server does not automatically delete manual recordings or old rules sets.

Run these commands at the **server console**. Client commands cannot administer learning.

| Command | Effect |
| --- | --- |
| `botlearn status` | Show generation, rules key, collection state, bucket count, gesture count and payload bytes, snapshot bytes, accepted and skipped updates and write failures. |
| `botlearn stats [weapon ID]` | Report aim mode and mean measurements per weapon and range band, weighted bucket entries, bot-opponent weight and mean effective support and confidence. Aim speed uses degrees per second, acceleration uses degrees per second squared, scatter and trigger error use target half-widths, and times use milliseconds. Without a weapon filter, also show weighted walking and running counts, sessions, walk share and confidence. One action can update multiple buckets. Use the numeric weapon ID from the event trace. |
| `botlearn profiles` | List supported aggregate styles. |
| `botlearn freeze`, `botlearn resume` | Persist the collection policy across restarts. Freezing discards open windows and suspends automatic recording and publication. Resume starts fresh windows under the current capture mode. Manual takes remain available. |
| `botlearn save`, `botlearn validate` | Merge a batch now or verify the active generation. |
| `botlearn export` | Write the active model and its gesture library to `export.bhi`. |
| `botlearn import` | Read `import.bhi` from the writable learning directory. Only use trusted human data. Checksums check integrity and cannot establish provenance. Incompatible or invalid data leaves the active generation unchanged. |
| `botlearn rollback` | Publish the previous verified snapshot under a new generation number. |
| `botlearn reset confirm` | Publish an empty model for this rules key. The prior generation remains available for rollback. Manual files are unaffected. |

Import, rollback and reset replace pending learning work. They remain available while automatic collection is frozen.
