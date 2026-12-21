"""Run an isolated, asset-backed TDM check and sample the engine's gm timer."""

import argparse
import math
import os
import re
import statistics
import subprocess
import tempfile
from collections import deque


def run(bots, map_name, survey, cover, runtime):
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

    if cover:
        # Simulate several ticks per frame to observe more engagements.
        args += ["+set", "fixedtime", "250", "+set", "g_bot_debug_tactical_spots", "1"]

    env = dict(os.environ, SERVER_HOME="")
    env["XDG_RUNTIME_DIR"] = runtime
    joins, frames = 0, 0
    selected, arrived = set(), set()
    starts = sheltered = crouched = reloading = requested = 0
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
                starts += " cover start " in line
                sheltered += " cover sheltered " in line
                crouched += " cover sheltered crouch 1" in line
                reloading += " cover reloading " in line
                requested += " cover reloading requested 1" in line
            if line.startswith("botlearn: tactical map"):
                summary = line.strip()
            if " engagement=" in line and " tactical=" in line:
                history = True
            match = re.search(r"frame:\d+ .*gm:\s*(\d+)", line)
            if not match:
                tail.append(line)
                continue
            frames += 1
            if joins >= bots and len(samples) < 360:
                if frames > 100:
                    samples.append(int(match[1]))
                if len(samples) == 360:
                    print("set com_speeds 0\nbotlearn status\nbothistory 4\nquit", file=server.stdin, flush=True)
            elif frames == 600 and not samples:
                print("quit", file=server.stdin, flush=True)

    if server.returncode or len(samples) != 360 or not history or not re.search(r"map [1-9]\d* candidates", summary):
        raise SystemExit("Server check failed\n" + "".join(tail))
    print(summary)
    if cover:
        print(f"{map_name} {bots} bots, {starts} cover plans, {sheltered} sheltered, "
              f"{crouched} crouched, {reloading} reloading under cover ({requested} requested there)")
        if not 0 < sheltered <= starts:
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
    mode.add_argument("--cover", action="store_true", help="check combat cover in an accelerated match")
    mode.add_argument("--survey", action="store_true", help="force tactical patrol choices and check selection")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as runtime:
        run(options.bots, options.map_name, options.survey, options.cover, runtime)
