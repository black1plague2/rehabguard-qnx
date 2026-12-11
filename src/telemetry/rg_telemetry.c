/*
 * rg-telemetry: low-priority bridge between the real-time core and the
 * outside world (dashboard, AI). Streams status as JSON lines over TCP and
 * accepts a few commands. It runs at a low priority on purpose: if the network
 * or the AI is slow, the 1 kHz loop does not notice.
 *
 * It holds no safety authority: every command is re-checked by rg-supervisor,
 * plans must fit the limits, limits can only tighten, and fault injection only
 * works when the supervisor runs in test mode.
 *
 * Out (50 Hz):  {"t":..,"angle":..,"vel":..,"patient":..,"torque":..,"estop":0,...}
 * In  (lines):  {"cmd":"reset"}  {"cmd":"new_session"}
 *               {"cmd":"plan","min":0.3,"max":1.0,"period":4,"assist":0.6,"source":"ai"}
 *               {"cmd":"limits","rom_max":1.1,"torque":0.5,"vel":3.0,"source":"ai"}
 *               {"cmd":"inject","kind":"spasm","nm":0.9,"s":0.5}
 *               {"cmd":"inject","kind":"freeze"} / {"cmd":"inject","kind":"unfreeze"}
 *
 * Options: -P port (7070), -p prio (10), -a allowed_peer_ipv4 (default: loopback only),
 *          -U uid (drop root after binding the port), -K token_file (clients must send
 *          {"auth":"<token>"} as their first line; only then may they replace the current client)
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../common/rg_proto.h"
#include "../common/rg_priv.h"

static int sup = -1;
static char os_name[96] = "unknown";  /* uname of this target, so the dashboard names it from the device itself */
static char token[65];             /* shared secret; empty = no check (development only) */

/* First line of the token file, 16..64 printable characters. */
static int load_token(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char buf[128];
    int ok = fgets(buf, sizeof buf, f) != NULL;
    fclose(f);
    if (!ok) return -1;
    size_t n = strcspn(buf, "\r\n");
    if (n < 16 || n > 64) return -1;
    for (size_t i = 0; i < n; i++)
        if (buf[i] <= ' ' || buf[i] == '"' || buf[i] == '\\' || buf[i] > '~') return -1;
    memcpy(token, buf, n);
    token[n] = 0;
    return 0;
}

/* The first line of a connection must be exactly {"auth":"<token>"}. Constant-time compare. */
static int auth_line_ok(const char *line)
{
    char want[96];
    int n = snprintf(want, sizeof want, "{\"auth\":\"%s\"}", token);
    size_t ln = strcspn(line, "\r");
    if (n < 0 || ln != (size_t)n) return 0;
    unsigned diff = 0;
    for (int i = 0; i < n; i++) diff |= (unsigned)(line[i] ^ want[i]);
    return diff == 0;
}

static void ensure_sup(void)
{
    while (sup == -1) {
        sup = name_open(RG_SUPERVISOR_NAME, 0);
        if (sup == -1) usleep(100000);
    }
}

static int send_sup(void *req, size_t rlen, void *rep, size_t plen)
{
    ensure_sup();
    if (MsgSend(sup, req, rlen, rep, plen) == -1) {
        int e = errno;
        if (e == EBADF || e == ESRCH) { name_close(sup); sup = -1; }
        return -e;
    }
    return 0;
}

/* Finds "key": <number> and requires a finite number. */
static int json_num(const char *line, const char *key, double *out)
{
    char pat[32];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(line, pat);
    if (!p) return -1;
    double v;
    if (sscanf(p + strlen(pat), " %lf", &v) != 1 || !isfinite(v)) return -1;
    *out = v;
    return 0;
}

static int is_ai(const char *line)
{
    return strstr(line, "\"source\":\"ai\"") || strstr(line, "\"source\": \"ai\"");
}

static void reply_line(int fd, const char *s)
{
    if (fd >= 0) (void)!send(fd, s, strlen(s), MSG_NOSIGNAL);
}

static const char *reset_code(int c)
{
    switch (c) {
    case RG_RESET_OK:           return "ok";
    case RG_RESET_LOCKOUT:      return "lockout";
    case RG_RESET_SESSION_OVER: return "session_over";
    default:                    return "unsafe";
    }
}

