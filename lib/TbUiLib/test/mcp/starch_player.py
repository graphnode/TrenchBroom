"""Player heights, crouching and reach; run with maps/starch_empty.map. Only the player
start's size comes from the game, so nothing here depends on Starch."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403


def problems(result):
    texts = [json.loads(c["text"]) for c in result["content"] if c["type"] == "text"]
    return [p for t in texts if isinstance(t, dict) for p in t.get("problems", [])]


def notes(result):
    texts = [json.loads(c["text"]) for c in result["content"] if c["type"] == "text"]
    return [p for t in texts if isinstance(t, dict) for p in t.get("notes", [])]


def reachable(result):
    return {r["name"] for r in result["rooms"] if r["reachable"]}


rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "s", "version": "0"}})
while not rpc("tools/call", {"name": "undo", "arguments": {}}).get("isError"):
    pass
assert data(call("get_map_info"))["player"] == {"size": [38, 38, 115]}

# a crawl tunnel is a problem until the map knows the player crouches
rooms = [
    {"name": "hall", "min": [0, 0, 0], "max": [512, 512, 192]},
    {"name": "tunnel", "min": [512, 224, 0], "max": [768, 288, 64]},
    {"name": "far", "min": [768, 0, 0], "max": [1024, 512, 192]},
]
assert any("headroom" in p for p in problems(call("build_voids", voids=rooms))), "crawl space not reported"
call("undo")
call("set_player", expect_error=True, crouchHeight=-1)
call("set_player", expect_error=True)
assert data(call("set_player", crouchHeight=58))["crouchHeight"] == 58
assert data(call("get_map_info"))["worldspawn"]["_tb_mcp_crouch_height"] == "58"
r = call("build_voids", voids=rooms)
assert problems(r) == [], "crawl space still a problem with a crouch height"
assert any("crouch" in n for n in notes(r)), "crawl space not noted"

p = data(call("probe", points=[[640, 256, 32]]))["points"][0]
assert p["playerFits"] is False and p["crouchFits"] is True, p

# a sealed room, a platform too high to jump onto, and the player start
call("build_voids", voids=[{"name": "sealed", "min": [0, 768, 0], "max": [256, 1024, 192]}])
call("create_box_brush", min=[256, 256, 0], max=[384, 384, 128])
call("create_entity", classname="info_player_start", origin=[128, 128, 64])
platform = [320, 320, 140]

r = data(call("reach", mode="fly", points=[platform]))
assert r["from"] == [128, 128, 0], r["from"]
assert reachable(r) == {"hall", "tunnel", "far"}, r["rooms"]
assert r["unreachableRooms"] == ["sealed"] and r["points"][0]["reachable"], r

call("reach", mode="walk", expect_error=True)
call("set_player", stepHeight=35, jumpHeight=64)
r = data(call("reach", mode="walk", points=[platform, [900, 256, 0]]))
assert reachable(r) == {"hall", "tunnel", "far"}, r["rooms"]
assert [x["reachable"] for x in r["points"]] == [False, True], r["points"]
assert all(x["playerFits"] for x in r["points"]), r["points"]
wall = data(call("reach", mode="walk", points=[[1020, 256, 0]]))["points"][0]
assert not wall["reachable"] and not wall["playerFits"], wall

shares = {x["name"]: x.get("reachedShare") for x in r["rooms"]}
assert shares["far"] > 0.9 and shares["sealed"] is None, shares

# a wall across a room cuts off part of it, which its share shows
call("create_box_brush", min=[880, 0, 0], max=[912, 512, 192])
for mode in ("fly", "walk"):
    far = {x["name"]: x for x in data(call("reach", mode=mode))["rooms"]}["far"]
    assert 0.2 < far["reachedShare"] < 0.6, (mode, far)
    assert far["unreached"] and all(x[0] > 880 for x in far["unreached"]), far
call("undo")

# a start in a wall says to move it
r = call("reach", mode="fly", expect_error=True, **{"from": [900, 0, 32]})
assert "move 'from'" in r["content"][0]["text"], r

# a step the player can jump onto is reachable on foot
call("create_box_brush", min=[64, 384, 0], max=[160, 480, 48])
r = data(call("reach", mode="walk", points=[[112, 432, 60]]))
assert r["points"][0]["reachable"], r["points"]

# heights can be removed, and set_player is one undo step
call("set_player", crouchHeight=0)
assert "crouchHeight" not in data(call("get_map_info"))["player"]
call("undo")
assert data(call("get_map_info"))["player"]["crouchHeight"] == 58

print("PLAYER OK")
