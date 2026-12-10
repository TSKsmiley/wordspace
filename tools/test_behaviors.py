#!/usr/bin/env python3
"""Headless end-to-end test of live behaviors (milestone 2).

Starts Wordspace headless with a dummy Claude, then drives the MCP server the
way Claude would: writes behavior scripts into the world folder, attaches
them, edits them, breaks them and undoes changes, and checks the results.

    tools/test_behaviors.py [--godot godot] [--port 7979]

Needs a built extension in game/bin/. Uses a throwaway user data folder, so it
never touches your real worlds. Test tooling only: nothing here ships in the app.
"""
import argparse
import json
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
ap.add_argument("--port", type=int, default=7979)
ap.add_argument("--keep", action="store_true", help="keep the temp folder and print the Godot log")
opt = ap.parse_args()

tmp = tempfile.mkdtemp(prefix="wordspace-test-")
env = dict(os.environ, XDG_DATA_HOME=tmp, HOME=tmp)
world = os.path.join(tmp, "godot", "app_userdata", "Wordspace", "worlds", "default")
behaviors_dir = os.path.join(world, "behaviors")
URL = f"http://127.0.0.1:{opt.port}/mcp"

failures = []
next_id = [0]


def rpc(method, params=None):
    next_id[0] += 1
    body = json.dumps({"jsonrpc": "2.0", "id": next_id[0], "method": method, "params": params or {}}).encode()
    req = urllib.request.Request(URL, body, {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"})
    with urllib.request.urlopen(req, timeout=15) as r:
        return json.loads(r.read())


def tool(name, **args):
    res = rpc("tools/call", {"name": name, "arguments": args})["result"]
    text = res["content"][0]["text"]
    try:
        value = json.loads(text)
    except ValueError:
        value = text
    return value, res["isError"]


def check(cond, what, detail=None):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        failures.append(what)
        if detail is not None:
            print("     ", json.dumps(detail)[:1500])


def write(rel, text):
    path = os.path.join(world, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def read(rel):
    with open(os.path.join(world, rel)) as f:
        return f.read()


def obj(oid):
    objs, _ = tool("list_objects")
    for o in objs:
        if o["id"] == oid:
            return o
    return None


def events(kind=None):
    e, _ = tool("get_errors")
    return [x for x in e["events"] if kind is None or x["type"] == kind]


def wait_for(fn, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(0.1)
    return fn()


# --- start the app ---------------------------------------------------------
subprocess.run([opt.godot, "--headless", "--path", os.path.join(ROOT, "game"), "--import"],
               env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=180)
log_path = os.path.join(tmp, "godot.log")
log = open(log_path, "w")
app = subprocess.Popen([opt.godot, "--headless", "--xr-mode", "off", "--path", os.path.join(ROOT, "game"), "--",
                        "--flat", "--claude=/bin/true", f"--port={opt.port}", "--test-tools"],
                       env=env, stdout=log, stderr=subprocess.STDOUT)
try:
    def up():
        try:
            rpc("initialize", {"protocolVersion": "2025-06-18"})
            return True
        except Exception:
            return False
    check(wait_for(up, 30), "MCP server is up")

    names = [t["name"] for t in rpc("tools/list")["result"]["tools"]]
    for n in ["attach_behavior", "detach_behavior", "list_behaviors", "check_script", "get_errors", "undo", "spawn_cube"]:
        check(n in names, f"tool {n} is listed")
    check(os.path.exists(os.path.join(world, ".wordspace", "behavior_api.md")), "API doc written to the world folder")
    check("@.wordspace/behavior_api.md" in read("CLAUDE.md"), "CLAUDE.md imports the API doc")

    # --- attach a behavior and see it move the object ----------------------
    tool("test_begin_turn", label="make a bobbing cube")
    cube, err = tool("spawn_cube", position=[0, 1, -2], color="green")
    check(not err and cube["id"] == "cube_1", "spawned cube_1", cube)
    write("behaviors/bob.gd", """extends Behavior
# Moves the target up to params.height.
func _ready():
\tnote("bob ready")

func _tick(delta):
\ttarget.position.y = params.get("height", 1.0) + 0.0 * delta
""")
    b, err = tool("attach_behavior", object_id="cube_1", script="behaviors/bob.gd", params={"height": 2.5})
    check(not err and b.get("behavior_id") == "bob_1", "attached bob_1", b)
    tool("test_end_turn")
    check(wait_for(lambda: abs(obj("cube_1")["position"][1] - 2.5) < 0.01), "behavior moved cube_1 to y=2.5", obj("cube_1"))
    check(any(e.get("text") == "bob ready" for e in events("note")), "note() from _ready reaches get_errors")

    lst, _ = tool("list_behaviors")
    check(len(lst["behaviors"]) == 1 and lst["behaviors"][0]["object_id"] == "cube_1", "list_behaviors shows it", lst)

    # --- hot reload ---------------------------------------------------------
    tool("test_begin_turn", label="make it go higher")
    write("behaviors/bob.gd", read("behaviors/bob.gd").replace('params.get("height", 1.0)', 'params.get("height", 1.0) + 1.0'))
    r, _ = tool("check_script", script="behaviors/bob.gd")
    check(r["ok"] and r["attached_instances"] == 1, "check_script ok after edit", r)
    tool("test_end_turn")
    check(wait_for(lambda: abs(obj("cube_1")["position"][1] - 3.5) < 0.01), "hot reload: cube_1 now at y=3.5", obj("cube_1"))

    # --- compile error keeps the old version running ------------------------
    tool("test_begin_turn", label="break it")
    write("behaviors/bob.gd", "extends Behavior\nfunc _tick(delta)\n\ttarget.position.y = 9.0\n")
    r, _ = tool("check_script", script="behaviors/bob.gd")
    check(not r["ok"] and any(i["stage"] == "compile" and i["line"] in (2, 3) for i in r["issues"]),
          "compile error reported with its line", r)
    time.sleep(0.6)
    check(abs(obj("cube_1")["position"][1] - 3.5) < 0.01, "old version keeps running after a bad edit", obj("cube_1"))
    tool("test_end_turn")

    # --- static check -------------------------------------------------------
    write("behaviors/evil.gd", 'extends Behavior\nfunc _ready():\n\tOS.execute("touch", ["/tmp/pwned"])\n')
    r, err = tool("attach_behavior", object_id="cube_1", script="behaviors/evil.gd")
    check(err and "OS" in json.dumps(r), "static check rejects OS", r)
    write("behaviors/tree.gd", 'extends Behavior\nfunc _ready():\n\tget_tree().quit()\n')
    r, err = tool("attach_behavior", object_id="cube_1", script="behaviors/tree.gd")
    check(err and "get_tree" in json.dumps(r), "static check rejects get_tree()", r)
    r, err = tool("attach_behavior", object_id="cube_1", script="../../../etc/passwd")
    check(err, "path outside behaviors/ is refused", r)

    # --- runtime errors switch a behavior off -------------------------------
    write("behaviors/crash.gd", "extends Behavior\nvar thing = null\nfunc _tick(delta):\n\tthing.explode()\n")
    r, err = tool("attach_behavior", object_id="world", script="behaviors/crash.gd")
    check(not err, "attached a crashing world behavior", r)

    def switched(bid):
        return [e for e in events("switched_off") if e["behavior_id"] == bid]
    off = wait_for(lambda: switched(r.get("behavior_id")), 5)
    check(bool(off) and "line 4" in off[0]["reason"], "runtime errors switch it off, reason names line 4", events())
    rt = [e for e in events("runtime_error") if e["script"] == "behaviors/crash.gd"]
    check(bool(rt) and rt[0]["line"] == 4, "runtime error event has script and line", rt)

    # --- the per-frame budget switches slow behaviors off ------------------
    write("behaviors/slow.gd", "extends Behavior\nfunc _tick(delta):\n\tvar t = Time.get_ticks_usec()\n\twhile Time.get_ticks_usec() - t < 5000:\n\t\tpass\n")
    r, err = tool("attach_behavior", object_id="world", script="behaviors/slow.gd")
    check(not err, "attached a slow behavior", r)
    off = wait_for(lambda: switched(r.get("behavior_id")), 10)
    check(bool(off) and "frames in a row" in off[0]["reason"], "watchdog switches off a 5 ms/frame behavior", events("switched_off"))

    write("behaviors/spike.gd", "extends Behavior\nfunc _tick(delta):\n\tvar t = Time.get_ticks_usec()\n\twhile Time.get_ticks_usec() - t < 80000:\n\t\tpass\n")
    r, err = tool("attach_behavior", object_id="world", script="behaviors/spike.gd")
    off = wait_for(lambda: switched(r.get("behavior_id")), 5)
    check(bool(off) and "one _tick() took" in off[0]["reason"], "watchdog switches off an 80 ms spike at once", events("switched_off"))

    # --- errors in _ready come back in the attach result -------------------
    write("behaviors/badready.gd", "extends Behavior\nfunc _ready():\n\tvar n = null\n\tn.foo()\n")
    r, err = tool("attach_behavior", object_id="world", script="behaviors/badready.gd")
    check(not err and r.get("errors_in_ready") and r["errors_in_ready"][0]["line"] == 4, "errors in _ready() come back from attach", r)

    # --- spawned children and detach ---------------------------------------
    write("behaviors/orbit.gd", """extends Behavior
var moon
func _ready():
\tmoon = spawn_shape("sphere", Vector3(0.1, 0.1, 0.1), Color.WHITE)
\tawait after(0.2)
\tnote("timer fired")
func _tick(delta):
\tmoon.position = Vector3(cos(elapsed), 0, sin(elapsed)) * 0.5
""")
    r, err = tool("attach_behavior", object_id="cube_1", script="behaviors/orbit.gd")
    check(not err, "attached orbit with a spawned moon", r)
    check(wait_for(lambda: any(e.get("text") == "timer fired" for e in events("note")), 3), "await after(0.2) works")
    d, err = tool("detach_behavior", behavior_id=r["behavior_id"])
    check(not err, "detached orbit")

    # --- undo ----------------------------------------------------------------
    # Turn A: add a second cube with a behavior. Turn B: delete cube_1.
    write("behaviors/bob.gd", "extends Behavior\nfunc _tick(delta):\n\ttarget.position.y = params.get(\"height\", 1.0)\n")
    tool("check_script", script="behaviors/bob.gd")
    tool("test_begin_turn", label="turn A")
    c2, _ = tool("spawn_cube", position=[1, 0.5, -2])
    tool("attach_behavior", object_id=c2["id"], script="behaviors/bob.gd", params={"height": 1.7})
    write("behaviors/new_in_a.gd", "extends Behavior\n")
    tool("test_end_turn")
    check(wait_for(lambda: abs(obj(c2["id"])["position"][1] - 1.7) < 0.01), "turn A: second cube bobs to 1.7")
    tool("test_begin_turn", label="turn B")
    tool("delete_object", id="cube_1")
    write("behaviors/bob.gd", "extends Behavior\nfunc _tick(delta):\n\ttarget.position.y = 0.2\n")
    tool("check_script", script="behaviors/bob.gd")
    tool("test_end_turn")
    check(obj("cube_1") is None, "turn B deleted cube_1")
    check(wait_for(lambda: abs(obj(c2["id"])["position"][1] - 0.2) < 0.01), "turn B edit moved the second cube to 0.2")

    # A question-only turn leaves no undo step.
    tool("test_begin_turn", label="what is here?")
    tool("list_objects")
    steps, _ = tool("test_end_turn")

    tool("test_begin_turn", label="undo that")
    u, err = tool("undo")
    tool("test_end_turn")
    check(not err and u["undone"] == ["turn B"], "undo undoes turn B (the question turn was skipped)", u)
    check(obj("cube_1") is not None, "undo brought cube_1 back")
    check("0.2" not in read("behaviors/bob.gd"), "undo restored bob.gd from before turn B")
    check(wait_for(lambda: abs(obj(c2["id"])["position"][1] - 1.7) < 0.01), "restored behavior runs the old script again", obj(c2["id"]))
    lst, _ = tool("list_behaviors")
    check(any(b["object_id"] == "cube_1" and b["script"] == "behaviors/bob.gd" for b in lst["behaviors"]),
          "cube_1's own behavior came back with it", lst)

    tool("test_begin_turn", label="undo again")
    u, err = tool("undo")
    tool("test_end_turn")
    check(not err and u["undone"] == ["turn A"], "second undo undoes turn A", u)
    check(obj(c2["id"]) is None, "second cube is gone")
    check(not os.path.exists(os.path.join(behaviors_dir, "new_in_a.gd")), "file created in turn A is gone")

    # git history of the world folder
    time.sleep(1.0)
    gl = subprocess.run(["git", "-C", world, "log", "--oneline"], capture_output=True, text=True).stdout
    check("turn A" in gl and "undo" in gl, "world folder has git history", gl)

    # nothing left in the engine log that points at a crash
    alive = app.poll() is None
    check(alive, "app still running")
finally:
    app.terminate()
    try:
        app.wait(10)
    except subprocess.TimeoutExpired:
        app.kill()
    log.close()
    if opt.keep or failures:
        print("---- godot log (last 60 lines) ----")
        with open(log_path) as f:
            print("".join(f.readlines()[-60:]))
    if opt.keep:
        print("kept", tmp)
    else:
        shutil.rmtree(tmp, ignore_errors=True)

print(f"\n{len(failures)} failed" if failures else "\nall passed")
sys.exit(1 if failures else 0)
