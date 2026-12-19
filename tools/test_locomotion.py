#!/usr/bin/env python3
"""End-to-end test of moving around: no-clip flying, reduced motion, the Settings page and the teleport prefab.

Starts Wordspace flatscreen with a dummy Claude and a throwaway user folder, then
drives it over MCP (test_fly, test_look, test_lobby). The head is the flatscreen
camera, so the same Locomotion code runs as in VR.

Test tooling only: nothing here ships in the app.
"""
import argparse
import base64
import glob
import json
import re
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

ap = argparse.ArgumentParser()
ap.add_argument("--godot", default=os.environ.get("GODOT", "godot"))
ap.add_argument("--port", type=int, default=7983)
ap.add_argument("--out", default="/tmp/wordspace-locomotion")
ap.add_argument("--keep", action="store_true")
opt = ap.parse_args()
os.makedirs(opt.out, exist_ok=True)

tmp = tempfile.mkdtemp(prefix="wordspace-loco-")
env = dict(os.environ, XDG_DATA_HOME=tmp, HOME=tmp)
URL = f"http://127.0.0.1:{opt.port}/mcp"
failures = []
next_id = [0]


def rpc(method, params=None):
    next_id[0] += 1
    body = json.dumps({"jsonrpc": "2.0", "id": next_id[0], "method": method, "params": params or {}}).encode()
    req = urllib.request.Request(URL, body, {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read())


def tool(_tool, **args):
    res = rpc("tools/call", {"name": _tool, "arguments": args})["result"]
    block = res["content"][0]
    if block.get("type") == "image":
        return block, res["isError"]
    try:
        return json.loads(block["text"]), res["isError"]
    except ValueError:
        return block["text"], res["isError"]


def check(cond, what, detail=None):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        failures.append(what)
        if detail is not None:
            print("     ", json.dumps(detail)[:1500])


def lobby(action="state", **kw):
    return tool("test_lobby", action=action, **kw)[0]


def tut(action="state", **kw):
    return tool("test_tutorial", action=action, **kw)[0]


def wait_for(pred, secs=3.0):
    end = time.time() + secs
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(0.1)
    return pred()


def screenshot(name, **kw):
    img, err = tool("capture_view", width=1280, height=720, **kw)
    if err or not isinstance(img, dict) or img.get("type") != "image":
        print("     (no screenshot:", str(img)[:200], ")")
        return
    path = os.path.join(opt.out, name)
    with open(path, "wb") as f:
        f.write(base64.b64decode(img["data"]))
    print("     screenshot", path)


cmd = [opt.godot]
if shutil.which("xvfb-run") and not os.environ.get("DISPLAY"):
    cmd = ["xvfb-run", "-a", "-s", "-screen 0 1280x720x24", opt.godot, "--rendering-driver", "opengl3"]
elif not os.environ.get("DISPLAY"):
    cmd = [opt.godot, "--headless"]
subprocess.run([opt.godot, "--headless", "--path", os.path.join(ROOT, "game"), "--import"],
               env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=180)
log_path = os.path.join(tmp, "godot.log")
log = open(log_path, "w")
app = subprocess.Popen(cmd + ["--xr-mode", "off", "--path", os.path.join(ROOT, "game"), "--",
                              "--flat", "--claude=/bin/true", "--mute", f"--port={opt.port}", "--test-tools"],
                       env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
try:
    for _ in range(150):
        try:
            rpc("initialize")
            break
        except Exception:
            time.sleep(0.2)
    else:
        raise SystemExit("Wordspace did not start")
    time.sleep(1.0)

    def near(a, b, tol=0.05):
        return all(abs(x - y) <= tol for x, y in zip(a, b))

    # ---- Settings page in the lobby
    s = lobby()
    check(s["active"], "lobby is shown at startup", s)
    check([c["id"] for c in s["cards"]] == ["continue", "worlds", "new", "tutorial", "settings", "exit"], "six cards, Settings before Exit", s)
    p = lobby("parse", text="settings")
    check(p["choice"] == "settings", "\"settings\" parses as the Settings page", p)
    s = lobby("press", option="settings")
    check(s["page"] == "settings", "the Settings card opens the Settings page", s)
    rm = [c for c in s["cards"] if c["id"] == "setting:reduced_motion"]
    check(rm and "ghost" not in rm[0]["subtitle"], "reduced motion is listed, off by default", s)
    screenshot("settings.jpg")
    s = lobby("press", option="setting:reduced_motion")
    rm = [c for c in s["cards"] if c["id"] == "setting:reduced_motion"]
    check(rm and "ghost" in rm[0]["subtitle"], "clicking it turns reduced motion on", s)
    screenshot("settings_on.jpg")
    cfgs = glob.glob(os.path.join(tmp, "**", "settings.cfg"), recursive=True)
    text = "".join(open(f).read() for f in cfgs)
    check("reduced_motion=true" in text.replace(" ", ""), "reduced motion is saved in settings.cfg", text)
    r = lobby("say", text="Reduced motion off.")
    rm = [c for c in r["state"]["cards"] if c["id"] == "setting:reduced_motion"]
    check(r["handled"] and rm and "ghost" not in rm[0]["subtitle"], "\"reduced motion off\" by voice", r)
    r = lobby("say", text="back")
    check(r["state"]["page"] == "menu", "\"back\" returns to the main cards", r["state"])

    # ---- into a world
    lobby("press", option="new")
    s = wait_for(lambda: (lambda x: x if not x["active"] and not x["fading"] else None)(lobby()))
    check(s and not s["active"], "a new world is open", s)

    def look(pos, target):
        return tool("test_look", position=pos, target=target)[0]

    def fly(**kw):
        return tool("test_fly", **kw)[0]

    # Origin at the floor, head (camera) 1.6 m up, looking 45 degrees up toward -Z.
    look([0, 1.6, 0], [0, 2.6, -1])
    o0 = fly()["origin"]

    # ---- walking stays level even when looking up
    r = fly(move=[0, 1], seconds=1.0)
    check(abs(r["origin"][1] - o0[1]) < 1e-3 and r["origin"][2] < o0[2] - 1.0, "walking (not flying) stays level while looking up", r)

    # ---- flying follows the head
    r = fly(fly=True)
    check(r["flying"], "fly mode on", r)
    before = r["origin"]
    r = fly(move=[0, 1], seconds=1.0)
    d = [r["origin"][i] - before[i] for i in range(3)]
    check(d[1] > 1.5 and d[2] < -1.5 and abs(d[0]) < 0.05, "flying forward while looking up goes up and forward (head direction)", d)
    up = r["origin"][1]
    r = fly(move=[1, 0], seconds=1.0)
    d2 = r["origin"][1] - up
    check(abs(d2) < 1e-3 and r["origin"][0] > 1.5, "strafing right while flying stays level", r)
    look(r["head"], [r["head"][0], r["head"][1] - 1, r["head"][2] - 1])
    r = fly(move=[0, 1], seconds=0.5)
    check(r["origin"][1] < up - 0.5, "looking down and pushing forward flies down", r)
    look([r["head"][0], r["head"][1], r["head"][2]], [r["head"][0], r["head"][1] - 5, r["head"][2] - 0.01])
    r = fly(move=[0, 1], seconds=3.0)
    check(r["origin"][1] < o0[1] - 1.0, "no clip: flying straight down goes through the floor", r)
    r = fly(fly=False)
    check(not r["flying"] and abs(r["origin"][1] - o0[1]) < 1e-3, "turning flying off lands at the take-off height", r)

    # ---- voice
    for text, want in [("No clip.", 2), ("no-clip on", 1), ("Fly mode", 2), ("stop flying", 0), ("Turn off no clip", 0),
                       ("let me fly", 1), ("make a bird that can fly around the room", -1), ("put a cube there", -1)]:
        r = fly(say=text)
        check(r["parsed"] == want, f"\"{text}\" parses as {want}", r)
    fly(fly=False)
    r = fly(say="no clip")
    check(r["flying"], "\"no clip\" turns flying on", r)
    r = fly(say="Stop flying.")
    check(not r["flying"], "\"stop flying\" turns it off", r)

    # ---- Claude's tool, and play mode lands you
    res, err = tool("set_fly_mode", on=True)
    check(not err and res["flying"], "set_fly_mode on", res)
    tool("set_mode", mode="play")
    r = fly()
    check(not r["flying"], "play mode turns flying off", r)
    res, err = tool("set_fly_mode", on=True)
    check(err, "set_fly_mode refuses in play mode", res)
    tool("set_mode", mode="edit")

    # ---- reduced motion: a ghost moves, then you jump there
    look([0, 1.6, 0], [0, 1.6, -1])
    start = fly(reduced=True)["origin"]
    r = fly(move=[0, 1], seconds=1.0)
    check(r["ghosting"] and near(r["origin"], start, 1e-3), "reduced motion: you stay put while the stick is held", r)
    check(r["ghost_offset"][2] < -1.5, "reduced motion: the ghost moves ahead", r)
    screenshot("ghost.jpg", **{"from": "custom", "position": [1.5, 2.4, 1.5], "look_at": [0, 0.9, -1.0], "fov": 70})
    off = r["ghost_offset"]
    r = fly(move=[0, 0], seconds=0.0, release=True)
    check(near(r["origin"], [start[i] + off[i] for i in range(3)], 0.01), "reduced motion: letting go jumps you to the ghost", [start, off, r])
    r = fly(move=[0, 0], seconds=0.1)
    check(not r["ghosting"], "the ghost is gone after the jump", r)
    r = fly(say="reduced motion off")
    check(not r["reduced_motion"], "\"reduced motion off\" in a world", r)

    # ---- teleport prefab
    pl, _ = tool("list_prefabs")
    names = re.findall(r'"name": ?"([a-z_]+)"', json.dumps(pl))
    check("teleport" in names and "movement" in names, "list_prefabs offers teleport and movement", names)
    res, err = tool("insert_prefab", prefab="teleport", position=[0, 0, -1])
    check(not err, "insert_prefab teleport works", res)
    r = fly(arc_from=[0, 1.2, 0], arc_dir=[0, 0.4, -1])
    check(r["arc_ok"] and abs(r["arc_land"][1]) < 0.1 and r["arc_land"][2] < -2.0, "the teleport arc lands on the floor ahead", r)
    cube, err = tool("spawn_cube", position=[0, 1.2, -2.0], size=0.6)
    check(not err, "a cube in the arc's way", cube)
    r = fly(arc_from=[0, 1.2, 0], arc_dir=[0, 0.1, -1])
    check(not r["arc_ok"], "the teleport arc refuses a wall", r)

    lobby("press", option="exit") if lobby()["active"] else None
finally:
    if app.poll() is None:
        os.killpg(app.pid, 9)
    log.close()
    if not opt.keep:
        shutil.rmtree(tmp, ignore_errors=True)

print(f"\n{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
sys.exit(1 if failures else 0)
