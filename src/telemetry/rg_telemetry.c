/*
 * rg-telemetry: low-priority bridge between the real-time core and the
 * outside world (dashboard, AI). Streams status as JSON lines over TCP and
 * accepts a few commands. It runs at a low priority on purpose: if the network
 * or the AI is slow, the 1 kHz loop does not notice.
 *
 * Out (50 Hz):  {"t":..,"angle":..,"vel":..,"patient":..,"torque":..,"estop":0,...}
 * In  (lines):  {"cmd":"reset"}
 *               {"cmd":"plan","min":0.3,"max":1.0,"period":4,"assist":0.6,"source":"ai"}
 *               {"cmd":"inject","kind":"spasm","nm":0.9,"s":0.5}
 *               {"cmd":"inject","kind":"freeze"} / {"cmd":"inject","kind":"unfreeze"}
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../common/rg_proto.h"

static int sup = -1;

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

static int json_num(const char *line, const char *key, double *out)
{
    char pat[32];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(line, pat);
    if (!p) return -1;
    return sscanf(p + strlen(pat), " %lf", out) == 1 ? 0 : -1;
}

static void reply_line(int fd, const char *s)
{
    if (fd >= 0) (void)!write(fd, s, strlen(s));
}

static void handle_cmd(int fd, const char *line)
{
    char out[160];
    if (strstr(line, "\"reset\"")) {
        rg_simple_req_t r = { { RG_MSG_RESET, 0, 0 } };
        int rc = send_sup(&r, sizeof r, NULL, 0);
        snprintf(out, sizeof out, "{\"event\":\"reset\",\"ok\":%d}\n", rc == 0);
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
        r.source = strstr(line, "\"ai\"") ? 1 : 0;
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
        "\"limits\":{\"rom_min\":%.3f,\"rom_max\":%.3f,\"margin\":%.3f,\"torque\":%.2f,\"vel\":%.2f,\"spasm\":%.2f},"
        "\"requests\":%llu,\"watchdog_trips\":%llu,\"tick_us\":%u,\"tick_jitter_max_us\":%u,\"counts\":{",
        (unsigned long long)(s.sample.t_ns / 1000000ULL), s.sample.angle_rad, s.sample.vel_rad_s,
        s.sample.interact_nm, s.sample.applied_nm, s.sample.sensor_ok,
        s.estop_latched, rg_reason_name((rg_reason_t)s.estop_reason),
        rg_verdict_name((rg_verdict_t)s.last_verdict), rg_reason_name((rg_reason_t)s.last_reason),
        s.plan.target_min_rad, s.plan.target_max_rad, s.plan.period_s, s.plan.assist_gain, s.plan_gen,
        s.limits.rom_min_rad, s.limits.rom_max_rad, s.limits.rom_margin_rad, s.limits.max_torque_nm,
        s.limits.max_vel_rad_s, s.limits.spasm_nm,
        (unsigned long long)s.requests, (unsigned long long)s.watchdog_trips,
        s.tick_period_us, s.tick_jitter_max_us);
    for (int i = 1; i < RG_REASON_COUNT && len < (int)n; i++)
        len += snprintf(buf + len, n - len, "%s\"%s\":%u", i > 1 ? "," : "",
                        rg_reason_name((rg_reason_t)i), s.counts[i]);
    if (len < (int)n) len += snprintf(buf + len, n - len, "}}\n");
    return len;
}

int main(int argc, char **argv)
{
    int port = 7070, prio = 10, opt;
    while ((opt = getopt(argc, argv, "P:p:")) != -1) {
        if (opt == 'P') port = atoi(optarg);
        if (opt == 'p') prio = atoi(optarg);
    }
    struct sched_param sp = { .sched_priority = prio };
    pthread_setschedparam(pthread_self(), SCHED_RR, &sp);

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) { perror("bind/listen"); return 1; }
    fprintf(stderr, "rg-telemetry: listening on tcp/%d (prio %d)\n", port, prio);

    int cli = -1;
    char in[512];
    size_t in_len = 0;
    char out[2048];

    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        int maxfd = ls;
        if (cli >= 0) { FD_SET(cli, &rf); if (cli > maxfd) maxfd = cli; }
        struct timeval tv = { 0, 20000 };             /* 50 Hz */
        int r = select(maxfd + 1, &rf, NULL, NULL, &tv);
        if (r < 0 && errno != EINTR) { perror("select"); break; }

        if (r > 0 && FD_ISSET(ls, &rf)) {
            int c = accept(ls, NULL, NULL);
            if (c >= 0) {
                if (cli >= 0) close(cli);              /* newest client wins */
                cli = c; in_len = 0;
                setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                fprintf(stderr, "rg-telemetry: client connected\n");
            }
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
            if (write(cli, out, (size_t)len) < 0) { close(cli); cli = -1; }
        }
    }
    return 1;
}
