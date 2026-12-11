/* T12 (Q4 item 3): the trial manifest parser and its SHA-256.  Portable; writes its test files under build/. */
#include <stdio.h>
#include <string.h>
#include "kc_manifest.h"

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("  FAIL: %s\n", msg); } } while (0)

static void hex(const uint8_t *d, char *o) { int i; for (i = 0; i < 32; i++) sprintf(o + 2 * i, "%02x", d[i]); }

static int put(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fputs(text, f);
    fclose(f);
    return 0;
}

static const char *GOOD = "kcm 1\nrun_id=T12\nbuild=bounded\nperiod_ms=20\nduration_s=12\nseed=3\nplan=builtin\nfault=kill\nphase=descent\noffset_ms=400\nscored=1\n";

int main(void)
{
    kc_sha256_t s;
    uint8_t d[32];
    char h[65], err[96];
    kc_manifest m;
    const char *P = "build/t12.kcm";
    printf("T12 manifest and SHA-256\n");
    kc_sha256_init(&s); kc_sha256_update(&s, "abc", 3); kc_sha256_final(&s, d); hex(d, h);
    CHECK(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256(abc) is the FIPS 180 vector");
    kc_sha256_init(&s); kc_sha256_final(&s, d); hex(d, h);
    CHECK(!strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256(empty)");
    {   /* a message across the block boundary: 56 bytes */
        kc_sha256_init(&s);
        kc_sha256_update(&s, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56);
        kc_sha256_final(&s, d); hex(d, h);
        CHECK(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"), "sha256 of the 56-byte FIPS vector (two blocks)");
    }
    CHECK(put(P, GOOD) == 0, "write test manifest");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) == 0, "a good manifest loads");
    CHECK(!strcmp(m.run_id, "T12") && !strcmp(m.build, "bounded") && m.period_ms == 20.0 && m.duration_s == 12.0 && m.seed == 3 &&
          !strcmp(m.fault, "kill") && !strcmp(m.phase, "descent") && m.offset_ms == 400.0 && m.scored == 1, "fields are read");
    kc_sha256_init(&s); kc_sha256_update(&s, GOOD, strlen(GOOD)); kc_sha256_final(&s, d);
    CHECK(!memcmp(d, m.sha, 32), "the manifest's sha256 is the hash of the file's bytes");
    CHECK(kc_manifest_phase_index("approach") == 0 && kc_manifest_phase_index("carry") == 3 && kc_manifest_phase_index("nope") == -1, "phase index follows the built-in plan");
    put(P, "kcm 2\nrun_id=T12\n");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) != 0, "a wrong first line is refused");
    put(P, "kcm 1\nrun_id=T12\nbuild=bounded\nperiod_ms=20\nduration_s=12\nseed=3\nplan=builtin\n");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) != 0, "a missing key (fault) is refused");
    put(P, "kcm 1\nrun_id=T12\nbuild=bounded\nperiod_ms=20\nduration_s=12\nseed=3\nplan=builtin\nfault=kill\n");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) != 0, "a fault without a phase is refused");
    put(P, "kcm 1\nrun_id=T12\nbuild=bounded\nperiod_ms=20\nduration_s=12\nseed=3\nplan=builtin\nfault=none\nbogus=1\n");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) != 0, "an unknown key is refused");
    put(P, "kcm 1\nrun_id=T12\nbuild=weird\nperiod_ms=20\nduration_s=12\nseed=3\nplan=builtin\nfault=none\n");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) != 0, "an unknown build is refused");
    put(P, "kcm 1\nrun_id=T12\nbuild=bounded\nperiod_ms=20\nduration_s=12\nseed=3\nplan=file.txt\nfault=none\n");
    CHECK(kc_manifest_load(&m, P, err, sizeof err) != 0, "a plan other than builtin is refused");
    CHECK(kc_manifest_load(&m, "build/does-not-exist.kcm", err, sizeof err) != 0, "a missing file is refused");
    printf("T12: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
