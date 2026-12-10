#!/usr/bin/env python3
"""Cuts a recorded demo (tools/record_demo.sh) into a short showcase video.

Usage: tools/edit_demo.py demo/showcase.txt out_dir

Reads out_dir/run.avi and out_dir/run.log. Plays the parts where you talk and
where Claude answers at normal speed, fast-forwards the parts where Claude is
working, lays the spoken clips over the audio, and burns in captions. Writes
out_dir/showcase.mp4 and a looping preview at double speed, out_dir/showcase-preview.webp.
"""
import os
import re
import subprocess
import sys

FPS = 30
WORK_SECONDS = 2.0  # a Claude turn is fast-forwarded to about this long
LEAD = 0.4  # seconds kept before each spoken clip


def run(cmd):
    print("+", " ".join(cmd[:6]), "...", file=sys.stderr)
    subprocess.run(cmd, check=True)


def parse_script(path):
    """The demo script's say lines, in order, with the text the clip says."""
    says = []
    base = os.path.dirname(path)
    for line in open(path):
        line = line.split("#")[0].strip()
        if line.startswith("say "):
            says.append(os.path.join(base, line.split()[1]))
    return says


def parse_log(path):
    events = []
    for line in open(path, errors="replace"):
        m = re.match(r"\[demo t=([0-9.]+)\] (\w+):? ?(.*)", line.rstrip("\n"))
        if m:
            events.append((float(m.group(1)), m.group(2), m.group(3)))
    return events


def turns(events):
    """One entry per spoken step: when it started, was heard, Claude's replies, done."""
    out = []
    cur = None
    for t, kind, rest in events:
        if kind == "say":
            cur = {"say": t, "clip": rest, "heard": None, "text": "", "replies": [], "tools": [], "done": None, "clicks": []}
            out.append(cur)
        elif cur is None:
            continue
        elif kind == "heard" and cur["heard"] is None:
            cur["heard"], cur["text"] = t, rest
        elif kind == "reply":
            cur["replies"].append((t, rest))
        elif kind == "tool":
            cur["tools"].append((t, rest))
        elif kind == "turn" and cur["done"] is None:
            cur["done"] = t
        elif kind == "click":
            cur["clicks"].append(t)
    end = next((t for t, k, _ in events if k == "quit"), events[-1][0])
    return out, end


def ass_time(s):
    s = max(0.0, s)
    h, rem = divmod(s, 3600)
    m, sec = divmod(rem, 60)
    return f"{int(h)}:{int(m):02d}:{sec:05.2f}"


def ass_escape(text):
    return text.replace("{", "(").replace("}", ")").replace("\n", " ")


