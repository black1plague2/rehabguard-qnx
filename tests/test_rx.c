/* Tests for the prescription file parser (rg_rx_parse): the therapist's limits for one
 * patient, read by the supervisor at start-up. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../src/common/safety.h"

static int fails, passes;
#define CHECK(c, n) do { if (c) passes++; else { fails++; printf("FAIL: %s (line %d)\n", n, __LINE__); } } while (0)
#define DEG(d) ((d) / 57.29577951308232)

int main(void)
{
    char err[96];
    rg_limits_t L;

    /* a full, valid prescription */
    L = rg_limits_default();
    const char *ok =
        "# Patient patient_01, right index MCP. Set by the therapist.\n"
        "patient      = patient_01\n"
        "rom_min_deg  = 5\n"
        "rom_max_deg  = 60\n"
        "torque_nm    = 0.4\n"
        "vel_deg_s    = 120\n"
        "spasm_nm     = 0.25\n"
        "rest_s       = 15\n"
        "derate_deg   = 4\n"
        "max_spasms   = 2\n"
        "session_min  = 15\n";
    CHECK(rg_rx_parse(ok, &L, err, sizeof err) == 0, "valid prescription accepted");
    CHECK(fabs(L.rom_max_rad - DEG(60)) < 1e-9, "range max read in degrees");
    CHECK(fabs(L.rom_min_rad - DEG(5)) < 1e-9, "range min read in degrees");
    CHECK(fabs(L.max_torque_nm - 0.4) < 1e-12, "torque read");
    CHECK(fabs(L.max_vel_rad_s - DEG(120)) < 1e-9, "speed read in degrees per second");
    CHECK(fabs(L.spasm_nm - 0.25) < 1e-12, "spasm threshold read");
    CHECK(fabs(L.rest_after_spasm_s - 15) < 1e-12, "rest read");
    CHECK(fabs(L.derate_rad - DEG(4)) < 1e-9, "derate read");
    CHECK(L.max_spasms == 2, "max spasms read");
    CHECK(L.session_max_s == 900, "session minutes converted");
    CHECK(rg_limits_valid(&L) == 0, "result is valid");

    /* keys left out keep their defaults; blank lines, comments, CRLF and spaces are fine */
    L = rg_limits_default();
    CHECK(rg_rx_parse("\r\n  # just range\r\nrom_max_deg 50\r\n\r\n", &L, err, sizeof err) == 0, "partial file, CRLF, space separator");
    CHECK(fabs(L.rom_max_rad - DEG(50)) < 1e-9 && fabs(L.max_torque_nm - 0.6) < 1e-12, "other values keep defaults");

    /* every bad input is refused, and the limits passed in are left untouched */
    const char *bad[] = {
        "rom_max_deg = 200\n",               /* beyond what the device can do */
        "torque_nm = 5\n",                   /* above the device torque cap */
        "torque_nm = -0.1\n",
        "torque_nm = nan\n",
        "torque_nm = inf\n",
        "torque_nm = 0.4abc\n",              /* trailing junk */
        "torque_nm =\n",
        "speed = 3\n",                       /* unknown key: typos must not be silently ignored */
        "rom_min_deg = 40\nrom_max_deg = 42\n", /* range too narrow for the margins */
        "max_spasms = 0\n",
        "max_spasms = 2.5\n",
        "session_min = 0\n",
        "session_min = 100000\n",
        "rest_s = -1\n",
        "derate_deg = -2\n",
        "watchdog_us = 1\n",                 /* not settable from the prescription file */
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        L = rg_limits_default();
        rg_limits_t before = L;
        err[0] = 0;
        int rc = rg_rx_parse(bad[i], &L, err, sizeof err);
        CHECK(rc == -1, bad[i]);
        CHECK(memcmp(&before, &L, sizeof L) == 0, "limits untouched after a refused file");
        CHECK(err[0] != 0, "error message given");
    }

    /* a very long line is refused, not overflowed */
    char big[2048];
    memset(big, 'a', sizeof big - 1); big[sizeof big - 1] = 0;
    L = rg_limits_default();
    CHECK(rg_rx_parse(big, &L, err, sizeof err) == -1, "over-long line refused");

    printf("%d passed, %d failed\n", passes, fails);
    return fails != 0;
}