static void handle_cmd(int fd, const char *line)
{
    char out[160];
    if (strstr(line, "\"new_session\"")) {
        rg_simple_req_t r = { { RG_MSG_NEW_SESSION, 0, 0 } };
        rg_set_plan_rep_t rep = { 0, 0 };
        int rc = send_sup(&r, sizeof r, &rep, sizeof rep);
        snprintf(out, sizeof out, "{\"event\":\"new_session\",\"ok\":%d}\n", rc == 0 && rep.accepted);
        reply_line(fd, out);
    } else if (strstr(line, "\"reset\"")) {
        rg_simple_req_t r = { { RG_MSG_RESET, 0, 0 } };
        rg_reset_rep_t rep = { RG_RESET_UNSAFE, 0 };
        int rc = send_sup(&r, sizeof r, &rep, sizeof rep);
        int ok = rc == 0 && rep.code == RG_RESET_OK;
        snprintf(out, sizeof out, "{\"event\":\"reset\",\"ok\":%d,\"code\":\"%s\"}\n",
                 ok, rc == 0 ? reset_code(rep.code) : "unsafe");
        reply_line(fd, out);
    } else if (strstr(line, "\"limits\"")) {
        rg_set_limits_req_t r;
        rg_set_plan_rep_t rep = { 0, 0 };
        memset(&r, 0, sizeof r);
        r.hdr.type = RG_MSG_SET_LIMITS;
        r.source = is_ai(line) ? 1 : 0;
        if (json_num(line, "rom_max", &r.rom_max_rad) || json_num(line, "torque", &r.max_torque_nm) ||
            json_num(line, "vel", &r.max_vel_rad_s)) {
            reply_line(fd, "{\"event\":\"limits\",\"accepted\":0,\"error\":\"bad fields\"}\n");
            return;
        }
        send_sup(&r, sizeof r, &rep, sizeof rep);
        snprintf(out, sizeof out, "{\"event\":\"limits\",\"accepted\":%d,\"source\":\"%s\"}\n",
                 rep.accepted, r.source ? "ai" : "clinician");
        reply_line(fd, out);
    } else if (strstr(line, "\"plan\"")) {
        rg_set_plan_req_t r;
        rg_set_plan_rep_t rep = { 0, 0 };
        memset(&r, 0, sizeof r);
        r.hdr.type = RG_MSG_SET_PLAN;
        if (json_num(line, "min", &r.plan.target_min_rad) || json_num(line, "max", &r.plan.target_max_rad) ||
            json_num(line, "period", &r.plan.period_s) || json_num(line, "assist", &r.plan.assist_gain)) {
            reply_line(fd, "{\"event\":\"plan\",\"accepted\":0,\"error\":\"bad fields\"}\n");
            return;
        }
        r.source = is_ai(line) ? 1 : 0;
        send_sup(&r, sizeof r, &rep, sizeof rep);
        snprintf(out, sizeof out, "{\"event\":\"plan\",\"accepted\":%d,\"source\":\"%s\"}\n",
                 rep.accepted, r.source ? "ai" : "clinician");
        reply_line(fd, out);
    } else if (strstr(line, "\"inject\"")) {
        rg_inject_req_t r;
        memset(&r, 0, sizeof r);
        r.hdr.type = RG_MSG_INJECT;
        if (strstr(line, "\"spasm\"")) {
            r.kind = RG_INJECT_SPASM; r.value = 0.9; r.seconds = 0.5;
            json_num(line, "nm", &r.value);
            json_num(line, "s", &r.seconds);
        } else if (strstr(line, "\"unfreeze\"")) {
            r.kind = RG_INJECT_SENSOR_OK;
        } else if (strstr(line, "\"freeze\"")) {
            r.kind = RG_INJECT_SENSOR_FREEZE;
        } else return;
        int rc = send_sup(&r, sizeof r, NULL, 0);
        snprintf(out, sizeof out, "{\"event\":\"inject\",\"ok\":%d}\n", rc == 0);
        reply_line(fd, out);
    } else {
        reply_line(fd, "{\"event\":\"error\",\"msg\":\"unknown command\"}\n");
    }
}

