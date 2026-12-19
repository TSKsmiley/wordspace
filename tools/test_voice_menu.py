#!/usr/bin/env python3
"""End-to-end test of picking Claude's voice: the lobby's Settings > Voice card,
the voice menu, "Use this voice", settings.cfg and the set_voice tool.

Starts Wordspace flatscreen with a dummy Claude, a throwaway home folder holding
four fake voices, and a fake piper (prints silence), then drives it over MCP.
Test tooling only: nothing here ships in the app.
"""
import argparse
import glob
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
ap.add_argument("--port", type=int, default=7984)
ap.add_argument("--keep", action="store_true")
ap.add_argument("--screenshot", help="also open the menu with the full 13-voice set and save a picture here")
opt = ap.parse_args()

tmp = tempfile.mkdtemp(prefix="wordspace-voice-")
env = dict(os.environ, XDG_DATA_HOME=tmp, HOME=tmp)
URL = f"http://127.0.0.1:{opt.port}/mcp"
failures = []
next_id = [0]

voices = os.path.join(tmp, ".local", "share", "wordspace-piper")
os.makedirs(voices)
for v in ["en_US-ryan-high", "en_US-libritts_r-medium", "en_US-amy-medium", "en_GB-alba-medium"]:
    open(os.path.join(voices, v + ".onnx"), "w").write("fake")
    json.dump({"audio": {"sample_rate": 22050}}, open(os.path.join(voices, v + ".onnx.json"), "w"))
fake_piper = os.path.join(tmp, "fake_piper.sh")
with open(fake_piper, "w") as f:
    f.write("#!/bin/sh\n# reads lines, prints 0.1 s of silence for each\nwhile read l; do head -c 4410 /dev/zero; done\n")
os.chmod(fake_piper, 0o755)


