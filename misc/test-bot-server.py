"""Run an isolated, asset-backed TDM check and sample the engine's gm timer."""

import argparse
import math
import os
import re
import statistics
import subprocess
import tempfile
from collections import deque


def run(bots, map_name, survey, cover, runtime, sample_count, team):
    args = [
        "just", "server-clean", map_name, "2", "12284", "12384",
        "+set", "net_enabled", "0", "+set", "sv_gamespy", "0",
        "+set", "sv_maxclients", "4", "+set", "sv_maxbots", str(bots),
        "+set", "sv_numbots", str(bots), "+set", "g_bot_autorecord", "0",
        "+set", "developer", "0", "+set", "sv_fps", "20",
        "+set", "com_speeds", "1",
    ]
    if survey:
        args += ["+set", "g_bot_patrol_take_chance", "0",
                 "+set", "g_bot_patrol_tactical_chance", "1",
                 "+set", "g_bot_debug_tactical_spots", "1"]

    if cover or team:
        # Simulate several ticks per frame to observe more engagements.
        args += ["+set", "fixedtime", "250", "+set", "g_bot_debug_reaction", "2",
                 "+set", "g_bot_debug_tactical_spots", "1"]

    if team:
        args += ["+set", "g_bot_debug_tactical_spots", "2"]

    env = dict(os.environ, SERVER_HOME="")
    env["XDG_RUNTIME_DIR"] = runtime
    joins, frames = 0, 0
    selected, arrived = set(), set()
    starts = sheltered = crouched = reloading = requested = 0
    peeks = returns = protected_again = flanks = retreats = staged = resumed = 0
    reports = watches = advancing = wounded = holds = coordinated = conflicts = 0
    returning = set()
    samples = []
    summary = ""
    history = False
    tail = deque(maxlen=15)
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, errors="replace", env=env) as server:
        for line in server.stdout:
            if "has joined the" in line:
                joins += 1
            if "BOT tactical: selected map candidate" in line:
                selected.add(line.split("team=")[-1].strip())
            if "BOT tactical: arrived" in line:
                arrived.add(line.split("team=")[-1].strip())
            if cover and line.startswith("BOT ") and " cover " in line:
                slot = line.split()[1]
                if " cover start " in line:
                    starts += 1
                    returning.discard(slot)
                if " cover peek lean " in line:
                    peeks += 1
                if " cover return visible " in line:
                    returns += 1
                    returning.add(slot)
                if " cover sheltered " in line:
                    if slot in returning:
                        protected_again += 1
                        returning.remove(slot)
                    else:
                        sheltered += 1
                        crouched += " cover sheltered crouch 1" in line
                reloading += " cover reloading " in line
                requested += " cover reloading requested 1" in line
            if cover and line.startswith("BOT ") and " search " in line:
                flanks += " search flank " in line
                retreats += " search relocate " in line
                staged += " via=1" in line
                resumed += " resume=1" in line
            if team and line.startswith("BOT "):
                reports += " team report received" in line
                if " support watch ally " in line:
                    watches += 1
                    advancing += " advancing 1" in line
                    wounded += " wounded 1" in line
                holds += " search role=hold " in line
                coordinated += " search role=flank " in line
                conflicts += " window sector already covered" in line
                if match := re.search(r" conflicts=(\d+)", line):
                    conflicts += int(match[1])
            if line.startswith("botlearn: tactical map"):
                summary = line.strip()
            if " engagement=" in line and " tactical=" in line:
                history = True
            match = re.search(r"frame:\d+ .*gm:\s*(\d+)", line)
            if not match:
                tail.append(line)
                continue
            frames += 1
            if joins >= bots and len(samples) < sample_count:
                if frames > 100:
                    samples.append(int(match[1]))
                if len(samples) == sample_count:
                    print("set com_speeds 0\nbotlearn status\nbothistory 4\nquit", file=server.stdin, flush=True)
            elif frames == 600 and not samples:
                print("quit", file=server.stdin, flush=True)

    if server.returncode or len(samples) != sample_count or not history or not re.search(r"map [1-9]\d* candidates", summary):
        raise SystemExit("Server check failed\n" + "".join(tail))
    print(summary)
    if team:
        print(f"{map_name} {bots} bots, {reports} reports received, {watches} support watches "
              f"({advancing} advancing, {wounded} wounded), {holds} hold roles, "
              f"{coordinated} flank roles, {conflicts} sector conflicts")
        if not reports:
            raise SystemExit("No delayed reports received")
        return
    if cover:
        print(f"{map_name} {bots} bots, {starts} cover plans, {sheltered} sheltered, "
              f"{crouched} crouched, {reloading} reloading under cover ({requested} requested there)")
        print(f"{peeks} peeks, {returns} returns requested, {protected_again} back under cover, "
              f"{flanks} flank legs, {retreats} relocations, {staged} intermediate goals, {resumed} resumed")
        if not (0 < sheltered <= starts and protected_again <= returns <= peeks <= sheltered and resumed <= staged):
            raise SystemExit("No confirmed cover or inconsistent cover counts")
        return
    print(f"{map_name} {bots} bots, {len(samples)} samples, gm mean {statistics.mean(samples):.2f} ms, "
          f"p95 {sorted(samples)[math.ceil(.95 * len(samples)) - 1]} ms, max {max(samples)} ms")
    if survey:
        print(f"{len(selected)} surveyed slots selected, {len(selected & arrived)} reached")
        if not selected:
            raise SystemExit("No surveyed position selected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bots", type=int, choices=range(1, 33))
    parser.add_argument("map_name")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--team", action="store_true", help="check team coordination in an accelerated match")
    mode.add_argument("--cover", action="store_true", help="check combat cover in an accelerated match")
    mode.add_argument("--survey", action="store_true", help="force tactical patrol choices and check selection")
    parser.add_argument("--samples", type=int, default=360, help="engine frames after warmup (1–1200)")
    options = parser.parse_args()
    if not 1 <= options.samples <= 1200:
        parser.error("--samples must be between 1 and 1200")
    with tempfile.TemporaryDirectory() as runtime:
        run(options.bots, options.map_name, options.survey, options.cover, runtime, options.samples, options.team)
