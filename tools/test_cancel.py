#!/usr/bin/env python3
"""End-to-end test of taking a request back by voice: "put a sofa there, cancel".

Starts Wordspace flatscreen with a stand-in for Claude that writes down every
message it gets and never answers, so it stays "busy". Then checks which spoken
requests reach it. Test tooling only: nothing here ships in the app.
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
ap.add_argument("--port", type=int, default=7985)
opt = ap.parse_args()

tmp = tempfile.mkdtemp(prefix="wordspace-cancel-")
env = dict(os.environ, XDG_DATA_HOME=tmp, HOME=tmp)
failures = []
got = os.path.join(tmp, "got.txt")
fake_claude = os.path.join(tmp, "fake_claude.sh")
with open(fake_claude, "w") as f:
    # fd 3 keeps the output pipe open: the app takes a closed one to mean Claude has quit
    f.write(f"#!/bin/sh\nexec cat 3>&1 >> {got}\n")
os.chmod(fake_claude, 0o755)


def tool(name, **args):
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args}}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{opt.port}/mcp", body, {"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(json.loads(r.read())["result"]["content"][0]["text"])


def say(text):
    return tool("test_say", text=text)


def sent():
    """What reached Claude, without the context block."""
    time.sleep(0.2)
    if not os.path.exists(got):
        return []
    return [json.loads(l)["message"]["content"][0]["text"].split("\n\n<context>")[0] for l in open(got)]


def check(cond, what, detail=None):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        failures.append(what)
        print("     ", json.dumps(detail)[:1000])


def start(*extra):
    app = subprocess.Popen([opt.godot, "--headless", "--xr-mode", "off", "--path", os.path.join(ROOT, "game"), "--", "--flat",
                            f"--claude={fake_claude}", "--mute", f"--port={opt.port}", "--test-tools", *extra],
                           env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    for _ in range(150):
        try:
            tool("get_user_pose")
            return app
        except Exception:
            time.sleep(0.2)
    raise SystemExit("Wordspace did not start")


subprocess.run([opt.godot, "--headless", "--path", os.path.join(ROOT, "game"), "--import"],
               env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=180)
log_path = os.path.join(tmp, "godot.log")
log = open(log_path, "w")
app = start("--no-lobby", "--fresh")
try:
    # ---- dropped before it goes to Claude
    for text in ["Put a red cube there, cancel.", "Make the sofa blue. No, wait. Cancel that.", "Build a castle, never mind.",
                 "add a lamp here cancel please", "Put a table there. Nevermind."]:
        r = say(text)
        check(r["turns_pending"] == 0 and r["status"] == f'Dropped: "{text}"', f"dropped: {text}", r)
    r = say("Cancel.")
    check(r["turns_pending"] == 0 and "Nothing to cancel" in r["status"], "a plain cancel with nothing waiting", r)
    check(sent() == [], "none of it reached Claude", sent())

    # ---- "cancel" as part of the request goes through (the first is sent, the rest wait for Claude to finish)
    real = ["Add a button that says cancel", "Make two buttons, OK and Cancel.", "Cancel the timer on the oven", "Make a sign with the word cancel",
            "I never mind a big window", "Don't cancel"]
    for text in real:
        r = say(text)
    check(sent() == [real[0]], "a cancel button is a normal request", sent())
    check(r["queued"] == real[1:], "requests with the word in them are kept", r)

    # ---- while Claude is busy: a plain cancel takes back the last waiting request
    r = say("Cancel that.")
    check(r["queued"] == real[1:-1] and real[-1] in r["status"], "cancel drops the last waiting request", r)
    r = say("Put a chair there, cancel")
    check(r["queued"] == real[1:-1], "a request ending in cancel does not take a waiting one with it", r)
    for _ in real[1:-1]:
        r = say("Never mind.")
    check(r["queued"] == [], "all waiting requests can be taken back", r)
    r = say("cancel")
    check(r["turns_pending"] == 1 and "already on it" in r["status"], "too late for what Claude is working on: it says so", r)
    check(sent() == [real[0]], "Claude still got only the one request", sent())
    os.killpg(app.pid, 9)
    app.wait()

    # ---- in the lobby
    app = start()
    r = say("new world called castle, cancel")
    s = tool("test_lobby", action="state")
    check(s["active"] and "Dropped" in r["status"], "in the lobby a request ending in cancel does nothing", [r, s])
    say("settings")
    say("cancel")
    s = tool("test_lobby", action="state")
    check(s["page"] == "menu", "a plain cancel still goes back a page in the lobby", s)
finally:
    if app.poll() is None:
        os.killpg(app.pid, 9)
    log.close()
    if failures:
        print(open(log_path).read()[-3000:])
    shutil.rmtree(tmp, ignore_errors=True)

print(f"\n{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
sys.exit(1 if failures else 0)
