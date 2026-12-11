"""A stand-in for tools/qnx/manifest_trial.sh in the matrix test: CMD DIR MANIFEST writes DIR/RUN_ID.ring, a synthetic control ring.
KC_STUB_NORING=BASE_RUN_ID: no ring for the first attempt of that run.  KC_STUB_HANG=BASE_RUN_ID: block for an hour in the first attempt.
KC_STUB_NODONE=BASE_RUN_ID: a ring but no .done in the first attempt.  KC_STUB_WRONGID=BASE_RUN_ID: the first attempt's ring is for another run id.
KC_STUB_HANG_FIRST=1: the first attempt of every run blocks and writes its pid to OUTDIR/stub.pid."""
import os
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ringgen as g

adir, mpath = sys.argv[1], sys.argv[2]
kv = dict(l.rstrip("\r\n").split("=", 1) for l in open(mpath) if "=" in l)
rid = kv["run_id"]
base, attempt = rid.rsplit("_a", 1)
if attempt == "1" and os.environ.get("KC_STUB_HANG") == base:
    time.sleep(3600)
if attempt == "1" and os.environ.get("KC_STUB_HANG_FIRST"):
    open(os.path.join(os.path.dirname(os.path.dirname(adir)), "stub.pid"), "w").write(str(os.getpid()))
    time.sleep(3600)
if attempt == "1" and os.environ.get("KC_STUB_NORING") == base:
    sys.exit(0)
ring_id = "WRONG_ID" if attempt == "1" and os.environ.get("KC_STUB_WRONGID") == base else rid
g.make_run("control", ring_id, target=True, seed=int(kv["seed"])).write(os.path.join(adir, rid + ".ring"))
if not (attempt == "1" and os.environ.get("KC_STUB_NODONE") == base):
    open(os.path.join(adir, rid + ".done"), "w").write("done\n")
