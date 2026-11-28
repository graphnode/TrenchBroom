"""Builds rooms, shapes and openings in the Generic game; run with maps/generic_empty.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

init = rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "s", "version": "0"}})
assert "build_voids" in init["instructions"]
tools = {t["name"]: t for t in rpc("tools/list")["tools"]}
assert tools["render_view"]["annotations"] == {"readOnlyHint": True, "destructiveHint": False}
assert tools["delete_selection"]["annotations"]["destructiveHint"] is True
assert tools["create_shape"]["inputSchema"]["$defs"]["material"]
print(len(tools), "tools")

# start from the freshly loaded map
while not rpc("tools/call", {"name": "undo", "arguments": {}}).get("isError"):
    pass
assert data(call("get_map_info"))["brushCount"] == 0

# discovery
call("list_materials", limit=5)
call("list_entity_definitions", limit=5)
call("list_entity_definitions", classname="no_such_class", expect_error=True)

# void-first rooms: a hall and a corridor touching it connect
r = data(call("build_voids", voids=[
    {"name": "hall", "min": [0, 0, 0], "max": [512, 384, 192]},
    {"name": "corridor", "min": [512, 128, 0], "max": [768, 256, 128]},
], materials={"walls": "wall", "floor": "floor", "ceiling": "ceil", "outside": "out"}))
assert [v["name"] for v in r["voids"]] == ["hall", "corridor"], r
assert_no_overlaps()
info = data(call("get_map_info"))
assert {g["name"] for g in info["groups"]} == {"hall", "corridor"}, info["groups"]
# the corridor opening: nothing solid between hall and corridor at x 512..528, y 128..256, z 0..128
assert not any(overlap(b, {"min": [500, 130, 2], "max": [540, 254, 126]}) for b in boxes()), "corridor is sealed"

# a room built later reuses the hall's outer wall instead of doubling it
call("build_voids", voids=[{"name": "side", "min": [528, -128, 0], "max": [704, 96, 160]}],
     materials={"walls": "sidewall", "outside": "out"})
assert_no_overlaps()
# the hall's wall faces that look into the side room take its material
shared = data(call("list_brushes", within={"min": [513, -15, 1], "max": [527, 95, 159]}, detail=True))["brushes"]
facing = [f for b in shared if b.get("group") == "hall" for f in b["faces"] if f["normal"] == [1, 0, 0]]
assert len(facing) >= 2 and all(f["material"] == "sidewall" for f in facing), facing
# also where only part of a face looks into the new room: a nook against the first quarter
# of the hall's west wall, whose face's centre is far beyond the nook
call("build_voids", voids=[{"name": "nook", "min": [-96, 0, 0], "max": [-16, 96, 96]}],
     materials={"walls": "nookwall", "outside": "out"})
assert_no_overlaps()
west = data(call("list_brushes", within={"min": [-15, 1, 1], "max": [-1, 383, 191]}, detail=True))["brushes"]
west = [f for b in west if b.get("group") == "hall" for f in b["faces"] if f["normal"] == [-1, 0, 0]]
assert len(west) == 1 and west[0]["material"] == "nookwall", west

# a void whose walls would cross the world's edge is refused
call("build_voids", voids=[{"name": "edge", "min": [0, 0, 0], "max": [64, 64, 64]}], thickness=1e9, expect_error=True)

# overlapping existing solid is refused unless carving
call("build_voids", voids=[{"name": "bad", "min": [500, 0, 0], "max": [540, 64, 64]}], expect_error=True)
before = info["brushCount"]

# a door between hall and the side room through the shared wall
call("carve_opening", min=[504, 16, 0], max=[536, 80, 112], material="trim")
assert_no_overlaps()
assert not any(overlap(b, {"min": [505, 17, 1], "max": [535, 79, 111]}) for b in boxes()), "door not open"

# carving a later room through the hall's wall opens it into the hall
r = data(call("build_voids", voids=[{"name": "alcove", "min": [480, 300, 0], "max": [600, 360, 96]}], carve=True))
assert r["carved"] >= 1, r
assert_no_overlaps()
assert not any(overlap(b, {"min": [470, 301, 1], "max": [599, 359, 95]}) for b in boxes()), "alcove sealed from hall"

# an L-shaped area as one group: carving a room in from the L's empty corner must keep
# the room's far walls, which lie inside the group's bounds but not inside its air
call("build_voids", voids=[
    {"name": "la", "min": [1600, 0, 0], "max": [1900, 100, 128]},
    {"name": "lb", "min": [1600, 100, 0], "max": [1700, 300, 128]},
])
for g in ["la", "lb"]:
    call("select", mode="group", value=g)
    call("ungroup_selection")
call("select", mode="bounds", bounds={"min": [1580, -20, -20], "max": [1920, 320, 150]})
call("group_selection", name="area")
call("build_voids", voids=[{"name": "corner", "min": [1700, 150, 0], "max": [1850, 250, 128]}], carve=True)
assert_no_overlaps()
assert any(overlap(b, {"min": [1851, 160, 10], "max": [1865, 240, 100]}) for b in boxes()), "corner room lost its far wall"
assert not any(overlap(b, {"min": [1680, 160, 10], "max": [1710, 240, 100]}) for b in boxes()), "corner room sealed from lb"
save_image(call("render_view", view="top", region={"min": [1560, -40, -32], "max": [1940, 340, 120]}, size=512), "lshape.png")

save_image(call("render_view", view="top", region={"min": [-64, -192, -32], "max": [832, 448, 176]}), "top.png")
save_image(call("render_view", view="front"), "front.png")
save_image(call("render_view", view="side"), "side.png")
call("render_view", view="diagonal", expect_error=True)
call("render_view", view="top", region={"min": [1e17, 0, 0], "max": [1.0000000000000002e17, 64, 64]}, expect_error=True)

# shapes inside the hall
call("create_shape", type="stairs", **{"from": [64, 300, 0], "to": [192, 300, 64]}, width=64,
     material={"top": "tread", "default": "riser"})
assert len(data(call("get_map_info"))["selection"]) and data(call("get_map_info"))["selection"]["brushes"] == 4
call("create_shape", type="ramp", **{"from": [300, 300, 0], "to": [300, 200, 32]}, width=64)
call("create_shape", type="stairs", **{"from": [0, 0, 0], "to": [64, 64, 64]}, width=64, expect_error=True)
call("create_shape", type="stairs", **{"from": [0, 0, 0], "to": [64, 0, 256]}, width=64, step_height=0.0001, expect_error=True)
call("create_shape", type="cylinder", min=[400, 40, 0], max=[448, 88, 192], sides=12)
call("create_shape", type="arch", min=[96, 176, 0], max=[176, 192, 96], axis="y", spandrels=True)
call("create_shape", type="pipe", min=[200, 100, 0], max=[264, 164, 64], thickness=8)
# without 'sides', round shapes keep their vertices on whole units where the box allows
offgrid = lambda: json.dumps(data(call("list_issues"))).count("non-integer")
before = offgrid()
call("create_shape", type="arch", axis="x", min=[640, 16, -160], max=[1536, 240, -48], spandrels=True)
call("create_shape", type="cylinder", min=[640, 400, 0], max=[704, 464, 128])
assert offgrid() == before, "round shapes have off-grid vertices"
call("create_brush_from_points", points=[[0, 0, 0], [32, 0, 0], [0, 32, 0], [0, 0, 32]], material="wedge")
call("create_box_brush", min=[0, 0, 0], max=[1, 1, 0], expect_error=True)
call("create_box_brush", min=[100, 100, 0], max=[132, 132, 32], material={"bad": "x"}, expect_error=True)

# face materials on a group
call("select", mode="group", value="hall")
call("set_face_materials", materials={"top": "grass", "sides": "brick"})
call("select", mode="group", value="nope", expect_error=True)
call("set_face_materials", materials={}, expect_error=True)
hall_floor = [b for b in data(call("list_brushes", within={"min": [100, 100, -8], "max": [120, 120, -4]}))["brushes"]]
assert any("grass" in b["materials"] for b in hall_floor), hall_floor

# open a group to pick single brushes
call("open_group", name="corridor")
call("open_group", name="hall", expect_error=True)  # a sibling: used to crash the editor
call("open_group", name="corridor", expect_error=True)
call("select", mode="bounds", bounds={"min": [500, 100, -32], "max": [800, 300, 0]})
assert data(call("get_map_info"))["selection"]["brushes"] >= 1
call("close_group")
call("close_group", expect_error=True)

# batch: success is one undo step; failure rolls everything back
n0 = data(call("get_map_info"))["brushCount"]
call("batch", calls=[
    {"name": "create_box_brush", "arguments": {"min": [1000, 0, 0], "max": [1032, 32, 32]}},
    {"name": "create_box_brush", "arguments": {"min": [1100, 0, 0], "max": [1132, 32, 32]}},
])
assert data(call("get_map_info"))["brushCount"] == n0 + 2
assert data(call("get_map_info"))["undo"] == "Batch"
call("undo")
assert data(call("get_map_info"))["brushCount"] == n0
call("batch", calls=[
    {"name": "create_box_brush", "arguments": {"min": [1000, 0, 0], "max": [1032, 32, 32]}},
    {"name": "create_box_brush", "arguments": {"min": [0, 0, 0], "max": [1, 1, 0]}},
], expect_error=True)
assert data(call("get_map_info"))["brushCount"] == n0
call("batch", calls=[{"name": "undo"}], expect_error=True)
r = call("batch", calls=[{"name": "render_view", "arguments": {"view": "top"}}])
assert [c["type"] for c in r["content"]] == ["text", "image"], [c["type"] for c in r["content"]]

# hollow with explicit thickness
call("create_box_brush", min=[1200, 0, 0], max=[1328, 128, 128])
call("csg", operation="hollow", thickness=8)
assert data(call("get_map_info"))["selection"]["brushes"] == 6
call("csg", operation="hollow", thickness=-1, expect_error=True)

shot = call("screenshot")
assert "fov" in data(shot)
print("ALL OK")
