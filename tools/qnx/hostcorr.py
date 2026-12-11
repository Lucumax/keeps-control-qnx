"""Do the guest's missed and late releases line up with host gaps?  (Q4 item A.)  Runs anywhere; standard library only.
    python3 -I tools/qnx/hostcorr.py RING HOSTMON_LOG CALIB [--window-ms 10] [--json OUT]
RING: the trial's evidence ring.  HOSTMON_LOG: tools/qnx/hostmon.c output.  CALIB: tools/qnx/calib.py output taken before AND
after the trial (it maps guest cycles to the host's CLOCK_MONOTONIC with the smallest-window sample; the window is the error bar).

For every guest event (a MISSED release, a commit later than half a period) the guest time interval is converted to the host axis
and compared with the host gaps (hostmon wake-ups later than its threshold).  hostmon lines "vwait", "vrun" and "vstall" (the QEMU vCPU thread waited to run, or made no progress for a continuous stretch) count as host gaps too. A guest event "has a host gap" when a host gap
overlaps its interval widened by the window and the calibration error.  Output is counts and the list of unexplained events.
It is a diagnostic: it can show that a host pause happened, never that none did (hostmon runs in the same WSL VM but is a
different thread).  Numbers are measured data under the licence: keep the output under private/.  Proposed void rule: see
the design notes (not part of this repo)."""
import argparse
import importlib.util
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("kc_check", os.path.join(HERE, "..", "..", "host", "check.py"))
chk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(chk)


def read_calib_samples(path):
    """Every sample of a calibration file: (raw_before_ns, raw_after_ns, guest_cycles, cps).  Columns beyond the fifth are ignored here."""
    out = []
    for ln in open(path):
        p = ln.split()
        if len(p) < 5:
            continue
        _, a, b, g, cps = (int(x) for x in p[:5])
        out.append((a, b, g, cps))
    if not out:
        raise ValueError("no usable calibration sample in %s" % path)
    return out


def read_calib(path):
    """Q7 item 8a: the samples taken BEFORE and AFTER the trial (one file, appended: the two sets are split at the largest gap in time)
    give a LINEAR map from guest cycles to the host's CLOCK_MONOTONIC_RAW, with its uncertainty.  Returns a dict: `host_ns(cycles)`,
    `rate` (guest cycles per RAW second, fitted), `err_ns` (the uncertainty of the map at the ends of the span, which is the width of
    the two best windows plus the rate error over the span) and `rate_err` (relative uncertainty of the rate; 0 with one set only)."""
    smp = sorted(read_calib_samples(path))
    split = 0
    if len(smp) > 1:
        gaps = [(smp[i + 1][0] - smp[i][1], i + 1) for i in range(len(smp) - 1)]
        gmax, at = max(gaps)
        if gmax > 2_000_000_000:                           # two sets: more than 2 s without a sample between them
            split = at
    first, second = (smp[:split], smp[split:]) if split else (smp, [])
    best = lambda ss: min(ss, key=lambda s: s[1] - s[0])
    a1, b1, g1, cps = best(first)
    m1 = (a1 + b1) / 2.0
    if not second:
        return {"host_ns": lambda c: m1 + (c - g1) * 1e9 / cps, "rate": float(cps), "err_ns": float(b1 - a1), "rate_err": 0.0, "sets": 1, "cps": cps}
    a2, b2, g2, _ = best(second)
    m2 = (a2 + b2) / 2.0
    rate = (g2 - g1) / ((m2 - m1) / 1e9)                    # fitted counter rate against RAW
    w = float((b1 - a1) + (b2 - a2))
    rate_err = w / (m2 - m1)                                # the windows bound the rate: (w1 + w2) / span, relative
    return {"host_ns": lambda c: m1 + (c - g1) * 1e9 / rate, "rate": rate, "err_ns": max(float(b1 - a1), float(b2 - a2)),
            "rate_err": rate_err, "sets": 2, "cps": cps}


