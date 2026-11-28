"""Talks to TrenchBroom's MCP server for the tests in this folder."""
import base64
import itertools
import json
import os
import sys
import tempfile
import urllib.request

URL = "http://127.0.0.1:6767/mcp"
# images the tests save go here
OUT = os.environ.get("MCP_TEST_OUT") or os.path.join(tempfile.gettempdir(), "trenchbroom-mcp-tests")
os.makedirs(OUT, exist_ok=True)
_id = 0


def rpc(method, params=None):
    global _id
    _id += 1
    req = urllib.request.Request(
        URL,
        data=json.dumps({"jsonrpc": "2.0", "id": _id, "method": method, "params": params or {}}).encode(),
        headers={"Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req) as r:
        body = json.loads(r.read())
    assert "error" not in body, body
    return body["result"]


def call(tool, expect_error=False, **args):
    result = rpc("tools/call", {"name": tool, "arguments": args})
    texts = [c["text"] for c in result["content"] if c["type"] == "text"]
    print(f"{tool} -> {'ERROR ' if result.get('isError') else ''}{(texts[0] if texts else '<image>')[:160]}")
    assert bool(result.get("isError")) == expect_error, result
    return result


def data(result, index=0):
    return json.loads([c for c in result["content"] if c["type"] == "text"][index]["text"])


def save_image(result, name):
    image = next(c for c in result["content"] if c["type"] == "image")
    with open(os.path.join(OUT, name), "wb") as f:
        f.write(base64.b64decode(image["data"]))


def boxes():
    return [b["bounds"] for b in data(call("list_brushes", limit=5000))["brushes"]]


def overlap(a, b, e=0.01):
    return all(a["min"][i] < b["max"][i] - e and b["min"][i] < a["max"][i] - e for i in range(3))


def assert_no_overlaps():
    bs = boxes()
    bad = [(a, b) for a, b in itertools.combinations(bs, 2) if overlap(a, b)]
    assert not bad, f"{len(bad)} overlapping pairs, e.g. {bad[0]}"
    print(f"   {len(bs)} brushes, no overlaps")
