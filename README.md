# DoctrineExt

Standalone Syringe DLL for Red Alert 2: Yuri's Revenge — the AI's reflexive
**second brain**. Where aimd/AITriggerTypeExt is the scripted playbook
(pre-determined forces for anticipated scenarios), DoctrineExt is **doctrine**:
global, procedural, reactive. It senses the field (threat, kills, death zones,
travel lanes, anomalies), picks the right tool from a role arsenal, and sends
a right-sized force.

See [DESIGN.md](DESIGN.md) for the full design.

## INI surface (rulesmd.ini)

```ini
[Doctrine.General]
RulePeriod=150        ; frames between sense ticks
MaxTeamSize=12
MaxTeamCost=10000

[Doctrine.Arsenal]
AntiAir=HTK,FLAKT   ; role -> unit IDs, best first

[Doctrine.Rules]
0=CounterAir

[CounterAir]
When=EnemyAirDPS>200
Respond=AntiAir
Scale=1.5
Mission=DefendBase
Cooldown=900
; EOF guard — the engine drops the last INI line
```

### Per country, side and difficulty

Every tag can also be written with a country, a side, a difficulty, or a
country or side followed by a difficulty on the end. Each AI house reads the
most specific one the INI has, in this order (faction over difficulty):

| | Key | For |
|---|---|---|
| 1 | `<Tag>.<Country>.<Difficulty>=` | that country's AIs of that difficulty |
| 2 | `<Tag>.<Country>=` | that country's AIs |
| 3 | `<Tag>.<Side>.<Difficulty>=` | that side's AIs of that difficulty |
| 4 | `<Tag>.<Side>=` | that side's AIs |
| 5 | `<Tag>.<Difficulty>=` | every AI of that difficulty |
| 6 | `<Tag>=` | every AI |

```ini
[Doctrine.General]
RulePeriod=150
RulePeriod.GDI=120              ; every country on the GDI side
MaxTeamSize=12
MaxTeamSize.Americans=14        ; Americans only, at every difficulty
MaxTeamSize.Russians=10
MaxTeamCost=10000
MaxTeamCost.Easy=15000          ; Easy AIs of any side without their own MaxTeamCost
GarrisonInfantry=yes
GarrisonInfantry.Ants=no        ; the Ants side never garrisons, whatever the difficulty
CrateChasers=CLEG,DRON,HTK,FV,CAOS
CrateChasers.Easy=E1,GGI,E2,SHK,INIT,BRUTE
CrateChasers.Ants.Easy=         ; Easy Ants AIs: empty = auto
```

- A country is a house type's ID (`[Countries]`); a side is the `Side=` of that
  country (`[Sides]`). Easy, Medium and Hard are the lobby's Easy AI, Medium AI
  and Hard AI (`HouseClass::AIDifficulty` 2, 1, 0). `.Normal` is the engine's
  name for Medium; if a tag has both, `.Normal` wins. The lobby's AI Modifier
  (Brutal, Extreme ...) is a separate map option, not a difficulty.
- The place comes before the difficulty: `Enable.Ants.Easy=`, never `Enable.Easy.Ants=`.
- A side override beats a difficulty override, so `GarrisonInfantry.Hard=yes`
  can't switch garrisoning back on for `GarrisonInfantry.Ants=no`. For Hard Ants
  AIs, write `GarrisonInfantry.Ants.Hard=`.
- Lists keep their three states at every level: empty = auto, a list =
  exactly those, `none` = nothing.
- Put an override right under its tag, so the section reads per AI:

  ```ini
  Predict.Intercept=yes       ; Medium and Hard AIs cut the engineer off
  Predict.Intercept.Easy=no   ; Easy AIs chase it
  ```
- In `[Doctrine.Arsenal]` and `[Doctrine.Rules]`, `AntiAir.Ants=` overrides a
  role or line for the Ants side. An override whose plain key doesn't exist
  adds the entry for those AIs only (`Scout.Ants=` alone gives only the Ants a
  Scout role).
- The same works inside each rule's own section (`When.Easy=`, `Scale.Ants=` …).
- Map-wide trackers read the plain tags, because every house shares them:
  the lane and death-zone heatmaps (`Lane*` / `DeathZone*` in
  `[Doctrine.General]`), the auto-arsenal grader (`AutoArsenalDepth`) and the
  AITrigger gate (`AITriggerDelay`, `CrateChaserGateCount`). An override of one
  of these is ignored, with a warning.
- AIs whose overrides read the same share one set of tags, numbered in
  `debug.log`. Each game logs which overrides are in use, each set's order
  and the overrides it took, and which set each AI reads:

  ```
  [DoctrineExt] overrides in use: americans, ants.easy, easy, gdi
  [DoctrineExt] AI settings #1: each tag reads <Tag>.Americans, <Tag>.GDI, <Tag>.Easy, then <Tag>
  [DoctrineExt] AI settings #1: [Doctrine.General] MaxTeamSize.Americans=14 (overrides MaxTeamSize=)
  [DoctrineExt] Americans#3 (country Americans, side GDI, Easy AI) reads AI settings #1
  ```
- A key nothing reads gets a `WARNING` line: a misspelt tag, a last part that
  isn't a country, side or difficulty, difficulty before place, or an override
  of a map-wide tag.

## Status

Phase 0: scaffold — parses the `[Doctrine.*]` sections and echoes every value
to `debug.log`. Nothing is evaluated yet.

## Build

CI builds `DevBuild` via MSBuild (see `.github/workflows/build.yml`). The
workflow also range-checks our hooks against the
[YR Hook Encyclopedia](https://github.com/SethGekco/YR-Hook-Encyclopedia)
registry before building.

Submodules: YRpp (`phobos-dev`) and Phobos (`develop`), pinned to known-good
commits — clone with `--recurse-submodules`.

Co-loads with Antares, Phobos, and AITriggerTypeExt.
