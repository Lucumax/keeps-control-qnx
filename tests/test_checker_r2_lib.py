"""Fixtures shared with test_checker_q6.py: the checker module, fake() and matrix_results() (the R2 test file runs its own checks on import, so the helper code lives here)."""
import importlib.util, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

spec = importlib.util.spec_from_file_location("kc_check_lib", CHECK)
ck = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ck)

# ---------------------------------------------------------------- item 4: the scored matrix
PHASE_ROT = ["approach", "descent", "lift", "carry"]


def fake(build, cell, i, seed="same", plan=7, dur=60.0, synthetic=False, result="PASS", restart=160.0, ver=2, void=False,
         manifest=True, scored="1", repeat=False, mplan="builtin", phase="auto", offset="auto", flood_ok=True, period=10.0, target=True,
         exposure=True):
    """One row as analyse() would give it.  Q5 item 2: a scored row carries a VERIFIED manifest (manifest_verified, with the manifest's own
    fields); the default is the spec's schedule (kill: 5 per phase, hang: phases in rotation, flood starts in the 2 to 8 s window)."""
    sc = ck.SCHEDULE
    s = (sc.SEED0[cell] + 1 + i) if seed == "same" else seed
    ph = (PHASE_ROT[i % 4] if cell in ("kill", "hang") else ("approach" if cell == "flood" else None)) if phase == "auto" else phase
    off = (str(sc.offset_ms(cell, s)) if offset == "auto" and cell != "control" and s is not None else ("300" if offset == "auto" else offset))       # the schedule's own offset for the seed
    mf = {"run_id": "x", "build": build, "period_ms": "%g" % period, "duration_s": "60", "seed": str(s), "plan": mplan,
          "fault": {"control": "none"}.get(cell, cell), "phase": ph, "offset_ms": off if ph else None, "scored": scored}
    return {"build": build, "cell": cell, "run_id": "%s-%s-%03d" % (build[:2], cell, i), "sha256": "%s%s%03d" % (build, cell, i),
            "result": "VOID" if void else result, "void": void, "duration_s": dur, "synthetic": synthetic,
            "trial": None if s is None else {"seed": s, "plan": plan}, "ring_version": ver,
            "manifest": mf if manifest else None, "manifest_verified": bool(manifest), "repeat_flag": repeat,
            "flood_start_in_window": flood_ok if cell == "flood" else None, "flood_exposure_met": exposure if cell == "flood" else None,
            "period_ms": period, "target_ring": target, "cell_": cell, "clock": {"mode": "on", "bound": True, "verdict": "ok", "rate_dev": 0.0, "rate_unc": 0.0, "guard_band": 1.0},
            "file_label": "QNX GUEST RUN", "fault_analysis": {"restart_ms": restart if cell == "kill" else None}}


def matrix_results(builds=("bounded", "shared"), n=None, **kw):
    n = n or {"control": 10, "kill": 20, "hang": 10, "flood": 10}
    out = []
    for b in builds:
        for cell, cnt in n.items():
            for i in range(cnt):
                out.append(fake(b, cell, i, **kw))
    return out


def agg(rs, expect="auto", journal=(), frozen=10):
    """`journal` stands for the runner's journal: an empty list is a journal that shows the full schedule run once each."""
    try:
        return ck.aggregate(rs, True, expect, list(journal), frozen_ms=frozen)
    except TypeError:                                   # the R2 snapshot takes no --expect argument
        return ck.aggregate(rs, True)