def main():
    script, out_dir = sys.argv[1], sys.argv[2]
    clips = parse_script(script)
    events = parse_log(os.path.join(out_dir, "run.log"))
    steps, end = turns(events)

    # When each spoken reply ends: the first stretch of silence in the app's audio.
    src = os.path.join(out_dir, "run.avi")
    det = subprocess.run(["ffmpeg", "-hide_banner", "-i", src, "-vn", "-af", "silencedetect=n=-45dB:d=0.5", "-f", "null", "-"],
                         capture_output=True, text=True).stderr
    silences = [float(x) for x in re.findall(r"silence_start: ([0-9.]+)", det)]

    def speech_end(t):
        return next((s for s in silences if s > t + 0.8), t + 3.0)

    # Segments of the source: (start, end, speed). Talking, the result and the
    # spoken reply play at normal speed; Claude working and idle gaps are fast-forwarded.
    segs = []

    def add(a, b, sp):
        if b - a > 0.05:
            segs.append((a, b, sp))

    cursor = max(0.0, steps[0]["say"] - LEAD - 2.4)
    for i, st in enumerate(steps):
        if st["heard"] is None:
            continue
        start = st["say"] - LEAD
        if start > cursor:
            # idle gap: a blink (the first one holds the title card)
            add(cursor, start, 1.0 if not segs else max(1.0, (start - cursor) / 0.3))
            cursor = start
        work_from = st["heard"] + 0.4
        last_reply = st["replies"][-1][0] if st["replies"] else (st["done"] or work_from)
        work_to = max(work_from, last_reply - 0.1)
        add(cursor, work_from, 1.0)
        add(work_from, work_to, max(1.0, (work_to - work_from) / WORK_SECONDS))
        shown_until = speech_end(last_reply) + (2.5 if i == len(steps) - 1 else 0.6)
        if st["clicks"]:
            shown_until = max(shown_until, st["clicks"][-1] + 2.2)
            # the wait before the first click is idle time too
            pre = st["clicks"][0] - 1.2
            first_end = speech_end(last_reply) + 0.4
            if pre > first_end:
                add(work_to, first_end, 1.0)
                add(first_end, pre, max(1.0, (pre - first_end) / 0.3))
                work_to = pre
        for c0, c1 in zip(st["clicks"], st["clicks"][1:]):
            # between two clicks, skip the wait once the first one has played out
            a, b = c0 + 2.0, c1 - 1.0
            if b > a and a > work_to:
                add(work_to, a, 1.0)
                add(a, b, max(1.0, (b - a) / 0.3))
                work_to = b
        add(work_to, shown_until, 1.0)
        st["reply_shown"] = (last_reply, shown_until)
        cursor = shown_until
    end = cursor
    for a, b, sp in segs:
        print(f"  {a:7.2f}-{b:7.2f} x{sp:5.2f} -> {(b - a) / sp:5.2f} s", file=sys.stderr)

    def out_time(src):
        acc = 0.0
        for a, b, sp in segs:
            if src <= a:
                return acc
            if src < b:
                return acc + (src - a) / sp
            acc += (b - a) / sp
        return acc

    total = out_time(end)

    # Captions.
    ass = [
        "[Script Info]", "ScriptType: v4.00+", "PlayResX: 1920", "PlayResY: 1080", "",
        "[V4+ Styles]",
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding",
        "Style: You,Noto Sans,46,&H00FFFFFF,&H00FFFFFF,&H00000000,&HA0000000,1,0,0,0,100,100,0,0,3,14,0,2,80,80,70,1",
        "Style: Badge,Noto Sans,34,&H00FFE6C8,&H00FFFFFF,&H00000000,&HA0301A10,1,0,0,0,100,100,0,0,3,12,0,9,40,40,40,1",
        "Style: Claude,Noto Sans,40,&H00FFFFFF,&H00FFFFFF,&H00000000,&HA0000000,0,0,0,0,100,100,0,0,3,14,0,2,160,160,70,1",
        "Style: Act,Noto Sans,40,&H00B4F0FF,&H00FFFFFF,&H00000000,&HA0000000,0,1,0,0,100,100,0,0,3,12,0,8,80,80,820,1",
        "Style: Title,Noto Sans,84,&H00FFFFFF,&H00FFFFFF,&H00000000,&H90000000,1,0,0,0,100,100,0,0,3,24,0,5,80,80,80,1",
        "Style: Sub,Noto Sans,44,&H00FFFFFF,&H00FFFFFF,&H00000000,&H90000000,0,0,0,0,100,100,0,0,3,16,0,5,80,80,80,1",
        "",
        "[Events]",
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text",
    ]

    def ev(a, b, style, text, layer=0, margin_v=0):
        ass.append(f"Dialogue: {layer},{ass_time(a)},{ass_time(b)},{style},,0,0,{margin_v},,{text}")

    ev(0.0, 2.6, "Title", "{\\fad(0,400)}Wordspace", margin_v=0)
    ev(0.0, 2.6, "Sub", "{\\fad(0,400)\\pos(960,640)}Build a VR world by talking to Claude Code")
    voice_inputs = []
    for i, st in enumerate(steps):
        clip_start = out_time(st["say"] + 0.23)
        voice_inputs.append((clips[i] if i < len(clips) else None, clip_start))
        if st["heard"] is None:
            continue
        said_until = out_time(st["replies"][-1][0] if st["replies"] else st["heard"] + 1) - 0.05
        if st["replies"]:
            a, b = st["reply_shown"]
            reply = ass_escape(st["replies"][-1][1])
            ev(out_time(a), out_time(b), "Claude", "{\\fad(150,200)}{\\c&H00FFC890&}Claude:{\\c&H00FFFFFF&}  " + reply)
        ev(clip_start + 0.4, said_until, "You", "{\\fad(150,200)}{\\c&H00A0E0FF&}You:{\\c&H00FFFFFF&}  “" + ass_escape(st["text"]) + "”")
        work_from, work_to = out_time(st["heard"] + 0.4), out_time((st["replies"][-1][0] if st["replies"] else st["heard"]) - 0.1)
        if work_to - work_from > 0.8:
            sp = max(1.0, (st["replies"][-1][0] - st["heard"] - 0.5) / WORK_SECONDS) if st["replies"] else 1
            ev(work_from, work_to, "Badge", f"Claude is working  ⏩ {sp:.0f}×")
        for c in st["clicks"]:
            c = out_time(c)
            ev(c - 0.6, c + 1.6, "Act", "{\\fad(150,200)}(clicks the power button)")
    ev(total - 3.2, total, "Title", "{\\fad(400,0)\\pos(960,85)}Wordspace")
    ev(total - 3.2, total, "Sub", "{\\fad(400,0)\\pos(960,195)}github.com/TSKsmiley/wordspace")
    ass_path = os.path.join(out_dir, "captions.ass")
    open(ass_path, "w").write("\n".join(ass) + "\n")

    # Video and app audio, cut and fast-forwarded.
    src = os.path.join(out_dir, "run.avi")
    fc = []
    for i, (a, b, sp) in enumerate(segs):
        fc.append(f"[0:v]trim=start={a:.3f}:end={b:.3f},setpts=(PTS-STARTPTS)/{sp:.4f},fps={FPS}[v{i}]")
        if sp == 1.0:
            fc.append(f"[0:a]atrim=start={a:.3f}:end={b:.3f},asetpts=PTS-STARTPTS[a{i}]")
        else:
            fc.append(f"aevalsrc=0:c=stereo:s=48000:d={(b - a) / sp:.3f}[a{i}]")
    n = len(segs)
    fc.append("".join(f"[v{i}][a{i}]" for i in range(n)) + f"concat=n={n}:v=1:a=1[vc][ac]")
    inputs = ["-i", src]
    mix = ["[ac]"]
    k = 1
    for clip, start in voice_inputs:
        if not clip:
            continue
        inputs += ["-i", clip]
        ms = int(start * 1000)
        fc.append(f"[{k}:a]aresample=48000,aformat=channel_layouts=stereo,adelay={ms}|{ms},volume=1.6[c{k}]")
        mix.append(f"[c{k}]")
        k += 1
    fc.append("".join(mix) + f"amix=inputs={len(mix)}:normalize=0:duration=first,alimiter=limit=0.95[aout]")
    ass_arg = ass_path.replace(":", "\\:")
    fc.append(f"[vc]scale=1920:1080,ass='{ass_arg}'[vout]")
    mp4 = os.path.join(out_dir, "showcase.mp4")
    run(["ffmpeg", "-loglevel", "error", "-y", *inputs, "-filter_complex", ";".join(fc), "-map", "[vout]", "-map", "[aout]",
         "-c:v", "libx264", "-preset", "slow", "-crf", "23", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "128k",
         "-movflags", "+faststart", mp4])
    # A looping preview at double speed, for the README.
    webp = os.path.join(out_dir, "showcase-preview.webp")
    run(["ffmpeg", "-loglevel", "error", "-y", "-i", mp4, "-vf", "setpts=PTS/2,fps=12,scale=800:-2:flags=lanczos", "-an",
         "-c:v", "libwebp_anim", "-loop", "0", "-quality", "60", "-compression_level", "6", webp])
    print(f"{total:.1f} s; wrote {mp4} and {webp}")


if __name__ == "__main__":
    main()
