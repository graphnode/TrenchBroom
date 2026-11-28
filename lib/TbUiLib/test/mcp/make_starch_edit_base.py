"""Rebuilds maps/starch_edit_base.map: run with a copy of maps/starch_empty.map open and the path to
save to as the argument."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mcp_client import *  # noqa: E402,F403

rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "base", "version": "0"}})
assert data(call("get_map_info"))["game"] == "Starch"

dug = {"classname": "dug", "material": "dug"}
concrete = {"walls": "concrete_wall", "floor": "concrete_floor", "ceiling": "concrete_ceiling"}
# storage room and the passage east of it, connected
call("build_voids", voids=[{"name": "storage", "min": [0, 0, 0], "max": [384, 256, 256]},
                           {"name": "passage", "min": [384, 64, 0], "max": [640, 192, 160]}],
     materials=concrete, fill=dug)
# the pump room, built separately, with a door from the passage
call("build_voids", voids=[{"name": "pump_room", "min": [656, 0, 0], "max": [1040, 320, 256]}],
     materials={"walls": "brick", "floor": "concrete_floor", "ceiling": "concrete_ceiling"}, fill=dug)
call("carve_opening", min=[640, 94, 0], max=[656, 162, 128], material="concrete_wall", fill=dug)
call("create_entity", classname="door", origin=[648, 128, 0])
# storage: a loft along the west wall with stairs, crates
call("create_box_brush", min=[0, 0, 128], max=[128, 256, 144], material="wood_planks")
call("create_shape", type="stairs", **{"from": [256, 32, 0], "to": [128, 32, 144]}, width=64, step_height=16,
     material="wood_planks")
call("create_entity", classname="prop", origin=[300, 200, 0], properties={"model": "crate"})
call("create_entity", classname="prop", origin=[64, 200, 144], properties={"model": "rack"})
# pump room: a pump on a plinth, a workbench against the south wall
call("create_box_brush", min=[880, 192, 0], max=[976, 288, 16], material="concrete_floor")
call("create_shape", type="cylinder", min=[896, 208, 16], max=[960, 272, 112], material="rust")
call("create_entity", classname="prop", origin=[848, 40, 0], properties={"model": "workbench", "angle": "90"})
# lights (the empty map has a player start at 128 128 0)
for origin in [[192, 128, 256], [512, 128, 160], [848, 160, 256]]:
    call("create_entity", classname="light", origin=origin)
print(call("save", path=os.path.abspath(sys.argv[1]))["content"][0]["text"])
issues = data(call("list_issues"))
print("issues:", issues["total"], issues["issues"][:5])
