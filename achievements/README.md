# Achievements

`axelay-list.json` is the list RecompLauncher hosts for this recomp (format: `third_party/recomp-achievements/README-recomp-achievements.md` and the library's docs/SPEC.md).
The game side is `ach.c`: it watches the game's memory and the co-op code and sends named events; the list maps each event name to an achievement.
It never writes to the game, and does nothing unless RecompLauncher started it.

| # | Title | Event | Needs |
| - | ----- | ----- | ----- |
| 1-5 | Takeoff ... Final Approach | `stage_clear_1..5` | the stage cleared (any mode) |
| 6 | Mission Accomplished (win) | `beat_game` | stage 6 cleared (state `$0C`) |
| 7 | Wingmates (bonus) | `coop_stage_clear` | a stage cleared with player 2 in it |
| 8-10 | Two Pilots, Easy / Normal / No Mercy (bonus) | `beat_game_coop_easy/normal/hard` | beaten with two-player mode on from Start to the ending |
| 11 | Lone Ace (bonus) | `beat_game_solo_hard` | beaten on Hard with one player the whole way |
| 14 | Threading the Needle (bonus) | `clean_turns_stage1` | two players, stage 1 distance `1C6E`-`2268` with no hit, weapon loss or ship loss |
| 15 | Pipe Dream (bonus) | `clean_pipes_stage3` | two players, stage 3 corridors `07EE`-`0DF7` and `2016`-`24F9`, both clean in the same stage |
| 12 | Heavy Armor (bonus) | `beat_hard_hp150` | co-op, Hard, enemy health +50% or more all the way |
| 13 | Double Trouble (bonus) | `beat_hard_hp200` | co-op, Hard, enemy health Double all the way |

"Bonus" means it counts for points but not for Beaten / Mastered, so a one-player game can still be Mastered.

## The tight stretches

`ach_zones.h` holds them as stage index, scroll distance from / to, event and name, measured in a real game (F6 with `ACHLOG=1` prints `[ach MARK] stage N distance XXXX`).
Both players must be flying at the start of a stretch, and from there to its end neither may be hit, lose a weapon or lose a ship.
Several stretches with the same stage and event make one achievement that needs all of them clean (stage 3's two corridors).
If one starts or ends in the wrong place, change the numbers there (and rebuild); to measure again, play with `ACHLOG=1` and press F6.

## Testing without RecompLauncher

    set RL_ACH_TEST=achievements\\axelay-list.json
    axelay.exe game.rom

Every unlock is written to the console and `rl_achievements_test.log`. An event name that is not in the list is marked PROBLEM.
`ACHLOG=1` also prints each stage clear, hit, lost ship and the decision at the ending.

## Updating the list

Text and points: the list holds only event names, so a title, a description or a point value can be changed on RecompLauncher's side without a new release.
A new event or a changed rule needs a new release (and the list's `versions` must name it). `copies` is the SHA-1 of the clean Axelay (USA) ROM.
