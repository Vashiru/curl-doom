#!/usr/bin/env python3
"""Read-only status of a curl machine run (used by ./curlmachine status and
the web server). Reads the driver's status file, the run manifest, the
simulator's expected frames and the checkpoint list; writes nothing.

    status.py ROOT RUNDIR [--json]
"""
import json
import os
import sys
import time


def read(path, default=None):
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return default


def load_run(rundir):
    man = json.loads(read(os.path.join(rundir, "manifest.json"), "{}") or "{}")
    exp = json.loads(read(os.path.join(rundir, "expected.json"), "{}") or "{}")
    return man, exp


def checkpoints(rundir):
    d = os.path.join(rundir, "checkpoints")
    out = []
    try:
        for n in sorted(os.listdir(d)):
            if n.endswith(".json"):
                info = json.loads(read(os.path.join(d, n), "{}") or "{}")
                out.append(info)
    except OSError:
        pass
    return out


def status(root, rundir, now=None):
    now = now or time.time()
    man, exp = load_run(rundir)
    st = {"now": now, "manifest": man, "root": root}
    drv = (read(os.path.join(root, "status/driver"), "") or "").split()
    steps = int(drv[0]) if drv else 0
    st["driver"] = {
        "steps": steps,
        "updated": int(drv[1]) if len(drv) > 1 else None,
        "started": int(drv[2]) if len(drv) > 2 else None,
        "start_steps": int(drv[3]) if len(drv) > 3 else 0,
        "state": drv[4] if len(drv) > 4 else ("idle" if not drv else "?"),
    }
    fault = read(os.path.join(root, "status/fault"))
    st["fault"] = fault.strip() if fault else None
    st["paused_by_operator"] = os.path.exists(os.path.join(root, "control/pause"))
    st["halted"] = os.path.exists(os.path.join(root, "ctl/halted"))
    d = st["driver"]
    if d["started"] and d["updated"] and d["updated"] > d["started"]:
        d["rate"] = (d["steps"] - d["start_steps"]) / (d["updated"] - d["started"])
    else:
        d["rate"] = None
    d["uptime"] = (now - d["started"]) if d["started"] and d["state"] in ("running", "paused") else None

    # which frame is curl working on? expected.json lists the simulator's
    # step count for every frame after the handoff
    frames = exp.get("frames", [])
    hstep = exp.get("handoff_step", 0)
    cur = None
    for fr in frames:
        if fr["source"] != "expected":
            continue
        rel_end = fr["end"] - hstep
        if steps < rel_end:
            done = steps - (rel_end - fr["steps"])
            cur = {"frame": fr["n"], "steps_done": done, "steps_total": fr["steps"],
                   "fraction": done / fr["steps"], "steps_left": rel_end - steps}
            if d["rate"]:
                cur["eta_seconds"] = (rel_end - steps) / d["rate"]
            break
    st["current"] = cur
    present = set()
    try:
        for n in os.listdir(os.path.join(root, "frames")):
            if n.endswith(".hex"):
                present.add(n[:-4])
    except OSError:
        pass
    st["frames_present"] = sorted(present)
    cks = checkpoints(rundir)
    st["last_checkpoint"] = cks[-1] if cks else None
    return st


def fmt_dur(s):
    if s is None:
        return "-"
    s = int(s)
    d, s = divmod(s, 86400)
    h, s = divmod(s, 3600)
    m, s = divmod(s, 60)
    return (f"{d}d{h:02d}h" if d else f"{h}h{m:02d}m" if h else f"{m}m{s:02d}s")


def line(st):
    d = st["driver"]
    parts = [f"curl machine: {st['fault'] and 'FAULT' or ('halted' if st['halted'] else d['state'])}"]
    if st["paused_by_operator"]:
        parts.append("(pause requested)")
    c = st["current"]
    if c:
        parts.append(f"frame {c['frame']} {100 * c['fraction']:.1f}%")
    parts.append(f"{d['steps']:,} steps since handoff")
    if d["rate"]:
        parts.append(f"{d['rate']:.1f} steps/s")
    if c and c.get("eta_seconds") is not None:
        parts.append(f"frame ETA {fmt_dur(c['eta_seconds'])}")
    parts.append(f"up {fmt_dur(d['uptime'])}")
    lc = st["last_checkpoint"]
    parts.append(f"checkpoint {fmt_dur(st['now'] - lc['time']) + ' ago' if lc else 'none'}")
    if st["fault"]:
        parts.append(f"[{st['fault']}]")
    return " | ".join(parts)


if __name__ == "__main__":
    s = status(sys.argv[1], sys.argv[2])
    print(json.dumps(s, indent=1) if "--json" in sys.argv else line(s))
