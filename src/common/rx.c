/* Prescription file parser: the therapist's hard limits for one patient. */
#include "safety.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAD_PER_DEG 0.017453292519943295
#define LINE_MAX_LEN 160

static void say(char *err, size_t n, const char *fmt, ...)
{
    if (!err || !n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

static int number(const char *v, double *out)
{
    if (!*v) return -1;
    errno = 0;
    char *end;
    double d = strtod(v, &end);
    if (errno || end == v || *end || !isfinite(d)) return -1;
    *out = d;
    return 0;
}

static int whole(double d, double lo, double hi)
{
    return d >= lo && d <= hi && d == floor(d);
}

int rg_rx_parse(const char *text, rg_limits_t *l, char *err, size_t errlen)
{
    rg_limits_t n = *l;
    int lineno = 0;
    const char *p = text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        lineno++;
        if (len >= LINE_MAX_LEN) { say(err, errlen, "line %d too long", lineno); return -1; }
        char line[LINE_MAX_LEN];
        memcpy(line, p, len);
        line[len] = 0;
        p += len + (eol ? 1 : 0);

        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        /* trim */
        char *s = line;
        while (isspace((unsigned char)*s)) s++;
        char *e = s + strlen(s);
        while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
        if (!*s) continue;

        /* key, then '=' or whitespace, then value */
        char *k = s;
        while (*s && !isspace((unsigned char)*s) && *s != '=') s++;
        char *kend = s;
        while (isspace((unsigned char)*s)) s++;
        if (*s == '=') s++;
        while (isspace((unsigned char)*s)) s++;
        *kend = 0;
        const char *v = s;

        if (!strcmp(k, "patient")) continue;          /* informational */
        double d;
        if (number(v, &d)) { say(err, errlen, "line %d: '%s' needs a number", lineno, k); return -1; }

        if      (!strcmp(k, "rom_min_deg")) n.rom_min_rad = d * RAD_PER_DEG;
        else if (!strcmp(k, "rom_max_deg")) n.rom_max_rad = d * RAD_PER_DEG;
        else if (!strcmp(k, "torque_nm"))   n.max_torque_nm = d;
        else if (!strcmp(k, "vel_deg_s"))   n.max_vel_rad_s = d * RAD_PER_DEG;
        else if (!strcmp(k, "spasm_nm"))    n.spasm_nm = d;
        else if (!strcmp(k, "rest_s")) {
            if (d < 0 || d > 600) { say(err, errlen, "line %d: rest_s must be 0..600", lineno); return -1; }
            n.rest_after_spasm_s = d;
        } else if (!strcmp(k, "derate_deg")) {
            if (d < 0 || d > 20) { say(err, errlen, "line %d: derate_deg must be 0..20", lineno); return -1; }
            n.derate_rad = d * RAD_PER_DEG;
        } else if (!strcmp(k, "max_spasms")) {
            if (!whole(d, 1, 20)) { say(err, errlen, "line %d: max_spasms must be a whole number 1..20", lineno); return -1; }
            n.max_spasms = (uint32_t)d;
        } else if (!strcmp(k, "session_min")) {
            if (!whole(d, 1, 120)) { say(err, errlen, "line %d: session_min must be a whole number 1..120", lineno); return -1; }
            n.session_max_s = (uint32_t)d * 60u;
        } else { say(err, errlen, "line %d: unknown key '%s'", lineno, k); return -1; }
    }
    if (rg_limits_valid(&n) != 0) { say(err, errlen, "limits outside what the device allows, or range too narrow"); return -1; }
    *l = n;
    return 0;
}
