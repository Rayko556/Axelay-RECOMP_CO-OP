#!/usr/bin/env python3
"""Checks achievements/axelay-list.json against the format (docs/SPEC.md) and against the event names ach.c fires."""
import json, re, sys
from pathlib import Path
here = Path(__file__).resolve().parent
lst = json.loads((here / "axelay-list.json").read_text())
code = (here.parent / "ach.c").read_text()
problems = []
if lst.get("format") != 1: problems.append("format must be 1")
if lst.get("source") not in ("memory", "events", "native"): problems.append("bad source")
ids = [a["id"] for a in lst["achievements"]]
if len(ids) != len(set(ids)): problems.append("duplicate ids")
events = [a.get("event") for a in lst["achievements"]]
if len(events) != len(set(events)): problems.append("two achievements share an event")
for a in lst["achievements"]:
    if a["points"] not in (5, 10, 25, 50): problems.append(f"#{a['id']}: points must be 5, 10, 25 or 50")
    if a.get("type") not in (None, "progression", "win", "missable"): problems.append(f"#{a['id']}: bad type")
    if not (a.get("event") or a.get("trigger")): problems.append(f"#{a['id']}: no event or trigger")
fired = set(re.findall(r'fire\("([a-z0-9_]+)"\)', code))
fired |= set(re.findall(r'[?:] "(beat_game_coop_[a-z]+)"', code))
fired |= {f"stage_clear_{n}" for n in range(1, 6)}                       # fired through snprintf("stage_clear_%d")
for m in re.findall(r'\{\s*-?\w+,\s*\w+,\s*\w+,\s*"([a-z0-9_]+)"', code + (here.parent / "ach_zones.h").read_text()):
    if m != "none": fired.add(m)
for e in events:
    if e not in fired: problems.append(f"list event '{e}' is never fired by ach.c")
for e in sorted(fired - set(events)):
    problems.append(f"ach.c fires '{e}' but the list has no achievement for it (fine while an achievement is still being added)")
types = [a.get("type") for a in lst["achievements"]]
if not any(t == "win" for t in types): problems.append("no 'win' achievement, so the game could never be Beaten")
print(f"{len(ids)} achievements, {sum(a['points'] for a in lst['achievements'])} points, {sum(1 for a in lst['achievements'] if a.get('bonus'))} bonus")
print("PROBLEMS:" if problems else "list OK")
for p in problems: print("  -", p)
sys.exit(1 if problems else 0)
