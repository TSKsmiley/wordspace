#!/usr/bin/env python3
"""End-to-end test of the lobby and the tutorial.

Starts Wordspace with a dummy Claude and a throwaway user folder, then drives
it over MCP: spoken lobby commands, clicking a card with the (test) trigger,
New / Continue / back to the lobby, every tutorial step, and Exit. Saves
screenshots of the lobby and the tutorial panel when it can render (xvfb-run).

    tools/test_lobby.py [--godot godot] [--port 7981] [--out /tmp/wordspace-lobby]

Test tooling only: nothing here ships in the app.
"""
import argparse
import base64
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
ap.add_argument("--port", type=int, default=7981)
ap.add_argument("--out", default="/tmp/wordspace-lobby")
ap.add_argument("--keep", action="store_true")
opt = ap.parse_args()
os.makedirs(opt.out, exist_ok=True)

tmp = tempfile.mkdtemp(prefix="wordspace-lobby-")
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


# A stand-in for Claude Code: notes the --model it was started with, then waits for input like the real one.
def make_fake_claude(folder):
    path = os.path.join(folder, "fake_claude.sh")
    with open(path, "w") as f:
        f.write(f"""#!/bin/sh
model=none
while [ $# -gt 0 ]; do [ "$1" = --model ] && model=$2; shift; done
echo "$model $$" >> {folder}/claude_starts.txt
exec cat 3>&1 > /dev/null
""")
    os.chmod(path, 0o755)
    return path


def claude_starts(folder=tmp):
    """[(model, pid)] for every time the app started Claude."""
    path = os.path.join(folder, "claude_starts.txt")
    return [tuple(l.split()) for l in open(path)] if os.path.exists(path) else []


