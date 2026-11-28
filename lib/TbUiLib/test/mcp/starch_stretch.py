"""stretch, selection by box, only new problems and batch names; run with maps/starch_edit_base.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "t", "version": "0"}})


def problems(result):
    for c in result["content"][1:]:
        return __import__("json").loads(c["text"])["problems"]
    return []


def dug(near):
    for e in data(call("list_entities", classname="dug"))["entities"]:
        b = e["bounds"]
        if all(b["min"][i] < near[i] < b["max"][i] for i in range(3)):
            return b


def origin(classname, model=None):
    for e in data(call("list_entities", classname=classname))["entities"]:
        if model is None or e["properties"].get("model") == model:
            return [float(v) for v in e["properties"]["origin"].split()]


info = data(call("get_map_info"))
assert "worldspawnDescription" in info, info.keys()
groups = {g["name"]: g["bounds"] for g in info["groups"]}

# select: partly inside, add and remove
box = {"min": [300, 100, -32], "max": [500, 160, 300]}
assert data(call("select", mode="bounds", bounds=box))["groups"] == 0
partly = data(call("select", mode="bounds", bounds=box, partly=True))
assert partly["groups"] == 2, partly
more = data(call("select", mode="group", value="pump_room", operation="add"))
assert more["groups"] == 3, more
less = data(call("select", mode="bounds", bounds=box, partly=True, operation="remove"))
assert less["groups"] == 1, less
call("select", expect_error=True, mode="all", operation="add")
call("select", mode="none")

# the rack on the loft already sticks into the ceiling; moving both mustn't report it as new
storage = groups["storage"]
r = call("stretch", axis="x", at=270, side="-", by=-128, within=storage)
assert not r.get("isError"), r
print("storage stretch:", data(r), problems(r))
assert problems(r) == [], problems(r)
assert dug([100, 128, 100]) == {"min": [-128, 0, 0], "max": [384, 256, 256]}, dug([100, 128, 100])
assert origin("info_player_start") == [0, 128, 0], origin("info_player_start")
assert origin("prop", "rack") == [-64, 200, 144] and origin("prop", "crate") == [300, 200, 0]
planks = [b["bounds"] for b in data(call("list_brushes", material="wood_planks", limit=500))["brushes"]]
assert {"min": [-128, 0, 128], "max": [0, 256, 144]} in planks, planks
assert max(b["max"][0] for b in planks) == 128, planks
# the passage, past x 270 but outside 'within' as far as its vertices go, stays
assert dug([500, 128, 50]) == {"min": [384, 64, 0], "max": [640, 192, 160]}

# lower the pump room's ceiling to 3 m
pump = groups["pump_room"]
r = call("stretch", axis="z", at=200, side="+", by=-64, within=pump)
assert not r.get("isError"), r
print("pump stretch:", data(r), problems(r))
assert problems(r) == [], problems(r)
assert dug([800, 160, 100]) == {"min": [656, 0, 0], "max": [1040, 320, 192]}
lights = [[float(v) for v in e["properties"]["origin"].split()]
          for e in data(call("list_entities", classname="light"))["entities"]]
assert [848, 160, 192] in lights and [64, 128, 256] in lights, lights
# the storage ceiling, at the same height but outside 'within', stays
assert dug([100, 128, 100])["max"][2] == 256

# a stretch that turns brushes inside out changes nothing
n = data(call("get_map_info"))["undo"]
r = call("stretch", expect_error=True, axis="z", at=100, side="+", by=-300, within=pump)
assert "inside out" in r["content"][0]["text"], r
assert data(call("get_map_info"))["undo"] == n

# a new problem is still reported: a crate pushed into the passage's wall
call("create_entity", classname="prop", origin=[500, 100, 0], properties={"model": "crate"})
r = call("translate_selection", delta=[0, -64, 0])
assert any("stuck" in p for p in problems(r)), problems(r)

for p in data(call("probe", points=[[-96, 128, 1], [200, 128, 1], [800, 160, 1]]))["points"]:
    assert p["playerFits"], p
print("EDIT TOOLS OK")

# batch takes the names clients know the tools by
r = data(call("batch", calls=[{"name": "mcp__trenchbroom__select", "arguments": {"mode": "none"}}]))
bad = call("batch", expect_error=True, calls=[{"name": "nope", "arguments": {}}])
assert "no tool named 'nope'" in bad["content"][0]["text"], bad
print("BATCH NAMES OK")
