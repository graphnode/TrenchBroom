"""Builds a small Starch level; run with maps/starch_empty.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

init = rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "s", "version": "0"}})
assert "Quake" not in init["instructions"] and "fill" in init["instructions"]
info = data(call("get_map_info"))
assert info["game"] == "Starch", info["game"]
assert info["playerSize"] == [38, 38, 115], info["playerSize"]
materials = {m["name"] for m in data(call("list_materials"))["materials"]}
assert {"concrete_wall", "concrete_floor", "concrete_ceiling", "dug"} <= materials, materials

# 64 units a metre: a 6 x 5 m room, 3 m high, and a 2 m wide corridor off it, 2.5 m high
concrete = {"walls": "concrete_wall", "floor": "concrete_floor", "ceiling": "concrete_ceiling", "outside": "concrete_wall"}
r = data(call("build_voids", voids=[
    {"name": "store", "min": [0, 0, 0], "max": [384, 320, 192]},
    {"name": "passage", "min": [384, 96, 0], "max": [768, 224, 160]},
], thickness=32, materials=concrete, fill={"classname": "dug", "material": "dug"}))
digs = [e for e in data(call("list_entities", classname="dug"))["entities"]]
assert len(digs) == 2, digs
assert_no_overlaps()

# a 1 m step up into the passage end, in 0.25 m steps
call("create_shape", type="stairs", **{"from": [640, 160, 0], "to": [736, 160, 64]}, width=128, step_height=16,
     material={"top": "concrete_floor", "default": "concrete_wall"})
call("create_entity", classname="prop", origin=[96, 96, 0], properties={"model": "crate"})

save_image(call("render_view", view="top", region={"min": [-64, -64, -64], "max": [832, 384, 150]}), "starch_top.png")
call("set_camera", position=[340, 40, 110], target=[60, 260, 40])
save_image(call("screenshot"), "starch_room.png")
call("set_camera", position=[420, 160, 100], target=[760, 160, 30])
save_image(call("screenshot"), "starch_passage.png")
# a stairwell carved through the passage's end up to a loft: other rooms' dug volumes stay whole
call("build_voids", voids=[
    {"name": "stairwell", "min": [640, 96, 0], "max": [896, 224, 352]},
    {"name": "loft", "min": [896, -64, 192], "max": [1216, 384, 384]},
], thickness=32, carve=True, materials=concrete, fill={"classname": "dug", "material": "dug"})
digs = [b for b in data(call("list_brushes", limit=500))["brushes"] if b["entity"] == "dug"]
assert len(digs) == 4 and all(b["materials"] == ["dug"] for b in digs), digs
assert any(b["bounds"] == {"min": [384, 96, 0], "max": [768, 224, 160]} for b in digs), "passage dug was cut"
# the stairwell opens into the passage: no wall of its own left in the passage's air
assert not any(overlap(b["bounds"], {"min": [390, 100, 1], "max": [890, 220, 159]})
               for b in data(call("list_brushes", limit=500))["brushes"] if b["entity"] != "dug"), "stairwell sealed"
# a closet beside the passage, joined to it by a doorway that is dug like the rooms
call("build_voids", voids=[{"name": "closet", "min": [448, 256, 0], "max": [576, 384, 128]}], thickness=32,
     materials=concrete, fill={"classname": "dug", "material": "dug"})
call("carve_opening", min=[480, 224, 0], max=[544, 256, 112], material="concrete_wall", fill={"classname": "dug", "material": "dug"})
assert any(b["bounds"] == {"min": [480, 224, 0], "max": [544, 256, 112]} and b["entity"] == "dug"
           for b in data(call("list_brushes", limit=500))["brushes"]), "doorway not dug"
call("carve_opening", min=[0, 0, 0], max=[8, 8, 8], fill={"classname": "info_player_start"}, expect_error=True)
call("carve_opening", min=[0, 0, 0], max=[8, 8, 8], fill={"classname": "worldspawn"}, expect_error=True)

# screenshots from anywhere leave the user's camera alone
before = data(call("get_map_info"))["camera"]
shot = call("screenshot", position=[500, 160, 80], target=[900, 160, 260])
assert data(shot)["position"] == [500, 160, 80]
assert data(call("get_map_info"))["camera"] == before, "screenshot moved the camera"
print("STARCH OK")