def alive(pid):
    try:
        return open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return False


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
                              "--flat", f"--claude={make_fake_claude(tmp)}", "--mute", f"--port={opt.port}", "--test-tools"],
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

    # ---- the lobby at startup
    s = lobby()
    check(s["active"], "lobby is shown at startup", s)
    check([c["id"] for c in s["cards"]] == ["continue", "worlds", "new", "tutorial", "settings", "exit"], "six cards in order", s)
    check(not s["cards"][1]["enabled"] and "No saved worlds" in s["cards"][1]["subtitle"], "Worlds is disabled with no saved world", s)
    check(not s["can_continue"] and not s["cards"][0]["enabled"], "Continue is disabled with no saved world", s)
    check("No saved world" in s["cards"][0]["subtitle"], "Continue says there is no saved world", s)
    check(not s["world_visible"], "the world is hidden behind the lobby", s)
    check(re.match(r"^\d+\.\d+\.\d+(\+\S+)?$", s.get("version", "")), "the lobby shows a version number", s.get("version"))
    screenshot("lobby.jpg")
    screenshot("lobby_wide.jpg", **{"from": "custom", "position": [0, 2.6, 3.2], "look_at": [0, 1.2, -2.0], "fov": 70})

    # ---- speech parsing
    cases = [
        ("Continue.", True, "continue", ""), ("resume my last world", True, "continue", ""),
        ("New world.", True, "new", ""), ("new world called castle", True, "new", "castle"),
        ("make a new one named my forest", True, "new", "my forest"), ("Tutorial", True, "tutorial", ""),
        ("teach me how this works", True, "tutorial", ""), ("Exit.", True, "exit", ""), ("quit", True, "exit", ""),
        ("Thank you.", True, "none", ""), ("lobby", False, "lobby", ""), ("Go back to the lobby.", False, "lobby", ""),
        ("main menu", False, "lobby", ""), ("build a lobby with a desk", False, "none", ""),
        ("continue", False, "none", ""), ("make a red cube", False, "none", ""),
        ("open castle", True, "open", "castle"), ("Load the Tower and Car.", True, "open", "tower and car"),
        ("load my last world", True, "continue", ""), ("load", True, "continue", ""), ("open", True, "worlds", ""),
        ("show my worlds", True, "worlds", ""), ("saved worlds", True, "worlds", ""), ("how do I play", True, "tutorial", ""),
        ("open castle", False, "none", ""),
    ]
    for text, in_lobby, want, name in cases:
        r = lobby("parse", text=text, in_lobby=in_lobby)
        check(r["choice"] == want and r["name"] == name, f"parse {text!r} ({'lobby' if in_lobby else 'world'}) -> {want} {name}", r)

    r = lobby("say", text="Thank you.")
    check(r["handled"] and r["state"]["active"], "unrelated speech in the lobby stays in the lobby", r)
    r = lobby("say", text="continue")
    check(r["state"]["active"], "continue with no saved world stays in the lobby", r)

    # ---- the Claude model: Settings > Model, or by voice
    check(s["chosen"].get("model") == "default" and [m for m, _ in claude_starts()] == ["none"],
          "Claude starts without --model by default", [s["chosen"], claude_starts()])
    s = lobby("press", option="settings")
    mc = next((c for c in s["cards"] if c["id"] == "setting:model"), None)
    check(mc and mc["title"] == "Model: Default", "the Settings page has a Model card showing the choice", s)
    screenshot("settings.jpg", **{"from": "custom", "position": [0, 1.6, 0.4], "look_at": [0, 1.45, -2.4], "fov": 85})
    s = lobby("press", option="setting:model")
    check(s["page"] == "model" and [c["id"] for c in s["cards"]] ==
          ["option:default", "option:fable", "option:opus", "option:sonnet", "option:haiku", "back"], "the Model card opens the choices", s)
    check("in use" in s["cards"][0]["subtitle"] and "in use" not in s["cards"][2]["subtitle"], "the model in use is marked", s)
    # click Opus with the trigger, as a user would
    lobby("look_at", option="option:opus")
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=True)
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=False)
    s = wait_for(lambda: (lambda x: x if x["asking"] == "opus" else None)(lobby()))
    check(s and [c["id"] for c in s["cards"]] == ["yes", "no"] and s["chosen"]["model"] == "default", "clicking Opus asks first", lobby())
    time.sleep(0.3)
    screenshot("model_confirm.jpg", **{"from": "custom", "position": [0, 1.6, 0.4], "look_at": [0, 1.45, -2.4], "fov": 85})
    s = lobby("press", option="no")
    check(s["page"] == "model" and s["asking"] == "" and s["chosen"]["model"] == "default" and len(claude_starts()) == 1,
          "No goes back to the choices without a restart", s)
    lobby("press", option="option:opus")
    s = lobby("press", option="yes")
    check(s["chosen"]["model"] == "opus" and "in use" in s["cards"][2]["subtitle"], "Yes switches to Opus", s)
    wait_for(lambda: len(claude_starts()) == 2)
    st = claude_starts()
    check([m for m, _ in st] == ["none", "opus"], "Claude is restarted with --model opus", st)
    check(wait_for(lambda: not alive(st[0][1])) and alive(st[1][1]), "the old Claude is gone, the new one runs", st)
    time.sleep(0.3)
    screenshot("model.jpg", **{"from": "custom", "position": [0, 1.6, 0.4], "look_at": [0, 1.45, -2.4], "fov": 85})
    s = lobby("press", option="option:opus")
    check(s["asking"] == "", "picking the model in use asks nothing", s)
    time.sleep(0.3)
    check(len(claude_starts()) == 2, "picking the model in use does not restart Claude", claude_starts())
    cfg = open(os.path.join(tmp, "godot", "app_userdata", "Wordspace", "settings.cfg")).read().replace(" ", "")
    check('model="opus"' in cfg, "the choice is saved in settings.cfg", cfg)
    r = lobby("say", text="Sonnet.")
    check(r["state"]["asking"] == "sonnet" and r["state"]["chosen"]["model"] == "opus", "on the page a name alone asks about it", r)
    r = lobby("say", text="banana")
    check(r["state"]["asking"] == "sonnet", "anything else keeps the question up", r)
    r = lobby("say", text="No, don't.")
    check(r["state"]["asking"] == "" and r["state"]["chosen"]["model"] == "opus", "\"no\" keeps the model", r)
    lobby("say", text="Haiku")
    r = lobby("say", text="no, sonnet")
    check(r["state"]["asking"] == "sonnet", "naming another model asks about that one", r)
    r = lobby("say", text="Yes, I'm sure.")
    check(r["state"]["chosen"]["model"] == "sonnet", "\"yes\" switches", r)
    s = lobby("press", option="back")
    check(s["page"] == "settings", "Back goes to the Settings page", s)
    check(any(c["title"] == "Model: Sonnet" for c in s["cards"]), "the Model card shows the new choice", s)
    s = lobby("press", option="back")
    check(s["page"] == "menu", "Back again goes to the main cards", s)
    r = lobby("say", text="Switch model from Sonnet to Haiku, please.")
    check(r["state"]["asking"] == "haiku", "\"switch model to haiku\" asks from the main cards too", r)
    r = lobby("say", text="yes")
    check(r["state"]["chosen"]["model"] == "haiku" and r["state"]["page"] == "model", "and yes switches", r)
    lobby("say", text="back")
    lobby("say", text="back")
    r = lobby("say", text="change the model")
    check(r["state"]["page"] == "model", "\"change the model\" shows the choices", r)
    lobby("say", text="back")
    lobby("say", text="back")
    r = lobby("say", text="use the default model")
    check(r["state"]["asking"] == "default", "going back to the default asks as well", r)
    r = lobby("say", text="okay")
    check(r["state"]["chosen"]["model"] == "default", "\"use the default model\" goes back to the default", r)
    wait_for(lambda: len(claude_starts()) == 5)
    check([m for m, _ in claude_starts()] == ["none", "opus", "sonnet", "haiku", "none"], "each change restarted Claude once", claude_starts())
    lobby("say", text="use sonnet")
    lobby("say", text="sure")
    wait_for(lambda: len(claude_starts()) == 6)

    # ---- New by voice, with a name
    r = lobby("say", text="new world called castle")
    check(r["handled"], "\"new world called castle\" is handled", r)
    s = wait_for(lambda: (lambda x: x if not x["active"] and not x["fading"] else None)(lobby()))
    check(s and not s["active"] and s["world_visible"] and s["world"] == "castle", "new world 'castle' is open", s)
    cube, err = tool("spawn_cube", position=[0, 0.15, -1.5], color="orange")
    check(not err, "can build in the new world", cube)

    # ---- in a world, "build a lobby" goes to Claude, "lobby" goes back
    r = lobby("say", text="build a lobby with a desk")
    check(not r["handled"], "\"build a lobby with a desk\" goes to Claude", r)
    r = lobby("say", text="Go back to the lobby.")
    check(r["handled"], "\"go back to the lobby\" is handled", r)
    s = wait_for(lambda: (lambda x: x if x["active"] and not x["fading"] else None)(lobby()))
    check(s and s["active"] and s["can_continue"], "back in the lobby, Continue is available", s)
    check(s and "castle" in s["cards"][0]["subtitle"], "Continue names the saved world", s)

    # ---- click Continue with the trigger, aiming at the card (the real pointing path)
    lobby("look_at", option="continue")
    time.sleep(0.2)
    s = lobby()
    check(s["cards"][0]["hovered"], "aiming at Continue highlights it", s)
    screenshot("lobby_hover.jpg")
    tool("test_input", button="trigger", hand="right", down=True)
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=False)
    tool("test_input", button="trigger", hand="right")
    s = wait_for(lambda: (lambda x: x if not x["active"] and not x["fading"] else None)(lobby()))
    check(s and not s["active"], "clicking Continue enters the world", s)
    objs, _ = tool("list_objects")
    check(any(o.get("id") == cube.get("id") for o in objs), "the world you left is still there", objs)

    # ---- poke-style: press the pedestal button for Tutorial
    lobby("say", text="main menu")
    wait_for(lambda: lobby()["active"] and not lobby()["fading"])
    lobby("look_at", option="tutorial", button=True)
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=True)
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=False)
    tool("test_input", button="trigger", hand="right")
    s = wait_for(lambda: (lambda x: x if not x["active"] and not x["fading"] else None)(lobby()))
    check(s and not s["active"], "pressing the Tutorial pedestal button starts the tutorial", s)
    t = tut()
    check(t["active"] and t["step"] == "hello", "tutorial starts at 'hello'", t)
    check(t["talk_hints"] == 2 and not t["talk_hint"], "talk-button hints exist on both controllers, hidden on flatscreen", t)
    t = tut("show_talk_hint", on=True)
    check(t["talk_hint"], "the talk-button hint shows on the 'hello' step", t)
    check(t["talk_dot"] and not t["talk_button"], "without a controller model a glowing dot marks the button", t)
    pose, _ = tool("get_user_pose")
    rh = pose["right_hand"]["position"] if isinstance(pose, dict) and "right_hand" in pose else None
    if rh:
        time.sleep(1.0)
        screenshot("talk_hint.jpg", **{"from": "custom", "position": [rh[0] + 0.06, rh[1] + 0.12, rh[2] + 0.26], "look_at": [rh[0] + 0.03, rh[1] + 0.06, rh[2] + 0.04]})
    tut("fake_controller_model")
    t = wait_for(lambda: (lambda x: x if x.get("talk_button") and x.get("talk_absent") else None)(tut()), 2.5)
    check(t and t["talk_button"] == "button_b" and not t["talk_dot"], "the controller model's own B button glows instead", tut())
    check(t and t.get("talk_anchor_error", 1) < 0.005, "the hint's line starts at the real B button, not the guessed spot", t)
    check(t and t.get("talk_line_top_error", 1) < 0.002 and t.get("talk_line_bottom_error", 1) < 0.015,
          "the line runs from the button to the bottom of the label", t)
    check(t and t["talk_absent"] == ["left"], "no hint on a controller without the button (the Frame's left one has no Y)", t)
    if rh:
        time.sleep(0.6)
        screenshot("talk_hint_model.jpg", **{"from": "custom", "position": [rh[0] + 0.06, rh[1] + 0.12, rh[2] + 0.26], "look_at": [rh[0] + 0.03, rh[1] + 0.06, rh[2] + 0.04]})
    objs, _ = tool("list_objects")
    check(objs == [], "the tutorial starts in an empty world", objs)
    # narration: a Voice button on the panel turns reading the steps aloud off and on
    check(t["narrate"] and t["voice_label"] == "Voice on", "narration is on by default", t)
    t = tut("press", button="voice")
    check(not t["narrate"] and t["voice_label"] == "Voice off" and t["queued_speech"] == 0, "the Voice button turns narration off", t)
    t = tut("press", button="voice")
    check(t["narrate"] and t["voice_label"] == "Voice on", "the Voice button turns narration back on", t)
    time.sleep(0.5)
    screenshot("tutorial.jpg")

    def turn(text, tools, pointing=None, hands=None):
        tut("request", text=text, pointing=pointing or [], hands=hands or [])
        results = []
        for name, args in tools:
            results.append(tool(name, **args))
        tut("turn_done")
        return results

    def advance(expect):
        tut("advance")
        t = wait_for(lambda: (lambda x: x if x["step"] == expect else None)(tut()), 2.0)
        check(t and t["step"] == expect, f"tutorial moves on to '{expect}'", tut())

    # hello: just talking to Claude
    tut("turn_done")
    check(not tut()["completed"], "'hello' needs the user to say something", tut())
    tut("request", text="hello")
    tut("turn_done")
    t = tut()
    check(t["completed"] and not t["talk_hint"], "'hello' completes when Claude answers; the hint hides", t)
    advance("talk")
    check(tut()["talk_hint"], "the talk-button hint shows again on 'talk'", tut())
    # talk: the rug
    turn("look around", [("list_objects", {})])
    check(not tut()["completed"], "a look-only turn does not complete 'talk'", tut())
    turn("put a cosy rug in the middle of the floor", [("spawn_cube", {"position": [0, 0.01, -1.5]})])
    check(tut()["completed"], "'talk' completes when Claude builds something", tut())
    advance("sofa")
    # sofa: "there"
    turn("put a sofa there", [("spawn_cube", {"position": [0.5, 0.15, -1.5]})])
    check(not tut()["completed"], "'sofa' needs pointing", tut())
    pointing = [{"word": "there", "gesture": True, "hit": {"point": [0.5, 0, -2], "object_id": ""}}]
    (sofa, _), = turn("put a sofa there", [("spawn_cube", {"position": [0.5, 0.4, -2.5], "size": 0.8})], pointing)
    check(tut()["completed"], "'sofa' completes with pointing", tut())
    advance("move")
    # move: "this ... there"
    pointing = [{"word": "this", "gesture": True, "hit": {"point": [0.5, 0.4, -2.5], "object_id": sofa["id"]}},
                {"word": "there", "gesture": True, "hit": {"point": [-0.5, 0, -2.5], "object_id": ""}}]
    turn("move this there", [("move_object", {"id": sofa["id"], "position": [-0.5, 0.4, -2.5]})], pointing)
    check(tut()["completed"], "'move' completes when pointing at an object", tut())
    advance("table")
    # table (flatscreen: any change)
    turn("put a coffee table one metre wide in front of the sofa", [("spawn_cube", {"position": [-0.5, 0.2, -1.6], "size": 0.4})])
    check(tut()["completed"], "'table' completes on flatscreen with a size", tut())
    advance("wrists")
    t = tut()
    check(t["skip_label"] == "Next", "wrist step on flatscreen has a Next button", t)
    tut("skip")
    check(tut()["step"] == "lamp", "Next moves on to 'lamp'", tut())
    # lamp with a working switch
    sw, swerr = tool("insert_prefab", prefab="toggle_switch", position=[0.6, 0, -2.2], label="lamp")
    tut("turn_done")
    check(not swerr and tut()["completed"], "'lamp' completes when Claude adds the switch", [sw, tut()])
    advance("lamp_on")
    time.sleep(0.4)
    check(not tut()["completed"], "'lamp_on' waits for the switch", tut())
    r, rerr = tool("set_properties", path=sw["id"], properties={"on": True})
    t = wait_for(lambda: (lambda x: x if x["completed"] else None)(tut()), 2.0)
    check(t and t["completed"], "'lamp_on' completes when the switch flips", [r, tut()])
    advance("tv")
    tv, tverr = tool("insert_prefab", prefab="tv", position=[-0.5, 0, -0.6])
    tut("turn_done")
    check(not tverr and tut()["completed"], "'tv' completes with the TV prefab", [tv, tut()])
    advance("tv_on")
    time.sleep(0.4)
    r, rerr = tool("set_properties", path=tv["id"], properties={"on": False})
    t = wait_for(lambda: (lambda x: x if x["completed"] else None)(tut()), 2.0)
    check(t and t["completed"], "'tv_on' completes when the TV is switched", [r, tut()])
    advance("save")
    sv, serr = tool("save_prefab", object_id=tv["id"], name="my_tv")
    tut("turn_done")
    check(not serr and tut()["completed"], "'save' completes with save_prefab", [sv, tut()])
    advance("undo")
    tut("request", text="undo")
    u, uerr = tool("undo")
    tut("turn_done")
    check(not uerr and tut()["completed"], "'undo' completes with undo", [u, tut()])
    advance("finish")
    t = tut()
    check(t["skip_label"] == "Done", "last step offers Done", t)
    screenshot("tutorial_finish.jpg")

    # tutorial -> lobby by voice
    lobby("say", text="lobby")
    s = wait_for(lambda: (lambda x: x if x["active"] and not x["fading"] else None)(lobby()))
    check(s and s["active"] and not tut()["active"], "saying 'lobby' ends the tutorial and opens the lobby", [s, tut()])
    check(s and "castle" in s["cards"][0]["subtitle"], "the tutorial did not replace the last world", s)

    # ---- more than one world: New never replaces another world
    def enter_and_wait(**kw):
        return wait_for(lambda: (lambda x: x if not x["active"] and not x["fading"] else None)(lobby()))

    def lobby_and_wait():
        lobby("say", text="lobby")
        return wait_for(lambda: (lambda x: x if x["active"] and not x["fading"] else None)(lobby()))

    lobby("say", text="new world")
    s = enter_and_wait()
    check(s and s["world"] == "World 1", "an unnamed new world is called World 1", s)
    tool("spawn_cube", position=[0, 0.15, -1.2], color="blue")
    tool("spawn_cube", position=[0.4, 0.15, -1.2], color="green")
    s = lobby_and_wait()
    check(s and "World 1" in s["cards"][0]["subtitle"], "Continue now opens World 1", s)
    check(s and s["cards"][1]["enabled"] and "2 saved worlds" in s["cards"][1]["subtitle"], "Worlds lists two saved worlds", s)
    lobby("say", text="new world called castle")
    s = enter_and_wait()
    check(s and s["world"] == "castle 2", "a taken name gets a number (castle 2)", s)
    tool("spawn_cube", position=[0, 0.15, -1.0], color="red")
    s = lobby_and_wait()
    saves = os.path.join(tmp, "godot", "app_userdata", "Wordspace", "saves")
    slots = sorted(d for d in os.listdir(saves) if not d.startswith(("_", ".")) and os.path.isdir(os.path.join(saves, d)))
    check(slots == ["castle", "castle-2", "world-1"], "each world has its own save folder", slots)

    # ---- the Worlds page
    lobby("look_at", option="worlds")
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=True)
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=False)
    s = wait_for(lambda: (lambda x: x if x["page"] == "worlds" else None)(lobby()))
    ids = [c["id"] for c in s["cards"]] if s else []
    check(s and ids[:3] == ["world:castle-2", "world:world-1", "world:castle"] and "back" in ids,
          "clicking Worlds lists the worlds, last played first, with Back", ids)
    check(s and "1 object" in s["cards"][0]["subtitle"] and "saved" in s["cards"][0]["subtitle"], "world cards say when they were saved and what they hold", s)
    time.sleep(0.3)
    screenshot("worlds.jpg", **{"from": "custom", "position": [0, 1.6, 0.4], "look_at": [0, 1.45, -2.4], "fov": 85})
    lobby("say", text="back")
    check(lobby()["page"] == "menu", "\"back\" returns to the main cards", lobby())
    lobby("say", text="worlds")
    lobby("look_at", option="world:world-1")
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=True)
    time.sleep(0.2)
    tool("test_input", button="trigger", hand="right", down=False)
    s = enter_and_wait()
    objs, _ = tool("list_objects")
    check(s and s["world"] == "World 1" and len(objs) == 2, "picking World 1 opens it with its two cubes", [s, objs])
    sky, _ = tool("set_environment", sky={"top_color": "#ff0000"})
    s = lobby_and_wait()
    check(s and s["lobby_sky_intact"], "the lobby keeps its own night sky", s)
    screenshot("lobby_after_world.jpg")
    r = lobby("say", text="open castle")
    s = enter_and_wait()
    env, _ = tool("set_environment")
    check(env["sky"].get("top_color") != "#ff0000", "castle does not get World 1's red sky", env.get("sky"))
    objs, _ = tool("list_objects")
    check(s and s["world"] == "castle" and any(o.get("id") == cube.get("id") for o in objs), "\"open castle\" opens castle, cube and all", [s, objs])
    s = lobby_and_wait()
    lobby("say", text="worlds")
    r = lobby("say", text="castle two")  # spoken number
    s = enter_and_wait()
    check(s and s["world"] == "castle 2", "on the Worlds page a name alone opens that world", s)
    s = lobby_and_wait()
    lobby("say", text="open world one")
    s = enter_and_wait()
    env, _ = tool("set_environment")
    check(s and s["world"] == "World 1" and env["sky"].get("top_color") == "#ff0000", "World 1 comes back with its own red sky", [s, env.get("sky")])
    check(lobby()["lobby_sky_intact"], "opening worlds never paints the lobby's sky", lobby())
    r = lobby("say", text="open the kitchen")
    check(not r["handled"], "\"open the kitchen\" in a world goes to Claude", r)
    s = lobby_and_wait()
    r = lobby("say", text="open the kitchen")
    check(r["state"]["active"], "an unknown world stays in the lobby", r)

    # ---- Exit
    lobby("press", option="exit")
    try:
        code = app.wait(timeout=6)
        check(code == 0, "Exit closes the app cleanly", code)
        check(not any(alive(p) for _, p in claude_starts()), "no Claude process is left behind", claude_starts())
    except subprocess.TimeoutExpired:
        check(False, "Exit closes the app")