def rpc(method, params=None):
    next_id[0] += 1
    body = json.dumps({"jsonrpc": "2.0", "id": next_id[0], "method": method, "params": params or {}}).encode()
    req = urllib.request.Request(URL, body, {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read())


def tool(_tool, **args):
    res = rpc("tools/call", {"name": _tool, "arguments": args})["result"]
    if res["content"][0].get("type") == "image":
        return res["content"][0], res["isError"]
    try:
        return json.loads(res["content"][0]["text"]), res["isError"]
    except ValueError:
        return res["content"][0]["text"], res["isError"]


def check(cond, what, detail=None):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        failures.append(what)
        if detail is not None:
            print("     ", json.dumps(detail)[:1500])


def lobby(action="state", **kw):
    return tool("test_lobby", action=action, **kw)[0]


def menu(**kw):
    return tool("test_voice_menu", **kw)[0]


def card(state, cid):
    return next((c for c in state["cards"] if c["id"] == cid), None)


def cfg_text():
    return "".join(open(f).read() for f in glob.glob(os.path.join(tmp, "**", "settings.cfg"), recursive=True)).replace(" ", "")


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
                              "--flat", "--claude=/bin/true", f"--piper={fake_piper}", "--voice-quality=performance",
                              f"--port={opt.port}", "--test-tools"],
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

    # ---- the Settings page has a Voice card that names the current voice
    s = lobby("press", option="settings")
    vc = card(s, "setting:voice")
    check(vc is not None, "the Settings page has a Voice card", s)
    check(vc and vc["title"] == "Voice: LibriTTS", "the Voice card names the voice in use", vc)
    check(not menu()["open"], "the voice menu starts closed")

    # ---- pressing it opens the voice menu with every installed voice
    lobby("press", option="setting:voice")
    m = menu()
    check(m["open"], "the Voice card opens the voice menu", m)
    ids = [c["id"] for c in m["cards"]]
    check(ids == ["voice:0", "voice:1", "voice:2", "voice:3", "use", "close"], "four voices, Use this voice, Close", ids)
    names = [c["title"] for c in m["cards"][:4]]
    check(names == ["Alba", "Amy", "LibriTTS", "Ryan"], "voices sorted by file name, short names", names)
    check(card(m, "voice:0")["subtitle"].startswith("woman, Scottish"), "curated voices say what they sound like", card(m, "voice:0"))
    check("in use" in card(m, "voice:2")["subtitle"], "the voice in use is marked", card(m, "voice:2"))
    check(not card(m, "use")["enabled"], "Use this voice is off until a voice is heard", card(m, "use"))

    # ---- listen to Alba, then use it
    m = menu(press="voice:0")
    check("listening" in card(m, "voice:0")["subtitle"] and card(m, "use")["enabled"], "pressing a voice plays it and enables Use", m)
    m = menu(press="use")
    check(m["good"] == "en_GB-alba-medium.onnx" and m["performance"] == "en_GB-alba-medium.onnx",
          "Use this voice sets it for both qualities", m)
    check("in use" in card(m, "voice:0")["subtitle"] and not card(m, "use")["enabled"], "Alba is now marked in use", m)
    t = cfg_text()
    check('good="en_GB-alba-medium"' in t and 'performance="en_GB-alba-medium"' in t, "the choice is saved in settings.cfg", t)
    m = menu(press="close")
    check(not m["open"], "Close closes the menu")
    s = lobby()
    check(card(s, "setting:voice")["title"] == "Voice: Alba", "the Voice card shows the new voice", card(s, "setting:voice"))

    # ---- the voice survives a quality switch (the annoying one never comes back)
    r, err = tool("set_voice_quality", quality="good")
    check(not err and r["quality"] == "good", "switch to the good voice", r)
    lv, _ = tool("list_voices")
    cur = [v["voice"] for v in lv["voices"] if v["current"]]
    check(cur == ["en_GB-alba-medium"], "still Alba after a quality switch", lv)
    check(any(v.get("sounds_like") == "woman, American" for v in lv["voices"]), "list_voices says what voices sound like", lv)

    # ---- Claude's set_voice does the same
    r, err = tool("set_voice", voice="en_US-amy-medium")
    check(not err, "set_voice works", r)
    t = cfg_text()
    check('good="en_US-amy-medium"' in t and 'performance="en_US-amy-medium"' in t, "set_voice is saved for both qualities", t)
    r, err = tool("set_voice", voice="nobody")
    check(err, "set_voice refuses an unknown voice", r)

    # ---- by voice: "I don't like your voice" opens the menu
    r = tool("test_fly", say="I don't like your voice")[0]
    check(menu()["open"], "\"I don't like your voice\" opens the voice menu", r)
    menu(press="close")

    if opt.screenshot:
        import base64
        for v in ["en_US-lessac-medium", "en_US-kristin-medium", "en_US-hfc_female-medium", "en_US-joe-medium",
                  "en_US-john-medium", "en_US-norman-medium", "en_GB-cori-medium", "en_GB-alan-medium",
                  "en_GB-northern_english_male-medium"]:
            open(os.path.join(voices, v + ".onnx"), "w").write("fake")
            json.dump({"audio": {"sample_rate": 22050}}, open(os.path.join(voices, v + ".onnx.json"), "w"))
        tool("test_look", position=[0, 1.6, 0], target=[0, 1.5, -2])
        tool("open_voice_menu")
        menu(press="voice:5")
        time.sleep(0.5)
        img, _ = tool("capture_view", width=1280, height=720)
        if isinstance(img, dict) and "data" in img:
            open(opt.screenshot, "wb").write(base64.b64decode(img["data"]))
finally:
    if app.poll() is None:
        os.killpg(app.pid, 9)
    log.close()
    if failures or opt.keep:
        print("log:", log_path)
        if failures:
            print(open(log_path).read()[-3000:])
    if not opt.keep and not failures:
        shutil.rmtree(tmp, ignore_errors=True)

print(f"\n{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
sys.exit(1 if failures else 0)
