#!/usr/bin/env python3
"""Summarizes Wordspace session logs (src/devlog.h): what happened, in order, plus perf and errors.

    python3 -I tools/devlog_summary.py SESSION.jsonl [...] [--timeline-limit N] [--no-timeline]

Each file is one run of the app. Lines are JSON objects with "t" (seconds since start) and "type".
"""
import json
import statistics
import sys
from collections import Counter


def load(path):
    lines = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            raw = raw.strip()
            if not raw:
                continue
            try:
                lines.append(json.loads(raw))
            except json.JSONDecodeError:
                lines.append({"type": "unparsable", "text": raw[:200]})
    return lines


def ts(t):
    t = float(t or 0)
    return f"{int(t // 60):02d}:{t % 60:04.1f}"


def short(v, n=160):
    s = v if isinstance(v, str) else json.dumps(v, ensure_ascii=False)
    s = s.replace("\n", " ")
    return s if len(s) <= n else s[: n - 1] + "…"


def pct(values, q):
    if not values:
        return None
    s = sorted(values)
    return s[min(len(s) - 1, int(q * len(s)))]


QUIET = {"print", "perf", "heard_live", "button", "session_start", "session_end", "stderr"}


def timeline_line(e):
    k = e.get("type")
    if k in ("heard",):
        words = [w.get("word") + ("→" + w["object"] if w.get("object") else "") for w in e.get("pointing_words", [])]
        extra = f" pointing: {', '.join(words)}" if words else ""
        return f'🎤 heard "{e.get("text", "")}" (whisper {e.get("whisper_s")} s){extra}'
    if k == "speech":
        return f'🗣  request "{e.get("text", "")}"'
    if k == "talk_begin":
        return "push-to-talk down"
    if k == "talk_end":
        return f"push-to-talk up ({e.get('held_s')} s)"
    if k == "talk_too_short":
        return "too short to transcribe"
    if k == "claude_request":
        return f"→ Claude{' (queued while busy)' if e.get('queued_while_busy') else ''}: \"{e.get('spoken', '')}\""
    if k == "claude_tool_call":
        return f"  Claude calls {e.get('name', '').replace('mcp__wordspace__', '')} {short(e.get('input'), 120)} (at {e.get('turn_s')} s)"
    if k == "tool":
        err = " ERROR " + short(e.get("result"), 200) if e.get("is_error") else ""
        return f"  tool {e.get('name')} ran in {e.get('ms')} ms{err}"
    if k == "claude_reply":
        return f"💬 Claude: {short(e.get('text'), 300)}"
    if k == "claude_turn_done":
        return f"✓ turn done in {e.get('duration_ms', 0) / 1000:.1f} s ({e.get('tool_calls')} tool calls)"
    if k == "claude_turn_error":
        return f"✗ turn FAILED: {short(e.get('result'), 300)}"
    if k in ("error", "warning"):
        rep = f" (x{e['repeat']})" if e.get("repeat") else ""
        return f"{'⚠' if k == 'warning' else '‼'} {e.get('kind')}: {short(e.get('message'), 240)} @ {e.get('where')}{rep}"
    if k == "hitch":
        f = e.get("frame", {})
        return f"🐢 hitch {f.get('frame_ms')} ms: {', '.join(e.get('causes', []))}"
    if k == "xr":
        return f"XR {e.get('event')}" + (f" {e.get('hz')} Hz" if e.get("hz") else "")
    if k == "crash":
        return f"💥 CRASH signal {e.get('signal')} {e.get('name')}"
    if k == "unclean_exit":
        return f"previous run {e.get('file')} ended uncleanly"
    if k == "claude_init":
        return f"Claude Code {e.get('claude_code_version')} model {e.get('model')}, MCP {short(e.get('mcp_servers'), 100)}"
    data = {x: y for x, y in e.items() if x not in ("t", "type")}
    return f"{k} {short(data, 200)}"