finally:
    if app.poll() is None:
        os.killpg(app.pid, 9)
    log.close()
    errors = [l for l in open(log_path) if "ERROR" in l or "SCRIPT ERROR" in l]
    check(not [e for e in errors if "lobby" in e.lower() or "tutorial" in e.lower()], "no lobby/tutorial errors in the log", errors[:10])
    if failures or opt.keep:
        print("---- godot log (last 60 lines) ----")
        print("".join(open(log_path).readlines()[-60:]))
    if not opt.keep:
        shutil.rmtree(tmp, ignore_errors=True)

# ---- migration: a save folder from before per-world slots (one _autosave + a named save)
mig = tempfile.mkdtemp(prefix="wordspace-migrate-")
saves = os.path.join(mig, "godot", "app_userdata", "Wordspace", "saves")


def seed(slug, meta):
    os.makedirs(os.path.join(saves, slug), exist_ok=True)
    with open(os.path.join(saves, slug, "meta.json"), "w") as f:
        json.dump(meta, f)


seed("_autosave", {"name": "last session", "world_name": "Tower and Car", "saved_at": "2026-12-17 10:00:00", "objects": 3})
seed("tower-and-car", {"name": "tower-and-car", "world_name": "Tower and Car", "saved_at": "2026-12-16 09:00:00", "objects": 2})
seed("garden", {"name": "Garden", "world_name": "Garden", "saved_at": "2026-12-15 09:00:00", "objects": 1})
with open(os.path.join(os.path.dirname(saves), "settings.cfg"), "w") as f:
    f.write('[claude]\n\nmodel="opus"\n')
