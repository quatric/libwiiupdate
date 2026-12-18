/* Shared between the library's source files; not part of the public API. */
#ifndef WIIUPDATE_INTERNAL_H
#define WIIUPDATE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include "wiiupdate.h"

/* devkitPro's libogc 3.x (the tuxedo runtime) rather than libogc2: the two differ in a
 * few calls and in the crash handler. The Makefile builds against whichever the
 * app's wii_rules selects, so this is decided by the headers found. */
#if defined(__has_include)
#if __has_include(<tuxedo/ppc/exception.h>)
#define WIIUPDATE_LIBOGC3 1
#endif
#endif

/* Receives body bytes as they arrive; return <0 to abort the transfer. */
typedef int (*wiiupdate_sink)(void *ctx, const unsigned char *data, size_t len);

/* HTTPS GET, following up to 5 redirects. on_length (may be NULL) is told the
 * body size (-1 if unknown) before the first sink call. Returns 0 when the
 * whole body of a 200 reply was delivered. */
int wiiupdate_http_get(const char *url, const char *accept, wiiupdate_sink sink, void (*on_length)(void *, long long),
                       void *ctx, volatile int *cancel);

/* HTTPS POST without redirects; see WIIUPDATE_HttpPost. */
int wiiupdate_http_post(const char *url, const char *content_type, const void *body, size_t body_len,
                        const char *user_agent, char **reply, size_t *reply_len, size_t max_reply,
                        volatile int *cancel);

/* Highest numbered non-prerelease tag in a /releases reply. */
int wiiupdate_newest_tag(const char *json, char *out, size_t out_len);

/* Download URL of the asset to install for release `tag`: an HBC .zip
 * (preferring names with "hbc"/"homebrew"/"wii"), else a .dol. */
extern const char *wiiupdate_asset_name;
int wiiupdate_release_asset(const char *json, const char *tag, char *out, size_t out_len);

/* Unpack an HBC zip into app_dir. Entries under ".../apps/<Name>/" land in
 * app_dir; anything outside that folder is skipped (a zip without an apps/
 * folder is unpacked as is). Every file is written to a temporary name first
 * and only renamed over the old one once all of them were written, so a
 * failure leaves the installed app untouched. progress gets bytes written so
 * far and the total. Files whose contents are unchanged are skipped; with
 * update_files (a NULL-terminated list of paths relative to app_dir), any
 * other file is only written when it does not exist yet. Returns 0 on
 * success; err gets a short reason. */
int wiiupdate_extract(const char *zip_path, const char *app_dir, const char *const *update_files,
                      void (*progress)(void *, unsigned long long, unsigned long long), void *ctx, char *err,
                      size_t err_len);

/* The "apps/<Name>" folder name inside an HBC zip, or "" if none. */
int wiiupdate_zip_app_name(const char *zip_path, char *out, size_t out_len);


/* Crash reports. A record is what the crash hook saves: fixed size and only
 * plain words, so it can be filled in and written from an exception. */
#define WIIUPDATE_CRASH_MAGIC  0x57554331u /* "WUC1" */
#define WIIUPDATE_CRASH_FRAMES 24
typedef struct {
    uint32_t magic, size;
    uint32_t exid, pc, lr, msr, cr, ctr, xer, dar, dsisr; /* exid: libogc2's EX_* */
    uint32_t gpr[32];
    uint32_t nframes, frames[WIIUPDATE_CRASH_FRAMES];
    char app[32], version[32];
    uint32_t check; /* of every word before it; a torn write fails it */
} wiiupdate_crash_record;

uint32_t wiiupdate_crash_check(const wiiupdate_crash_record *r);
int wiiupdate_crash_valid(const wiiupdate_crash_record *r);

/* The envelope (id line, type line, event line) for a record, as Sentry takes
 * it. No timestamp is set, so Sentry uses the arrival time (Wii clocks are
 * often wrong). Returns its length, or -1 when it does not fit or the record
 * is not valid. */
int wiiupdate_crash_envelope(const wiiupdate_crash_record *r, char *out, size_t cap);

/* "https://KEY@HOST/PROJECT" -> the envelope URL with the key in the query
 * string (the POST helper has no headers). Returns 0, or -1 for a DSN that
 * is not https or does not parse. */
int wiiupdate_crash_url(const char *dsn, char *out, size_t cap);

/* Folder of the running app (from SetAppPath), "" when unknown. */
const char *wiiupdate_app_dir(void);

/* Brings the network up (DHCP) if it is not already; 0 when it is. */
int wiiupdate_net_up(void);

/* Set by WIIUPDATE_CrashInit: asks the popup logic to show the crash prompt first
 * (returns 1 and fills *popup while it has something to show). */
extern int (*wiiupdate_crash_popup)(unsigned buttons_down, void *popup);

#endif
