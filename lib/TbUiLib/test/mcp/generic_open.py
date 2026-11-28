"""Builds outdoor areas with open sides in the Generic game; run with maps/generic_empty.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "s", "version": "0"}})
while not rpc("tools/call", {"name": "undo", "arguments": {}}).get("isError"):
    pass
assert data(call("get_map_info"))["brushCount"] == 0

call("build_voids", voids=[{"min": [0, 0, 0], "max": [64, 64, 64], "open": ["up"]}], expect_error=True)
# a room's field given to the whole call is an error, not ignored, here and in a batch
r = call("build_voids", voids=[{"min": [0, 0, 0], "max": [64, 64, 64]}], open=["top"], expect_error=True)
assert "'open' goes in voids[]" in r["content"][0]["text"], r
call("build_voids", voids=[{"min": [0, 0, 0], "max": [64, 64, 64], "opn": ["top"]}], expect_error=True)
call("batch", calls=[{"name": "build_voids", "arguments": {
    "voids": [{"min": [0, 0, 0], "max": [64, 64, 64]}], "open": ["top"]}}], expect_error=True)
assert data(call("get_map_info"))["brushCount"] == 0

# a street open to the sky and at both ends: only its floor and two side walls
call("build_voids", voids=[{"name": "street", "min": [0, 0, 0], "max": [1024, 256, 256], "open": ["top", "-x", "+x"]}])
street = sorted(boxes(), key=lambda b: (b["min"][2], b["min"][1]))
assert len(street) == 3, street
floor, south, north = street
assert floor == {"min": [0, -16, -16], "max": [1024, 272, 0]}, floor
assert south == {"min": [0, -16, 0], "max": [1024, 0, 256]}, south
assert north == {"min": [0, 256, 0], "max": [1024, 272, 256]}, north

# a house built with the street in one call opens onto it, and keeps its own roof
call("undo")
call("build_voids", voids=[
    {"name": "street", "min": [0, 0, 0], "max": [1024, 256, 256], "open": ["top", "-x", "+x"]},
    {"name": "house", "min": [128, 256, 0], "max": [384, 512, 192]},
])
assert_no_overlaps()
bs = boxes()
assert not any(overlap(b, {"min": [130, 250, 2], "max": [382, 262, 190]}) for b in bs), "house is sealed off from the street"
assert any(overlap(b, {"min": [130, 258, 194], "max": [382, 510, 206]}) for b in bs), "house has no roof"
assert not any(b["max"][2] > 256 and b["min"][1] < 256 for b in bs), "something above the street"

# sides leaves only floor and ceiling, such as a canopy on posts
call("undo")
call("build_voids", voids=[{"name": "canopy", "min": [0, 0, 0], "max": [256, 256, 128], "open": ["sides"]}])
assert sorted(b["min"][2] for b in boxes()) == [-16, 128], boxes()

# a house built later onto the street repaints only hidden faces it reuses, not the
# street floor that also runs under its doorstep
call("undo")
call("build_voids", voids=[{"name": "street", "min": [0, 0, 0], "max": [1024, 256, 256], "open": ["top"]}],
     materials={"walls": "brick", "floor": "street", "outside": "out"})
call("build_voids", voids=[{"name": "house", "min": [128, 256, 0], "max": [384, 512, 192]}], carve=True,
     materials={"walls": "plaster", "floor": "planks", "outside": "out"})
assert_no_overlaps()
street_floor = [b for b in data(call("list_brushes", limit=5000))["brushes"]
                if b["group"] == "street" and b["bounds"]["max"][2] == 0]
assert street_floor and all("planks" not in b["materials"] for b in street_floor), street_floor

# without a caulk or outside material, a room's outer faces get its wall material, and a
# room built later against that wall still repaints them
call("undo")
call("undo")
info = data(call("get_map_info"))
assert info["brushCount"] == 0, info
call("build_voids", voids=[{"name": "a", "min": [0, 0, 0], "max": [256, 256, 128]}], materials={"walls": "brick"})
call("build_voids", voids=[{"name": "b", "min": [272, 0, 0], "max": [528, 256, 128]}], materials={"walls": "plaster"})
shared = [b for b in data(call("list_brushes", limit=5000))["brushes"]
          if b["group"] == "a" and b["bounds"]["min"][0] == 256 and b["bounds"]["max"][0] == 272]
assert len(shared) == 1 and "plaster" in shared[0]["materials"], shared

print("OPEN OK")