env = dict(os.environ, XDG_DATA_HOME=mig, HOME=mig)
log = open(os.path.join(mig, "godot.log"), "w")
app = subprocess.Popen(cmd + ["--xr-mode", "off", "--path", os.path.join(ROOT, "game"), "--",
                              "--flat", f"--claude={make_fake_claude(mig)}", "--mute", f"--port={opt.port}", "--test-tools"],
                       env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
try:
    for _ in range(150):
        try:
            rpc("initialize")
            break
        except Exception:
            time.sleep(0.2)
    time.sleep(1.0)
    s = lobby()
    check(not os.path.exists(os.path.join(saves, "_autosave")), "the old _autosave is moved, not left behind", os.listdir(saves))
    meta = json.load(open(os.path.join(saves, "tower-and-car", "meta.json")))
    check(meta.get("saved_at") == "2026-12-17 10:00:00" and meta.get("name") == "Tower and Car",
          "the newer old autosave becomes the Tower and Car world", meta)
    backups = os.listdir(os.path.join(saves, "_backup")) if os.path.isdir(os.path.join(saves, "_backup")) else []
    old = [b for b in backups if b.startswith("tower-and-car-")]
    check(len(old) == 1 and json.load(open(os.path.join(saves, "_backup", old[0], "meta.json")))["saved_at"] == "2026-12-16 09:00:00",
          "the older named save is kept in _backup", backups)
    check("Tower and Car" in s["cards"][0]["subtitle"], "Continue opens Tower and Car after the migration", s)
    check("2 saved worlds" in s["cards"][1]["subtitle"], "Worlds lists Tower and Car and Garden", s)
    lobby("press", option="worlds")
    ids = [c["id"] for c in lobby()["cards"]]
    check(ids[:2] == ["world:tower-and-car", "world:garden"], "the migrated world is first on the Worlds page", ids)
    lobby("press", option="back")
    check(s["chosen"]["model"] == "opus" and [m for m, _ in claude_starts(mig)] == ["opus"], "the saved model is used at the next start", claude_starts(mig))
    lobby("press", option="exit")
    app.wait(timeout=6)
    # --claude-model= beats the saved choice
    app = subprocess.Popen(app.args + ["--claude-model=haiku"], env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    wait_for(lambda: len(claude_starts(mig)) == 2, 20.0)
    check([m for m, _ in claude_starts(mig)] == ["opus", "haiku"], "--claude-model= beats the saved model", claude_starts(mig))
finally:
    if app.poll() is None:
        os.killpg(app.pid, 9)
    log.close()
    if not opt.keep:
        shutil.rmtree(mig, ignore_errors=True)

print(f"\n{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
sys.exit(1 if failures else 0)