def read_hostmon(path):
    gaps, start, end = [], None, None
    for ln in open(path):
        p = ln.split()
        if not p:
            continue
        if p[0] == "start":
            start = int(p[1])
        elif p[0] == "gap":
            gaps.append((int(p[1]), int(p[2]) * 1000))     # (deadline ns, lateness ns)
        elif p[0] == "vflt":                                 # a burst of page faults of the vCPU thread, seen when the sample after it ran: look 100 ms back
            gaps.append((int(p[1]) - 100_000_000, 100_000_000))
        elif p[0] in ("vwait", "vrun"):                      # the QEMU vCPU thread's own scheduler view: the stall ended at p[1]
            gaps.append((int(p[1]) - int(p[2]) * 1000, int(p[2]) * 1000))
        elif p[0] == "vstall":                               # Q5 item A: continuous lack of progress of the vCPU thread: it began at p[1] and lasted p[2] us
            gaps.append((int(p[1]), int(p[2]) * 1000))
        elif p[0] == "end":
            end = (int(p[1]), int(p[2]), int(p[3]))
    return start, end, gaps


def analyse(ring, hostlog, calib, window_ms=10.0):
    h, commits, missed, events, srcs = chk.load_ring(ring)
    cps, t0, P = h["cps"], h["t0"], h["period"]
    cal = read_calib(calib)
    err_ns = cal["err_ns"]                             # the guest reading lies somewhere in its window
    host_ns = cal["host_ns"]                           # guest cycles -> host CLOCK_MONOTONIC_RAW ns, fitted over the samples before AND after the trial

    start, end, gaps = read_hostmon(hostlog)
    t_lo, t_hi = host_ns(t0), host_ns(t0 + h["total"] * P)
    ev = []
    for m in missed:
        rel = t0 + m["id"] * P
        ev.append(("missed", m["id"], rel, rel + P))
    for c in commits:
        rel = t0 + c["id"] * P
        if c["stamp"] - rel > P // 2:
            ev.append(("late", c["id"], rel, c["stamp"]))
    pad = window_ms * 1e6 + err_ns
    out, unexplained = [], []
    for kind, i, lo, hi in ev:
        h0, h1 = host_ns(lo) - pad, host_ns(hi) + pad
        hit = [gp for gp in gaps if gp[0] <= h1 and gp[0] + gp[1] >= h0]
        out.append({"kind": kind, "id": i, "host_gap": bool(hit), "max_host_gap_ms": max([x[1] for x in hit], default=0) / 1e6})
        if not hit:
            unexplained.append((kind, i))
    in_trial = [gp for gp in gaps if t_lo - pad <= gp[0] <= t_hi + pad]
    big = [gp for gp in in_trial if gp[1] >= P / cps * 1e9 / 2]
    res = {"guest_events": len(ev), "with_host_gap": sum(1 for o in out if o["host_gap"]), "without_host_gap": len(unexplained),
           "host_gaps_in_trial": len(in_trial), "host_gaps_at_least_half_period": len(big),
           "host_gaps_at_least_half_period_without_guest_event": 0, "calibration_error_ms": err_ns / 1e6, "calibration_sets": cal["sets"], "fitted_rate_cps": cal["rate"], "rate_uncertainty": cal["rate_err"],
           "window_ms": window_ms, "events": out, "unexplained": unexplained,
           "hostmon_covers_trial": bool(start is not None and end is not None and start <= t_lo and end[0] >= t_hi)}
    for gp in big:
        if not any(host_ns(lo) - pad <= gp[0] + gp[1] and gp[0] <= host_ns(hi) + pad for _, _, lo, hi in ev):
            res["host_gaps_at_least_half_period_without_guest_event"] += 1
    return res


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("ring")
    ap.add_argument("hostlog")
    ap.add_argument("calib")
    ap.add_argument("--window-ms", type=float, default=10.0)
    ap.add_argument("--json")
    a = ap.parse_args(argv)
    r = analyse(a.ring, a.hostlog, a.calib, a.window_ms)
    print("guest events (missed or late releases): %d; with a host gap: %d; without: %d" % (r["guest_events"], r["with_host_gap"], r["without_host_gap"]))
    print("host gaps in the trial: %d (of at least half a period: %d, of which without a guest event: %d); calibration error %.2f ms (%d sample set(s), fitted rate %.0f cycles/s, rate uncertainty %.4f%%); hostmon covers the trial: %s"
          % (r["host_gaps_in_trial"], r["host_gaps_at_least_half_period"], r["host_gaps_at_least_half_period_without_guest_event"], r["calibration_error_ms"], r["calibration_sets"], r["fitted_rate_cps"], r["rate_uncertainty"] * 100.0, r["hostmon_covers_trial"]))
    if r["unexplained"]:
        print("guest events with no host gap: %s" % ", ".join("%s %d" % u for u in r["unexplained"][:20]))
    if a.json:
        json.dump(r, open(a.json, "w"), indent=1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
