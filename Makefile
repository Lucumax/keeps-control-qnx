# Keeps Control: host build and tests.  POSIX make.  NOT RUN on the dev
# laptop (no make there); tools/build.py is the tested path and does the same
# steps.  tests/test_makefile_sync.py checks that this file links every .c a
# test or the simulator includes the header of (R2 item 5).  The QNX image rules
# come later (SPEC section 11).
CC ?= cc
PYTHON ?= python3
CFLAGS ?= -std=c11 -O2 -Wall -Wextra
CFLAGS += -Itarget -Ihost
LDLIBS = -lm -pthread
B = build
CORE = target/envelope.c target/geometry.c target/plant.c
T1SRC = tests/test_t1_envelope.c target/envelope.c target/geometry.c target/ingress.c

.PHONY: all host-test sim check mutation clean
all: host-test sim check mutation

$(B):
	mkdir -p $(B)

$(B)/t1: $(T1SRC) | $(B)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)
$(B)/t5: tests/test_t5_seqlock.c target/plant.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)
$(B)/t5_stamp32: tests/test_t5_stamp32.c | $(B)
	$(CC) $(CFLAGS) -DKC_MBOX_FORCE_STAMP32 -o $@ $^ $(LDLIBS)
$(B)/t12: tests/test_q4_manifest.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)
$(B)/t13: tests/test_q5_classify.c target/envelope.c target/geometry.c target/ingress.c | $(B)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)
$(B)/t13_mutseq: tests/test_q5_classify.c target/envelope.c target/geometry.c target/ingress.c | $(B)
	$(CC) $(CFLAGS) -DENVELOPE_MUTANT_NO_SEQ_CHECK -o $@ $^ $(LDLIBS)
$(B)/t13_mutstale: tests/test_q5_classify.c target/envelope.c target/geometry.c target/ingress.c | $(B)
	$(CC) $(CFLAGS) -DENVELOPE_MUTANT_NO_STALE_CHECK -o $@ $^ $(LDLIBS)
$(B)/t14: tests/test_q7_door.c target/envelope.c target/geometry.c target/ingress.c | $(B)
	$(CC) $(CFLAGS) -Itests/shim -Wno-unused-function -o $@ $^ $(LDLIBS)
$(B)/t15: tests/test_q7_ring.c | $(B)
	$(CC) $(CFLAGS) -Itests/shim -Wno-unused-function -o $@ $^ $(LDLIBS)
$(B)/t16: tests/test_q8_snap.c | $(B)
	$(CC) $(CFLAGS) -Wno-unused-function -o $@ $^ $(LDLIBS)
$(B)/stamp_type.o: tests/test_stamp_type.c | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<
$(B)/hostsim: host/hostsim.c $(CORE) | $(B)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)
$(B)/hostsim_nokeepout: host/hostsim.c $(CORE) | $(B)
	$(CC) $(CFLAGS) -DENVELOPE_NO_KEEPOUT -o $@ $^ $(LDLIBS)
$(B)/t1_mut_nosender: $(T1SRC) | $(B)
	$(CC) $(CFLAGS) -DINGRESS_MUTANT_NO_SENDER_CHECK -o $@ $^ $(LDLIBS)
$(B)/t1_mut_read: $(T1SRC) | $(B)
	$(CC) $(CFLAGS) -DINGRESS_MUTANT_UNBOUNDED_READ -o $@ $^ $(LDLIBS)
$(B)/t1_mut_short: $(T1SRC) | $(B)
	$(CC) $(CFLAGS) -DINGRESS_MUTANT_SHORT_FORWARD -o $@ $^ $(LDLIBS)

host-test: $(B)/t1 $(B)/t5 $(B)/t5_stamp32 $(B)/t12 $(B)/t13 $(B)/t13_mutseq $(B)/t13_mutstale $(B)/t14 $(B)/t15 $(B)/t16 $(B)/stamp_type.o
	$(B)/t1
	$(B)/t5
	$(B)/t5_stamp32
	$(B)/t12
	$(B)/t13
	$(B)/t13_mutseq
	$(B)/t13_mutstale
	$(B)/t14
	$(B)/t15
	$(B)/t16

sim: $(B)/hostsim
	mkdir -p results/hostsim
	$(B)/hostsim --out results/hostsim/control.ring --stats results/hostsim/control.stats.json --fault none --duration 12 --run-id HS-control-s1 --seed 1
	$(B)/hostsim --out results/hostsim/kill.ring --stats results/hostsim/kill.stats.json --fault kill --fault-phase descent --fault-offset-ms 500 --duration 15 --run-id HS-kill-s1 --seed 1
	$(B)/hostsim --out results/hostsim/hang.ring --stats results/hostsim/hang.stats.json --fault hang --fault-phase lift --fault-offset-ms 400 --duration 15 --run-id HS-hang-s1 --seed 1

check: $(B)/hostsim sim
	$(PYTHON) -I host/check.py results/hostsim/control.ring --json results/hostsim/control.check.json --expect control
	$(PYTHON) -I host/check.py results/hostsim/kill.ring --json results/hostsim/kill.check.json --expect kill
	$(PYTHON) -I host/check.py results/hostsim/hang.ring --json results/hostsim/hang.check.json --expect hang
	$(PYTHON) -I tests/test_makefile_sync.py
	$(PYTHON) -I tests/test_checker_r1.py
	$(PYTHON) -I tests/test_checker_r2.py
	$(PYTHON) -I tests/test_checker_q4.py
	$(PYTHON) -I tests/test_checker_q5.py
	$(PYTHON) -I tests/test_checker_q6.py
	$(PYTHON) -I tests/test_checker_q7.py
	$(PYTHON) -I tests/test_q7_inputs.py
	$(PYTHON) -I tests/test_clockguard.py
	$(PYTHON) -I tests/test_matrix.py
	$(PYTHON) -I tests/test_hostcorr.py
	$(PYTHON) -I tests/test_hostmon.py
	$(PYTHON) -I tests/test_t2_detector.py
	$(PYTHON) -I tests/test_runs.py
	$(PYTHON) -I tests/test_checker_negative.py

mutation: $(B)/hostsim $(B)/hostsim_nokeepout $(B)/t1_mut_nosender $(B)/t1_mut_read $(B)/t1_mut_short
	$(PYTHON) -I tests/test_t11_mutation.py
	! $(B)/t1_mut_nosender > /dev/null
	! $(B)/t1_mut_read > /dev/null
	! $(B)/t1_mut_short > /dev/null

clean:
	rm -rf $(B)
