"""Problem reports, probe, list_issues and model sizes; run with maps/starch_empty.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403


def problems(result):
    texts = [json.loads(c["text"]) for c in result["content"] if c["type"] == "text"]
    found = [p for t in texts if isinstance(t, dict) for p in t.get("problems", [])]
    for p in found:
        print("   problem:", p)
    return found


init = rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "s", "version": "0"}})
assert "probe" in init["instructions"]
while not rpc("tools/call", {"name": "undo", "arguments": {}}).get("isError"):
    pass
assert data(call("get_map_info"))["game"] == "Starch"

names = {m["name"] for m in data(call("list_materials", limit=500))["materials"]}
new = {"brick", "dirt", "metal_plate", "rust", "tiles", "water", "wood_crate", "wood_planks"}
assert new <= names, new - names

# a brick store with a tiled floor, and a concrete passage, built separately so each gets its materials
r = call("build_voids", voids=[{"name": "store", "min": [0, 0, 0], "max": [384, 320, 192]}], thickness=32,
         materials={"walls": "brick", "floor": "tiles", "ceiling": "concrete_ceiling", "outside": "concrete_wall"},
         fill={"classname": "dug", "material": "dug"})
assert problems(r) == [], "a clean build reports problems"
r = call("build_voids", voids=[{"name": "passage", "min": [416, 96, 0], "max": [768, 224, 160]}], thickness=32,
         materials={"walls": "concrete_wall", "floor": "concrete_floor", "ceiling": "concrete_ceiling", "outside": "concrete_wall"},
         fill={"classname": "dug", "material": "dug"})
assert problems(r) == [], "a clean build reports problems"
r = call("carve_opening", min=[384, 112, 0], max=[416, 208, 128], material="wood_planks", fill={"classname": "dug", "material": "dug"})
assert problems(r) == [], problems(r)
# the doorway's cut faces are wood, but the wall's own faces keep brick inside and concrete outside,
# although the cutter was flush with them
wall = [b for b in data(call("list_brushes", within={"min": [385, -40, 1], "max": [415, 360, 191]}, detail=True))["brushes"]
        if b["entity"] == "worldspawn" and b["bounds"]["min"][0] == 384]
assert len(wall) == 3, wall
for b in wall:
    by_normal = {tuple(f["normal"]): f["material"] for f in b["faces"]}
    assert by_normal[(-1, 0, 0)] == "brick" and by_normal[(1, 0, 0)] == "concrete_wall", by_normal
assert any("wood_planks" in b["materials"] for b in wall)

# the crate from the first test overlaps the player start
p = problems(call("create_entity", classname="prop", origin=[96, 96, 0], properties={"model": "crate"}))
assert any("info_player_start" in x and "prop" in x for x in p), p
call("undo")
assert problems(call("create_entity", classname="prop", origin=[48, 96, 0], properties={"model": "crate"})) == []

# an entity in a wall
p = problems(call("create_entity", classname="prop", origin=[-16, 160, 0], properties={"model": "crate"}))
assert any("stuck in" in x for x in p), p
call("undo")

# a box through a wall
p = problems(call("create_box_brush", min=[352, 0, 0], max=[448, 32, 32], material="concrete_wall"))
assert any("overlaps" in x for x in p), p
call("undo")

# stairs up to 1 m under the passage's 2.5 m ceiling: the top steps leave too little headroom
p = problems(call("create_shape", type="stairs", **{"from": [432, 160, 0], "to": [528, 160, 64]}, width=64, step_height=16,
                  material={"top": "wood_planks", "default": "rust"}))
assert any("headroom" in x for x in p), p
call("undo")
# low stairs are fine
assert problems(call("create_shape", type="stairs", **{"from": [432, 160, 0], "to": [480, 160, 32]}, width=64,
                     step_height=16, material={"top": "wood_planks", "default": "rust"})) == []

# batch reports once, for everything it did
r = call("batch", calls=[
    {"name": "create_box_brush", "arguments": {"min": [200, 200, 0], "max": [232, 232, 32], "material": "metal_plate"}},
    {"name": "create_box_brush", "arguments": {"min": [216, 216, 0], "max": [248, 248, 32], "material": "metal_plate"}},
])
assert len([x for x in problems(r) if "overlaps" in x]) == 1
call("undo")

# probe
pts = data(call("probe", points=[[192, 160, 64], [10, 160, 64], [-16, 160, 64], [472, 160, 100]]))["points"]
room, wall_side, in_wall, stairs = pts
assert room["floor"] == 0 and room["ceiling"] == 192 and room["headroom"] == 192 and room["playerFits"], room
assert any("dug" in x for x in room["inside"]), room
assert not wall_side["playerFits"] and wall_side["blockedBy"], wall_side
assert any("store" in x for x in in_wall["inside"]), in_wall
assert stairs["floor"] == 32 and stairs["headroom"] == 128, stairs
call("probe", points=[], expect_error=True)

# exact faces
b = data(call("list_brushes", within={"min": [436, 140, 0], "max": [450, 180, 10]}, detail=True))["brushes"]
step = next(x for x in b if x["entity"] == "worldspawn" and "group" not in x)
assert len(step["faces"]) == 6 and all(len(f["vertices"]) == 4 for f in step["faces"]), step
assert any(x.get("group") == "store" for x in data(call("list_brushes", limit=500))["brushes"])

# the brush entities a game needs are in the map info, and the instructions point there
assert any(e["classname"] == "dug" and "Open space" in e["description"]
           for e in data(call("get_map_info"))["brushEntities"])
assert "brush entity classes in get_map_info" in init["instructions"]

# stairs whose run and rise don't divide evenly still have integer vertices
p = problems(call("create_shape", type="stairs", **{"from": [600, 128, 0], "to": [700, 128, 40]}, width=48,
                  step_height=13, material="wood_planks"))
assert p == [], p
steps = [b for b in data(call("list_brushes", within={"min": [601, 110, 1], "max": [699, 146, 39]}, detail=True))["brushes"]
         if "wood_planks" in b["materials"]]
assert len(steps) == 3, steps
assert all(v == round(v) for b in steps for f in b["faces"] for x in f["vertices"] for v in x), steps
call("undo")

# round shapes don't report their non-integer vertices, nor headroom on a pipe's facets
assert problems(call("create_shape", type="cylinder", min=[600, 100, 0], max=[648, 148, 32], material="metal_plate")) == []
call("undo")
assert problems(call("create_shape", type="pipe", axis="x", min=[600, 150, 16], max=[700, 182, 48], thickness=8, sides=16,
                     material="rust")) == []
assert any("non-integer" in i["issue"] for i in data(call("list_issues", limit=500))["issues"])
call("undo")

# an overlap names where the brush is, so an agent can tell a new map's starting brush
r = call("build_voids", voids=[{"name": "x", "min": [-64, -64, 0], "max": [16, 16, 64]}], expect_error=True)
assert " at [" in r["content"][0]["text"], r

# entities are measured by their models, right after an edit starts using one
def extent(bounds):
    return [hi - lo for lo, hi in zip(bounds["min"], bounds["max"])]


call("create_entity", classname="prop", origin=[340, 160, 0], properties={"model": "workbench"})
bench = data(call("list_entities", classname="prop", within={"min": [330, 150, 0], "max": [350, 170, 10]}))["entities"]
assert len(bench) == 1 and max(extent(bench[0]["bounds"])) > 40, bench
# it stands in front of the doorway: the player's space there is taken, though no brush blocks it
pt = data(call("probe", points=[[360, 160, 1]]))["points"][0]
assert pt["playerFits"] and any("prop" in x for x in pt["entitiesInTheWay"]), pt
call("undo")

# a door in its doorway is in the way but doesn't block the doorway, and isn't stuck in the wall
assert problems(call("create_entity", classname="door", origin=[400, 160, 0])) == []
pt = data(call("probe", points=[[400, 160, 1]]))["points"][0]
assert pt["playerFits"] and any("door" in x for x in pt["entitiesInTheWay"]), pt
call("undo")
# turned, its model is measured turned, not by the class's box
call("create_entity", classname="door", origin=[594, 80, 0], properties={"angle": "90"})
door = data(call("list_entities", classname="door"))["entities"][0]
dx, dy, _ = extent(door["bounds"])
assert dx > 50 and dy < 30, door
call("undo")

issues = data(call("list_issues"))
print("   issues:", issues["total"], issues["issues"][:3])
call("list_issues", limit=0, expect_error=True)
print("PHASE 2 OK")
