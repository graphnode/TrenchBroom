# MCP server tests

These scripts test the MCP server in `src/McpServer.cpp` the way an agent uses it: they
call its tools over HTTP against a running TrenchBroom and check the map that results.
They aren't part of the Catch2 suite, because they need the editor running with a map open.

Run them all, each in a new TrenchBroom with a fresh copy of its map:

```
python run_tests.py path/to/TrenchBroom.exe
python run_tests.py path/to/TrenchBroom.exe starch_stretch.py
```

You need:

- the MCP server enabled in TrenchBroom's preferences, on the default port 6767, and no
  other TrenchBroom running;
- Qt's `bin` folder on the `PATH` if the build doesn't have its Qt libraries next to it;
- the Starch game set up in TrenchBroom for the `starch_*` tests.

| Test | Map | Covers |
|---|---|---|
| `generic_smoke.py` | `generic_empty.map` | rooms, shapes, openings, materials, groups, views |
| `generic_open.py` | `generic_empty.map` | outdoor areas with open sides |
| `generic_groups_views.py` | `generic_empty.map` | selecting inside groups, screenshot warnings |
| `starch_build.py` | `starch_empty.map` | a small Starch level with its fill entity |
| `starch_problems.py` | `starch_empty.map` | problem reports, probe, list_issues, model sizes |
| `starch_player.py` | `starch_empty.map` | player heights, crouching, reach (flying and walking) |
| `starch_stretch.py` | `starch_edit_base.map` | stretch, selection by box, only new problems, batch names |
| `starch_move_opening.py` | `starch_edit_base.map` | ids, scaling to bounds, move_opening |

`maps/starch_edit_base.map` is a storage room, a passage and a pump room. To rebuild it,
open a copy of `maps/starch_empty.map` and run
`python make_starch_edit_base.py maps/starch_edit_base.map`.

Images the tests save go to `MCP_TEST_OUT`, by default a folder in the temp directory.