def summarize(path, timeline_limit, show_timeline):
    lines = load(path)
    out = []
    p = out.append
    start = next((e for e in lines if e.get("type") == "session_start"), {})
    end = next((e for e in reversed(lines) if e.get("type") == "session_end"), None)
    crash = any(e.get("type") == "crash" for e in lines)
    last_t = max((float(e.get("t", 0) or 0) for e in lines), default=0)
    p(f"=== {path}")
    dev = start.get("device", {})
    p(f"Wordspace {start.get('version', '?')} on {dev.get('host', '?')} ({dev.get('machine', '?')}, {dev.get('os', '?')}), "
      f"started {start.get('local_time', '?')}, args {' '.join(start.get('args', []))}")
    how = "CRASHED" if crash else (f"ended cleanly ({end.get('why')})" if end else "did NOT end cleanly (killed, hung or still running)")
    p(f"Ran {ts(last_t)} (mm:ss), {how}. Development mode: {'on' if start.get('dev_mode') else 'off (errors only)'}")

    kinds = Counter(e.get("type") for e in lines)
    errs = [e for e in lines if e.get("type") in ("error", "warning", "claude_turn_error", "crash", "claude_stderr")]
    if errs:
        p(f"\nProblems: {kinds['error']} errors, {kinds['warning']} warnings, {kinds['claude_turn_error']} failed turns, "
          f"{kinds['claude_stderr']} Claude stderr lines{', CRASH' if crash else ''}")
        seen = Counter()
        for e in errs:
            key = (e.get("type"), e.get("message") or e.get("text") or e.get("result"))
            seen[key] += max(1, e.get("repeat", 1)) if e.get("repeat") else 1
        for (k, msg), n in seen.most_common(12):
            p(f"  {n:>4}x {k}: {short(msg, 200)}")
        crash_out = [e.get("text", "") for e in lines if e.get("type") == "crash_output"]
        if crash_out:
            p("  crash output:")
            for c in crash_out[:40]:
                p(f"    {short(c, 220)}")

    perf = [e for e in lines if e.get("type") == "perf"]
    if perf:
        live = [e for e in perf if e.get("xr") in ("focussed", "flat")]
        if not live:
            p(f"\nPerf: {len(perf)} samples, none with the headset in use (XR {dict(Counter(e.get('xr') for e in perf))}): "
              "standby runs at about 1 fps, so these numbers say nothing about real performance")
            live = perf
        fps = [e.get("fps", 0) for e in live]
        p95 = [e.get("p95_ms", 0) for e in live]
        p(f"\nPerf ({len(perf)} samples of 5 s, {len([e for e in perf if e.get('xr') in ('focussed', 'flat')])} with the headset in use): fps median {statistics.median(fps):.0f}, "
          f"worst {min(fps):.0f}; frame p95 median {statistics.median(p95):.1f} ms, worst {max(p95):.1f} ms; "
          f"target {live[-1].get('target_fps')} fps")
        def stat(key, unit="", fn=None):
            vals = [fn(e) if fn else e.get(key) for e in live]
            vals = [v for v in vals if isinstance(v, (int, float))]
            if vals:
                return f"{key} avg {statistics.mean(vals):.1f}{unit} max {max(vals):.1f}{unit}"
            return None
        parts = [stat("gpu_busy_percent", "%"), stat("gpu_mhz", " MHz"), stat("cpu_percent", "%"), stat("temp_max_c", " C"),
                 stat("triangles"), stat("draw_calls"), stat("rss_mb", " MB")]
        p("  " + "; ".join(x for x in parts if x))
        cpu = [e.get("cpu_ms_avg", {}) for e in live]
        if cpu:
            avg = {k: statistics.mean(c.get(k, 0) for c in cpu) for k in cpu[0]}
            p("  CPU ms/frame: " + ", ".join(f"{k} {v:.2f}" for k, v in avg.items()))
        modes = Counter(e.get("foveation") for e in live)
        p(f"  foveation {dict(modes)}, quality {dict(Counter(e.get('quality') for e in live))}, xr states {dict(Counter(e.get('xr') for e in perf))}")
        worst = sorted(live, key=lambda e: e.get("fps", 0))[:3]
        for w in worst:
            p(f"  slow at {ts(w.get('t'))}: {w.get('fps')} fps, p95 {w.get('p95_ms')} ms, {w.get('hitches')} hitches, "
              f"gpu {w.get('gpu_busy_percent', '?')}%, top behaviors {short(w.get('top_behaviors', []), 120)}")
    hitches = [e for e in lines if e.get("type") == "hitch"]
    if hitches:
        causes = Counter(c for h in hitches for c in h.get("causes", []))
        p(f"  {len(hitches)} big hitches (>3x frame budget), causes: {dict(causes)}")

    turns = [e for e in lines if e.get("type") in ("claude_turn_done", "claude_turn_error")]
    if turns:
        d = [e.get("duration_ms", 0) / 1000 for e in turns]
        tools = Counter(e.get("name") for e in lines if e.get("type") == "tool")
        slow_tools = sorted((e for e in lines if e.get("type") == "tool"), key=lambda e: -float(e.get("ms", 0)))[:3]
        p(f"\nClaude: {len(turns)} turns, median {statistics.median(d):.1f} s, slowest {max(d):.1f} s; tools used {dict(tools.most_common(10))}")
        for s in slow_tools:
            p(f"  slowest tool: {s.get('name')} {s.get('ms')} ms at {ts(s.get('t'))}")
    heard = [e for e in lines if e.get("type") == "heard"]
    if heard:
        w = [e.get("whisper_s", 0) for e in heard]
        p(f"Voice: {len(heard)} transcripts, whisper median {statistics.median(w):.2f} s, max {max(w):.2f} s")

    if show_timeline:
        tl = [e for e in lines if e.get("type") not in QUIET]
        p(f"\nTimeline ({len(tl)} events{', last ' + str(timeline_limit) if len(tl) > timeline_limit else ''}):")
        for e in tl[-timeline_limit:]:
            p(f"  {ts(e.get('t'))} {timeline_line(e)}")
    return "\n".join(out)


def main(argv):
    files, limit, show = [], 400, True
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--timeline-limit":
            limit = int(argv[i + 1])
            i += 1
        elif a == "--no-timeline":
            show = False
        else:
            files.append(a)
        i += 1
    if not files:
        print(__doc__)
        return 2
    print("\n\n".join(summarize(f, limit, show) for f in files))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
