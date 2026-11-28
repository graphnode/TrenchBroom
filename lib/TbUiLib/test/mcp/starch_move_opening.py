"""Ids, scale_selection to bounds and move_opening; run with maps/starch_edit_base.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "t", "version": "0"}})


def problems(result):
    for c in result["content"][1:]:
        return __import__("json").loads(c["text"])["problems"]
    return []


def brushes(within):
    return data(call("list_brushes", within=within, limit=500))["brushes"]


def entity(classname, near=None):
    for e in data(call("list_entities", classname=classname))["entities"]:
        o = [float(v) for v in e["properties"]["origin"].split()]
        if near is None or all(abs(o[i] - near[i]) < 1 for i in range(3)):
            return e


# ids: an ungrouped brush can be selected by id and given new bounds
plinth = [b for b in brushes({"min": [881, 193, 1], "max": [975, 287, 15]}) if b["bounds"]["max"][2] == 16][0]
call("select", mode="ids", ids=[plinth["id"]])
call("scale_selection", bounds={"min": [880, 192, 0], "max": [976, 288, 32]})
again = [b for b in brushes({"min": [881, 193, 1], "max": [975, 287, 15]}) if b["id"] == plinth["id"]]
assert again and again[0]["bounds"] == {"min": [880, 192, 0], "max": [976, 288, 32]}, again
call("undo")
grouped = [b for b in brushes({"min": [641, 209, 1], "max": [655, 319, 255]}) if b.get("group") == "pump_room"][0]
r = call("select", expect_error=True, mode="ids", ids=[grouped["id"]])
assert "name its group in 'inside'" in r["content"][0]["text"], r
r = call("select", expect_error=True, mode="ids", ids=[999999])
assert "list them again" in r["content"][0]["text"], r

# move the passage 1 m north: the group and what's in its doorway, then the two openings
door = entity("door")
light = entity("light", [512, 128, 160])
doorway = [b for b in brushes({"min": [641, 95, 1], "max": [655, 161, 127]}) if b["entity"] == "dug"][0]
call("select", mode="group", value="passage")
sel = data(call("select", mode="ids", ids=[door["id"], light["id"], doorway["id"]], operation="add"))
assert sel["groups"] == 1 and sel["entities"] == 2 and sel["brushes"] == 1, sel
call("translate_selection", delta=[0, 64, 0])

r = call("move_opening", min=[384, 64, 0], max=[400, 192, 160], by=[0, 64, 0])
print("storage end:", data(r), problems(r))
assert data(r)["closedWith"] == 1 and data(r)["cut"] == 1, data(r)
r = call("move_opening", min=[640, 48, -16], max=[656, 208, 176], by=[0, 64, 0])
print("pump end:", data(r), problems(r))
assert problems(r) == [], problems(r)
assert data(r)["movedWithIt"] == 0, data(r)

# the patches look like the walls they close
for b in data(call("list_brushes", within={"min": [385, 65, 1], "max": [399, 127, 159]}, detail=True))["brushes"]:
    if b["entity"] == "worldspawn":
        assert b.get("group") == "storage", b
        faces = {tuple(f["normal"]): f["material"] for f in b["faces"]}
        assert faces[(-1, 0, 0)] == "concrete_wall", faces
for b in data(call("list_brushes", within={"min": [641, 49, 1], "max": [655, 111, 159]}, detail=True))["brushes"]:
    assert b.get("group") == "pump_room", b
    faces = {tuple(f["normal"]): f["material"] for f in b["faces"]}
    assert faces[(1, 0, 0)] == "brick", faces

# sealed: points just outside each space must be in a brush unless they're in another space
voids = {"storage": ((0, 0, 0), (384, 256, 256)), "passage": ((384, 128, 0), (640, 256, 160)),
         "pump_room": ((656, 0, 0), (1040, 320, 256)), "door": ((640, 158, 0), (656, 226, 128))}


def in_air(p):
    return any(all(lo[i] < p[i] < hi[i] for i in range(3)) for lo, hi in voids.values())


samples = []
for lo, hi in voids.values():
    for axis in range(3):
        for coord in [lo[axis] - 8, hi[axis] + 8]:
            a, b = [i for i in range(3) if i != axis]
            for u in range(lo[a] + 4, hi[a], 16):
                for v in range(lo[b] + 4, hi[b], 16):
                    p = [0, 0, 0]
                    p[axis], p[a], p[b] = coord, u, v
                    if not in_air(p):
                        samples.append(p)
holes = []
for k in range(0, len(samples), 64):
    for pt in data(call("probe", points=samples[k:k + 64]))["points"]:
        if not any(("world brush" in x or "group" in x) and "dug" not in x for x in pt["inside"]):
            holes.append(pt["point"])
assert not holes, (len(holes), holes[:20])
for p in data(call("probe", points=[[200, 128, 1], [500, 192, 1], [648, 194, 1], [800, 160, 1]]))["points"]:
    assert p["playerFits"], p
for p in data(call("probe", points=[[392, 96, 50], [648, 80, 50]]))["points"]:
    assert any("group" in x and "dug" not in x for x in p["inside"]), p
print(len(samples), "shell samples, no holes")
print("EDIT MOVES OK")
