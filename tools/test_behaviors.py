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


def tool(_tool, **args):
    res = rpc("tools/call", {"name": _tool, "arguments": args})["result"]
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
                        "--flat", "--no-lobby", "--claude=/bin/true", f"--port={opt.port}", "--test-tools"],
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
    for n in ["attach_behavior", "detach_behavior", "list_behaviors", "check_script", "get_errors", "undo", "spawn_cube",
              "list_prefabs", "insert_prefab", "save_prefab"]:
        check(n in names, f"tool {n} is listed")
    check(os.path.exists(os.path.join(world, ".wordspace", "behavior_api.md")), "API doc written to the world folder")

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

    # Scenery (sun, floor) and materials edited in place are part of undo too.
    sun0, _ = tool("inspect", path="Sun", properties=["light_color"])
    floor0, _ = tool("inspect", path="floor/MeshInstance3D")
    tool("test_begin_turn", label="sunset and a red floor")
    r1, e1 = tool("set_properties", path="Sun", properties={"light_color": "#ff8844"})
    r2, e2 = tool("set_properties", path="floor/MeshInstance3D", properties={"material_override:albedo_color": "red"})
    env0, _ = tool("inspect", path="WorldEnvironment")
    r3, e3 = tool("set_properties", path="WorldEnvironment", properties={"environment:ambient_light_energy": 3.5})
    check(not e3, "changed the environment in place", r3)
    tool("test_end_turn")
    check(not e1 and not e2, "changed the sun colour and the floor material in place", [r1, r2])
    tool("test_begin_turn", label="undo the scenery")
    u, err = tool("undo")
    tool("test_end_turn")
    sun1, _ = tool("inspect", path="Sun", properties=["light_color"])
    floor1, _ = tool("inspect", path="floor/MeshInstance3D")
    env1, _ = tool("inspect", path="WorldEnvironment")
    check("3.5" not in json.dumps(env1) and json.dumps(env1) == json.dumps(env0), "undo restores the environment (into the live one)", [env0, env1])
    check(not err and sun1["properties"]["light_color"] == sun0["properties"]["light_color"], "undo restores the sun colour", [sun0, sun1])
    check(json.dumps(floor1).count("ff0000") == 0 and json.dumps(floor1) == json.dumps(floor0).replace(floor0.get("path", ""), floor1.get("path", "")),
          "undo restores a material edited in place", [floor0, floor1])

    # git history of the world folder
    def git_log():
        return subprocess.run(["git", "-C", world, "log", "--oneline"], capture_output=True, text=True).stdout

    # Commits run in the background, so give a slow machine time to catch up.
    check(wait_for(lambda: "turn A" in git_log() and "undo" in git_log(), 10), "world folder has git history", git_log())

    # --- controller input (flatscreen: both hands are the crosshair at the camera) ---
    # The camera starts at (0, 1.6, 0) looking down -Z.
    for o in list(tool("list_objects")[0]):
        tool("delete_object", id=o["id"])
    aimed, _ = tool("spawn_cube", position=[0, 1.6, -2.5], color="blue")
    aside, _ = tool("spawn_cube", position=[2, 1.6, -2.5], color="blue")
    write("behaviors/clicker.gd", """extends Behavior
func _tick(delta):
\tif clicked():
\t\tnote("clicked " + target.name + " pressed=" + str(is_pressed("trigger", "right")))
\tif just_pressed("grip"):
\t\tnote("aim " + str(aim_hit().get("object_id", "")) + " pointing=" + str(is_pointing_at()))
""")
    for c in (aimed, aside):
        r, err = tool("attach_behavior", object_id=c["id"], script="behaviors/clicker.gd")
        check(not err, f"attached clicker to {c['id']}", r)
    tool("get_errors", clear=True)
    tool("test_input", button="trigger", hand="right", down=True)
    time.sleep(0.5)
    tool("test_input", button="trigger", hand="right", down=False)
    notes = [e["text"] for e in events("note")]
    check(notes.count(f"clicked {aimed['id']} pressed=true") == 1 and not any(aside["id"] in n for n in notes),
          "clicked() fires once, only on the object pointed at", notes)
    # Edit mode: the grip belongs to the builder (grab), so behaviors don't see it.
    tool("get_errors", clear=True)
    tool("test_input", button="grip", hand="left", down=True)
    time.sleep(0.3)
    tool("test_input", button="grip", hand="left", down=False)
    time.sleep(0.2)
    check(not any(n.startswith("aim ") for n in (e["text"] for e in events("note"))),
          "edit mode keeps the grip from behaviors", events("note"))
    r, err = tool("set_mode", mode="play")
    check(not err and r["mode"] == "play", "set_mode play", r)
    tool("test_input", button="grip", hand="left", down=True)
    time.sleep(0.3)
    tool("test_input", button="grip", hand="left", down=False)
    time.sleep(0.2)
    notes = [e["text"] for e in events("note")]
    check(f"aim {aimed['id']} pointing=true" in notes and f"aim {aimed['id']} pointing=false" in notes,
          "play mode: aim_hit() names the object; is_pointing_at() is true only for it", notes)
    tool("set_mode", mode="edit")
    tool("test_input", button="grip", hand="left")  # release the override
    # Holding the menu button (Tab) for a second switches modes; a short press doesn't.
    tool("test_input", button="menu", hand="right", down=True)
    time.sleep(0.3)
    tool("test_input", button="menu", hand="right", down=False)
    time.sleep(0.2)
    tool("test_input", button="menu", hand="right", down=True)
    time.sleep(1.2)
    tool("test_input", button="menu", hand="right", down=False)
    time.sleep(0.2)
    tool("test_input", button="menu", hand="right")
    modes = [e["data"]["mode"] if "data" in e else e.get("mode") for e in tool("get_events", types=["mode"])[0]["events"]]
    check(modes[-2:] == ["edit", "play"] and modes.count("play") == 2, "holding menu switches to play, a short press doesn't", modes)
    tool("set_mode", mode="edit")
    write("behaviors/badbutton.gd", 'extends Behavior\nfunc _tick(delta):\n\tis_pressed("trigerr")\n')
    tool("attach_behavior", object_id=aimed["id"], script="behaviors/badbutton.gd")
    time.sleep(0.3)
    check(any("unknown button" in e.get("message", "") and e["script"] == "behaviors/badbutton.gd" for e in events("runtime_error")),
          "a misspelt button is reported against the script", events("runtime_error"))
    for c in (aimed, aside):
        tool("delete_object", id=c["id"])

    # --- prefabs ---------------------------------------------------------------
    lp, _ = tool("list_prefabs")
    names = [p["name"] for p in lp["built_in"]]
    check(all(n in names for n in ["push_button", "toggle_switch", "slider", "lever", "tv", "power_button", "movement"]), "list_prefabs lists the built-ins", names)
    hub, _ = tool("spawn_cube", position=[3, 0.15, -3], color="gray")
    WALL = dict(position=[0, 1.6, -1.5], normal=[0, 0, 1])  # faces the camera, under the crosshair

    def listen(src, **params):
        write("behaviors/listener.gd", "extends Behavior\n" + src)
        r, err = tool("attach_behavior", object_id=hub["id"], script="behaviors/listener.gd", params=params)
        check(not err, "listener attached", r)
        return r["behavior_id"]

    def click(button="trigger", hold=0.3):
        tool("test_input", button=button, hand="right", down=True)
        time.sleep(hold)
        tool("test_input", button=button, hand="right", down=False)
        time.sleep(0.2)

    b, err = tool("insert_prefab", prefab="push_button", label="Go", color="orange", **WALL)
    check(not err and b["id"].startswith("push_button_") and "pressed()" in b["signals"], "inserted a push button", b)
    lid = listen("func _ready():\n\tvar b = find_object(params.b)\n\tb.pressed.connect(func(): note(\"pressed\"))\n\tb.released.connect(func(): note(\"released\"))\n", b=b["id"])
    tool("get_errors", clear=True)
    click()
    notes = [e["text"] for e in events("note")]
    check(notes == ["pressed", "released"], "push button: pressed then released reach a behavior", notes)
    tool("detach_behavior", behavior_id=lid)
    tool("delete_object", id=b["id"])

    t, err = tool("insert_prefab", prefab="toggle_switch", params={"on": True}, **WALL)
    check(not err, "inserted a toggle switch, on", t)
    lid = listen("func _ready():\n\tfind_object(params.t).toggled.connect(func(on): note(\"on=\" + str(on)))\n", t=t["id"])
    tool("get_errors", clear=True)
    click()
    click()
    notes = [e["text"] for e in events("note")]
    check(notes == ["on=false", "on=true"], "toggle switch flips on each click", notes)
    tool("detach_behavior", behavior_id=lid)
    tool("delete_object", id=t["id"])

    sl, err = tool("insert_prefab", prefab="slider", params={"value": 0.1}, **WALL)
    check(not err, "inserted a slider at 0.1", sl)
    lid = listen("func _ready():\n\tfind_object(params.s).value_changed.connect(func(v): note(\"v=%.2f\" % v))\n", s=sl["id"])
    tool("get_errors", clear=True)
    click(hold=0.4)
    notes = [e["text"] for e in events("note")]
    check(bool(notes) and notes[-1] == "v=0.50", "dragging the slider at its middle sets 0.5", notes)
    tool("detach_behavior", behavior_id=lid)
    tool("delete_object", id=sl["id"])

    lv, err = tool("insert_prefab", prefab="lever", params={"value": 0.0}, **WALL)
    check(not err, "inserted a lever", lv)
    tool("delete_object", id=lv["id"])

    tv, err = tool("insert_prefab", prefab="tv", position=[0, 0, -4], params={"power_style": "smart"})
    check(not err and tv["id"] == "tv_1", "inserted a smart-style TV", tv)
    pb, err = tool("insert_prefab", prefab="power_button", params={"target": tv["id"]}, label="TV", **WALL)
    check(not err, "inserted a power button for it", pb)
    lid = listen("func _ready():\n\tfind_object(params.tv).toggled.connect(func(on): note(\"tv on=\" + str(on)))\n", tv=tv["id"])
    tool("get_errors", clear=True)
    click()
    time.sleep(0.5)
    click()
    notes = [e["text"] for e in events("note")]
    check(notes == ["tv on=false", "tv on=true"], "power button switches the TV off and on", notes)
    r, err = tool("insert_prefab", prefab="tv", position=[0, 0, -4], params={"volume": 3})
    check(err and "unknown setting" in json.dumps(r), "unknown prefab settings are refused", r)

    # --- save that, then put it in again ----------------------------------------
    write("behaviors/spin.gd", "extends Behavior\nfunc _tick(delta):\n\ttarget.rotate_y(delta)\n")
    tool("attach_behavior", object_id=tv["id"], script="behaviors/spin.gd", params={"speed": 2})
    s_, err = tool("save_prefab", object_id=tv["id"], name="spinning_tv", description="the TV, spinning")
    check(not err and s_["behaviors"] == 1, "save_prefab saved the TV with its behavior", s_)
    lib = os.path.join(tmp, "godot", "app_userdata", "Wordspace", "library")
    check(os.path.exists(os.path.join(lib, "spinning_tv.tscn")) and os.path.exists(os.path.join(lib, "spinning_tv.json")),
          "saved into the shared user://library")
    lp, _ = tool("list_prefabs")
    check(any(p["name"] == "spinning_tv" for p in lp["saved"]), "list_prefabs shows the saved item", lp["saved"])
    os.remove(os.path.join(behaviors_dir, "spin.gd"))  # as if in another world without the script
    tool("detach_behavior", behavior_id=[b for b in tool("list_behaviors")[0]["behaviors"] if b["script"] == "behaviors/spin.gd"][0]["behavior_id"])
    ins, err = tool("insert_prefab", prefab="spinning_tv", position=[3, 0, -4])
    check(not err and "behavior_errors" not in ins, "inserted the saved TV", ins)
    lst, _ = tool("list_behaviors")
    check(any(b["object_id"] == ins["id"] and b["script"] == "behaviors/spin.gd" and b["params"] == {"speed": 2} for b in lst["behaviors"]),
          "its behavior came back, script restored into this world", lst)
    check(os.path.exists(os.path.join(behaviors_dir, "spin.gd")), "spin.gd written back")
    objs = [o for o in tool("list_objects")[0] if o["id"] == ins["id"]]
    check(objs and objs[0]["type"] == "PrefabTV", "the saved TV is a working PrefabTV again", objs)

    # --- grabbing objects by hand (grip) -------------------------------------
    tool("test_look", position=[0, 1.6, 0], target=[0, 1.6, -3])
    tool("test_begin_turn", label="a cube to grab")
    g, err = tool("spawn_cube", position=[0, 1.6, -3], color="orange")
    tool("test_end_turn")
    gid = g["id"]
    # grabbing is opt-in: an unmarked object stays put
    tool("test_input", button="grip", hand="right", down=True)
    time.sleep(0.3)
    tool("test_look", position=[0, 1.6, 0], target=[2, 1.6, -3])
    time.sleep(0.4)
    tool("test_input", button="grip", hand="right", down=False)
    time.sleep(0.2)
    check(abs(obj(gid)["position"][0]) < 0.01, "an object not marked grabbable can't be grabbed", obj(gid))
    ev, _ = tool("get_events", types=["grab"])
    check(not any(e.get("object") == gid for e in ev["events"]), "no grab event for an unmarked object", ev)
    tool("test_look", position=[0, 1.6, 0], target=[0, 1.6, -3])
    r, err = tool("set_properties", path=gid, properties={"metadata/grabbable": True})
    check(not err, "mark the cube grabbable", r)
    tool("test_input", button="grip", hand="right", down=True)
    time.sleep(0.3)
    tool("test_look", position=[0, 1.6, 0], target=[2, 1.6, -3])
    check(wait_for(lambda: obj(gid)["position"][0] > 1.5), "a grabbed cube follows the pointer", obj(gid))
    tool("test_input", button="grip", hand="right", down=False)
    time.sleep(0.3)
    moved = obj(gid)["position"]
    tool("test_look", position=[0, 1.6, 0], target=[0, 1.6, -3])
    time.sleep(0.3)
    check(obj(gid)["position"] == moved, "released cube stays where it was let go", obj(gid))
    ev, _ = tool("get_events", types=["grab", "release"])
    kinds = [(e["type"], e.get("object"), e.get("how")) for e in ev["events"]]
    check(("grab", gid, "pointing") in kinds and any(k[0] == "release" and k[1] == gid for k in kinds),
          "grab and release are in the event log", ev)
    tool("test_begin_turn", label="undo the move")
    u, err = tool("undo")
    tool("test_end_turn")
    check(not err and abs(obj(gid)["position"][0]) < 0.01, "undo puts a hand-moved object back", [u, obj(gid)])
    # grabbable objects can be picked up in play mode too
    tool("set_mode", mode="play")
    tool("test_input", button="grip", hand="right", down=True)
    time.sleep(0.3)
    tool("test_look", position=[0, 1.6, 0], target=[2, 1.6, -3])
    check(wait_for(lambda: obj(gid)["position"][0] > 1.5), "a grabbable cube can be grabbed in play mode", obj(gid))
    tool("test_input", button="grip", hand="right", down=False)
    time.sleep(0.2)
    tool("set_mode", mode="edit")
    tool("test_look", position=[0, 1.6, 0], target=[0, 1.6, -3])
    tool("set_properties", path=gid, properties={"position": [0, 1.6, -3]})
    time.sleep(0.2)
    tool("set_properties", path=gid, properties={"metadata/grabbable": False})
    tool("test_input", button="grip", hand="right", down=True)
    time.sleep(0.3)
    tool("test_look", position=[0, 1.6, 0], target=[2, 1.6, -3])
    time.sleep(0.3)
    tool("test_input", button="grip", hand="right", down=False)
    check(abs(obj(gid)["position"][0]) < 0.01, "grabbable = false pins an object", obj(gid))
    tool("test_look", position=[0, 1.6, 0], target=[0, 1.6, -3])
    tool("delete_object", id=gid)

    # a loose physics piece inside an object is grabbed on its own
    box = lambda n, x: {"type": "RigidBody3D", "name": n, "position": [x, 0, 0], "properties": {"freeze": True},
                        "children": [{"type": "MeshInstance3D", "properties": {"mesh": {"type": "BoxMesh", "size": [0.3, 0.3, 0.3]}}, "collision": "convex"}]}
    tool("test_begin_turn", label="a tower")
    t, err = tool("create_node", node={"type": "Node3D", "name": "tower", "position": [0, 1.6, -3], "properties": {"metadata/grabbable": True},
                                       "children": [box("b1", 0), box("b2", 0.6)]})
    tool("test_end_turn")
    check(not err, "built a two-piece tower", t)
    tool("test_input", button="grip", hand="right", down=True)
    time.sleep(0.3)
    tool("test_look", position=[0, 1.6, 0], target=[0, 2.6, -3])
    time.sleep(0.4)
    tool("test_input", button="grip", hand="right", down=False)
    time.sleep(0.2)
    gp = lambda path: tool("inspect", path=path)[0]["global_transform"]["origin"]
    b1, b2, top = gp("tower/b1"), gp("tower/b2"), gp("tower")
    check(b1[1] > 2.1 and abs(b2[1] - 1.6) < 0.01 and abs(top[1] - 1.6) < 0.01,
          "grip takes the piece pointed at, not the whole tower", [b1, b2, top])
    tool("test_input", button="grip", hand="right")
    tool("test_look", position=[0, 1.6, 0], target=[0, 1.6, -3])

    # system prompt carries the API; CLAUDE.md no longer imports it
    check("@.wordspace/behavior_api.md" not in read("CLAUDE.md"), "CLAUDE.md no longer imports the API doc")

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
