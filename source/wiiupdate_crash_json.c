/* Crash record -> Sentry envelope. Plain C, no libogc, so the desktop tests build it. */
#include <stdio.h>
#include <string.h>
#include "wiiupdate_internal.h"

uint32_t wiiupdate_crash_check(const wiiupdate_crash_record *r)
{
    const uint32_t *w = (const uint32_t *)r;
    size_t n = (offsetof(wiiupdate_crash_record, check)) / 4;
    uint32_t sum = 0x9E3779B9u;
    for (size_t i = 0; i < n; i++)
        sum = ((sum << 5) | (sum >> 27)) ^ w[i];
    return sum;
}

int wiiupdate_crash_valid(const wiiupdate_crash_record *r)
{
    return r->magic == WIIUPDATE_CRASH_MAGIC && r->size == sizeof *r && r->nframes <= WIIUPDATE_CRASH_FRAMES &&
           r->check == wiiupdate_crash_check(r);
}

/* Appends to out[*n], never past cap; sets *n to cap on overflow. */
static void put(char *out, size_t cap, size_t *n, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
#include <stdarg.h>
static void put(char *out, size_t cap, size_t *n, const char *fmt, ...)
{
    if (*n >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(out + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= cap - *n)
        *n = cap;
    else
        *n += (size_t)k;
}

static void put_str(char *out, size_t cap, size_t *n, const char *s, size_t max)
{
    put(out, cap, n, "\"");
    for (size_t i = 0; i < max && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\')
            put(out, cap, n, "\\%c", c);
        else if (c < 0x20 || c > 0x7e)
            put(out, cap, n, "?");
        else
            put(out, cap, n, "%c", c);
    }
    put(out, cap, n, "\"");
}

/* libogc2's numbering (0 is System Reset). */
static const char *exception_name(uint32_t id)
{
    static const char *const names[] = {
        "System Reset", "Machine Check", "DSI",   "ISI",         "Interrupt", "Alignment", "Program", "Floating Point",
        "Decrementer",  "System Call",   "Trace", "Performance", "IABR",      "Reserved",  "Thermal"};
    return id < sizeof names / sizeof *names ? names[id] : "Unknown";
}

int wiiupdate_crash_envelope(const wiiupdate_crash_record *r, char *out, size_t cap)
{
    if (!wiiupdate_crash_valid(r)) return -1;
    size_t n = 0;

    /* The same record always gets the same id, so a resend is not counted twice. */
    uint64_t a = 1469598103934665603ull, b = 0x9E3779B97F4A7C15ull;
    const unsigned char *p = (const unsigned char *)r;
    for (size_t i = 0; i < sizeof *r; i++) {
        a = (a ^ p[i]) * 1099511628211ull;
        b = (b ^ p[i]) * 0x100000001B3ull + i;
    }
    char id[33];
    snprintf(id, sizeof id, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);

    put(out, cap, &n,
        "{\"event_id\":\"%s\",\"sdk\":{\"name\":\"libwiiupdate\",\"version\":\"1\"}}\n{\"type\":\"event\"}\n", id);

    put(out, cap, &n, "{\"event_id\":\"%s\",\"platform\":\"native\",\"level\":\"fatal\",\"release\":", id);
    char rel[80];
    snprintf(rel, sizeof rel, "%.31s@%.31s", r->app, r->version);
    put_str(out, cap, &n, rel, sizeof rel);
    put(out, cap, &n,
        ",\"exception\":{\"values\":[{\"type\":\"%s exception\",\"value\":\"PowerPC exception at 0x%08x\","
        "\"mechanism\":{\"type\":\"wii_panic\",\"handled\":false},\"stacktrace\":{\"frames\":[",
        exception_name(r->exid), (unsigned)r->pc);
    for (uint32_t i = r->nframes; i-- > 0;) /* Sentry wants the oldest call first */
        put(out, cap, &n, "{\"instruction_addr\":\"0x%08x\"}%s", (unsigned)r->frames[i], i ? "," : "");
    put(out, cap, &n,
        "],\"registers\":{\"pc\":\"0x%08x\",\"lr\":\"0x%08x\",\"msr\":\"0x%08x\",\"cr\":\"0x%08x\","
        "\"ctr\":\"0x%08x\",\"xer\":\"0x%08x\",\"dar\":\"0x%08x\",\"dsisr\":\"0x%08x\"",
        (unsigned)r->pc, (unsigned)r->lr, (unsigned)r->msr, (unsigned)r->cr, (unsigned)r->ctr, (unsigned)r->xer,
        (unsigned)r->dar, (unsigned)r->dsisr);
    for (int i = 0; i < 32; i++)
        put(out, cap, &n, ",\"r%d\":\"0x%08x\"", i, (unsigned)r->gpr[i]);
    put(out, cap, &n, "}}}]},\"contexts\":{\"device\":{\"model\":\"Wii\",\"arch\":\"ppc\"}}}\n");
    return n >= cap ? -1 : (int)n;
}

int wiiupdate_crash_url(const char *dsn, char *out, size_t cap)
{
    static const char https[] = "https://";
    if (!dsn || strncmp(dsn, https, sizeof https - 1)) return -1;
    const char *key = dsn + sizeof https - 1;
    const char *at = strchr(key, '@');
    if (!at || at == key) return -1;
    const char *host = at + 1, *slash = strchr(host, '/');
    if (!slash || slash == host || !slash[1]) return -1;
    const char *proj = slash + 1;
    size_t pl = strcspn(proj, "/?#");
    if (!pl) return -1;
    int k = snprintf(out, cap,
                     "https://%.*s/api/%.*s/envelope/?sentry_version=7&sentry_client=libwiiupdate/1&sentry_key=%.*s",
                     (int)(slash - host), host, (int)pl, proj, (int)(at - key), key);
    return k < 0 || (size_t)k >= cap ? -1 : 0;
}