static int status_json(char *buf, size_t n)
{
    rg_simple_req_t r = { { RG_MSG_GET_STATUS, 0, 0 } };
    rg_status_t s;
    if (send_sup(&r, sizeof r, &s, sizeof s) != 0)
        return snprintf(buf, n, "{\"supervisor\":\"down\"}\n");
    int len = snprintf(buf, n,
        "{\"t\":%llu,\"angle\":%.4f,\"vel\":%.4f,\"patient\":%.4f,\"torque\":%.4f,\"sensor_ok\":%d,"
        "\"estop\":%d,\"estop_reason\":\"%s\",\"verdict\":\"%s\",\"reason\":\"%s\","
        "\"plan\":{\"min\":%.3f,\"max\":%.3f,\"period\":%.2f,\"assist\":%.2f,\"gen\":%u},"
        "\"limits\":{\"rom_min\":%.17g,\"rom_max\":%.17g,\"margin\":%.17g,\"torque\":%.17g,\"vel\":%.17g,"
        "\"spasm\":%.17g,\"rx_rom_max\":%.17g},"
        "\"dose\":{\"spasms\":%u,\"max_spasms\":%u,\"lockout_s\":%.1f,\"session_s\":%.1f,"
        "\"session_max_s\":%u,\"session_over\":%d},"
        "\"requests\":%llu,\"watchdog_trips\":%llu,\"rejected_msgs\":%llu,\"seq_gaps\":%u,"
        "\"test_mode\":%d,\"os\":\"%s\",\"controller\":\"running\",\"counts\":{",
        (unsigned long long)(s.sample.t_ns / 1000000ULL), s.sample.angle_rad, s.sample.vel_rad_s,
        s.sample.interact_nm, s.sample.applied_nm, s.sample.sensor_ok,
        s.estop_latched, rg_reason_name((rg_reason_t)s.estop_reason),
        rg_verdict_name((rg_verdict_t)s.last_verdict), rg_reason_name((rg_reason_t)s.last_reason),
        s.plan.target_min_rad, s.plan.target_max_rad, s.plan.period_s, s.plan.assist_gain, s.plan_gen,
        s.limits.rom_min_rad, s.limits.rom_max_rad, s.limits.rom_margin_rad, s.limits.max_torque_nm,
        s.limits.max_vel_rad_s, s.limits.spasm_nm, s.rx_rom_max_rad,
        s.spasm_count, s.max_spasms, s.lockout_ms / 1000.0, s.session_ms / 1000.0,
        s.session_max_s, s.session_over,
        (unsigned long long)s.requests, (unsigned long long)s.watchdog_trips,
        (unsigned long long)s.rejected_msgs, s.seq_gaps, s.test_mode, os_name);
    for (int i = 1; i < RG_REASON_COUNT && len > 0 && len < (int)n; i++)
        len += snprintf(buf + len, n - len, "%s\"%s\":%u", i > 1 ? "," : "",
                        rg_reason_name((rg_reason_t)i), s.counts[i]);
    if (len > 0 && len < (int)n) len += snprintf(buf + len, n - len, "}}\n");
    if (len < 0 || len >= (int)n) return snprintf(buf, n, "{\"error\":\"status too long\"}\n");
    return len;
}

