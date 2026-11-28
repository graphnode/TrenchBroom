"""Selects inside groups and checks screenshot warnings in the Generic game; run with
maps/generic_empty.map."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "s", "version": "0"}})
while not rpc("tools/call", {"name": "undo", "arguments": {}}).get("isError"):
    pass
assert data(call("get_map_info"))["brushCount"] == 0

call("build_voids", voids=[
    {"name": "a", "min": [0, 0, 0], "max": [256, 256, 128]},
    {"name": "b", "min": [272, 0, 0], "max": [528, 256, 128]},
])

# a closed group's brushes can't be picked by box, but can with 'inside'
r = data(call("select", mode="bounds", bounds={"min": [-16, -16, -16], "max": [0, 272, 144]}))
assert r["brushes"] == 0 and "openGroup" not in r, r
r = data(call("select", mode="bounds", bounds={"min": [-16, -16, -16], "max": [0, 272, 144]}, inside="a"))
assert r["brushes"] == 1 and r["openGroup"] == "a", r
call("set_face_materials", materials={"default": "red"})
r = data(call("select", mode="none", inside=""))
assert "openGroup" not in r, r
call("select", mode="none", inside="nope", expect_error=True)

# nested groups open on the way in, and the open group switches to a sibling
call("select", mode="group", value="a")
call("select", mode="group", value="b", operation="add")
call("group_selection", name="block")
r = data(call("select", mode="bounds", bounds={"min": [528, -16, -16], "max": [544, 272, 144]}, inside="b"))
assert r["brushes"] == 1 and r["openGroup"] == "b", r
r = data(call("select", mode="bounds", bounds={"min": [-16, -16, -16], "max": [0, 272, 144]}, inside="a"))
assert r["brushes"] == 1 and r["openGroup"] == "a", r
r = data(call("select", mode="none", inside=""))
assert "openGroup" not in r, r

# screenshot warnings: from inside a wall, and from behind one
def warnings(**camera):
    return data(call("screenshot", **camera)).get("warnings", [])

assert any("inside a brush" in w for w in warnings(position=[264, 128, 64], target=[128, 128, 64]))
assert any("hides the target" in w for w in warnings(position=[-200, 128, 64], target=[128, 128, 64]))
assert warnings(position=[32, 128, 64], target=[200, 128, 64]) == []

print("GROUPS VIEWS OK")