int main(int argc, char **argv)
{
    int port = 7070, prio = 10, opt;
    struct utsname un;
    if (uname(&un) == 0) {
        snprintf(os_name, sizeof os_name, "%.32s %.32s %.24s", un.sysname, un.release, un.machine);
        for (char *c = os_name; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
    }
    long run_uid = -1;
    struct in_addr allowed;
    allowed.s_addr = htonl(INADDR_LOOPBACK);
    const char *token_path = NULL;
    while ((opt = getopt(argc, argv, "P:p:a:U:K:")) != -1) {
        if (opt == 'U') run_uid = atol(optarg);
        if (opt == 'K') token_path = optarg;
        if (opt == 'P') port = atoi(optarg);
        if (opt == 'p') prio = atoi(optarg);
        if (opt == 'a' && inet_pton(AF_INET, optarg, &allowed) != 1) {
            fprintf(stderr, "rg-telemetry: bad -a address\n");
            return 2;
        }
    }
    if (port < 1 || port > 65535 || prio < 1 || prio > 254) {
        fprintf(stderr, "usage: rg-telemetry [-P port] [-p prio] [-a allowed_peer_ipv4] [-K token_file] [-U uid]\n");
        return 2;
    }
    /* Read the shared secret while still root (the file is root-only), before dropping privileges. */
    if (token_path && load_token(token_path) != 0) {
        fprintf(stderr, "rg-telemetry: token file %s missing or shorter than 16 characters\n", token_path);
        return 2;
    }
    if (!token[0]) fprintf(stderr, "rg-telemetry: WARNING no -K token file: any allowed peer may send commands\n");
    signal(SIGPIPE, SIG_IGN);       /* a dashboard that disconnects must not kill us */

    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
    if (rc != EOK) fprintf(stderr, "rg-telemetry: priority %d not set: %s\n", prio, strerror(rc));

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) { perror("bind/listen"); return 1; }
    if (rg_drop_privileges(run_uid) != 0) { perror("rg-telemetry: dropping privileges"); return 1; }
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &allowed, ip, sizeof ip);
    fprintf(stderr, "rg-telemetry: listening on tcp/%d (prio %d), accepting only %s and loopback\n", port, prio, ip);

    int cli = -1;                  /* the authenticated dashboard */
    int pend = -1;                 /* a new connection that has not proved the token yet */
    time_t pend_since = 0;
    char pbuf[160];
    size_t pbuf_len = 0;
    char in[512];
    size_t in_len = 0;
    char out[2048];

    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        int maxfd = ls;
        if (cli >= 0) { FD_SET(cli, &rf); if (cli > maxfd) maxfd = cli; }
        if (pend >= 0) { FD_SET(pend, &rf); if (pend > maxfd) maxfd = pend; }
        struct timeval tv = { 0, 20000 };             /* 50 Hz */
        int r = select(maxfd + 1, &rf, NULL, NULL, &tv);
        if (r < 0 && errno != EINTR) { perror("select"); break; }

        if (r > 0 && FD_ISSET(ls, &rf)) {
            struct sockaddr_in peer;
            socklen_t plen = sizeof peer;
            int c = accept(ls, (struct sockaddr *)&peer, &plen);
            if (c >= 0) {
                if (peer.sin_addr.s_addr != allowed.s_addr && peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
                    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
                    fprintf(stderr, "rg-telemetry: refused connection from %s\n", ip);
                    close(c);
                } else {
                    if (pend >= 0) close(pend);        /* one pending handshake at a time */
                    pend = c; pbuf_len = 0; pend_since = time(NULL);
                    struct timeval sto = { 0, 200000 };  /* a stalled client cannot block us long */
                    setsockopt(pend, SOL_SOCKET, SO_SNDTIMEO, &sto, sizeof sto);
                    if (!token[0]) goto promote;       /* no token configured (development) */
                }
            }
        }
        if (pend >= 0 && time(NULL) - pend_since > 2) {   /* must authenticate within 2 s */
            close(pend); pend = -1;
        }
        if (r > 0 && pend >= 0 && FD_ISSET(pend, &rf)) {
            ssize_t k = read(pend, pbuf + pbuf_len, sizeof pbuf - 1 - pbuf_len);
            if (k <= 0) { close(pend); pend = -1; continue; }
            pbuf_len += (size_t)k;
            pbuf[pbuf_len] = 0;
            char *nl = strchr(pbuf, '\n');
            if (!nl && pbuf_len < sizeof pbuf - 1) continue;
            if (nl) *nl = 0;
            if (!nl || !auth_line_ok(pbuf)) {
                fprintf(stderr, "rg-telemetry: client failed the token check\n");
                close(pend); pend = -1;
                continue;
            }
        promote:
            /* only an authenticated client may replace the current one */
            if (cli >= 0) close(cli);
            cli = pend; pend = -1; in_len = 0;
            setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            fprintf(stderr, "rg-telemetry: client connected%s\n", token[0] ? " (token ok)" : "");
            continue;
        }
        if (r > 0 && cli >= 0 && FD_ISSET(cli, &rf)) {
            ssize_t k = read(cli, in + in_len, sizeof in - 1 - in_len);
            if (k <= 0) { close(cli); cli = -1; continue; }
            in_len += (size_t)k;
            in[in_len] = 0;
            char *nl;
            while ((nl = strchr(in, '\n')) != NULL) {
                *nl = 0;
                handle_cmd(cli, in);
                size_t rest = in_len - (size_t)(nl + 1 - in);
                memmove(in, nl + 1, rest);
                in_len = rest;
                in[in_len] = 0;
            }
            if (in_len >= sizeof in - 1) in_len = 0;   /* overlong line: drop */
        }
        if (cli >= 0) {
            int len = status_json(out, sizeof out);
            if (send(cli, out, (size_t)len, MSG_NOSIGNAL) < 0) { close(cli); cli = -1; }
        }
    }
    return 1;
}
