/* libwiiupdate: check GitHub for a newer release of a Wii homebrew app, and
 * optionally install it over the running copy.
 *
 * The check runs on its own thread (network bring-up, HTTPS request to the
 * GitHub releases API, version comparison) so it never blocks the app.
 *
 * GUI apps:
 *
 *     WIIUPDATE_Start("quatric", "MyApp", "1.2.0");
 *     ...each frame...
 *     if (WIIUPDATE_TakeNotice()) show_popup(WIIUPDATE_Message());
 *
 * Text (console) apps, once at boot:
 *
 *     WIIUPDATE_CheckConsole("quatric", "MyApp", "1.2.0", NULL);
 *
 * which prints one line, lets B skip the check, and only stops to offer the
 * update when a newer version is out. Failures are silent apart from a short
 * "could not check" note; the app just carries on.
 *
 * Installing: call WIIUPDATE_SetAppPath(argv[0]) first so the update lands in
 * the app's own folder, then WIIUPDATE_Install() and poll
 * WIIUPDATE_InstallState() / WIIUPDATE_Progress(). The release's HBC zip is
 * streamed to the SD card, then unpacked over the app folder. Once it reports
 * WIIUPDATE_INSTALL_DONE the app should exit back to the loader.
 */
#ifndef WIIUPDATE_H
#define WIIUPDATE_H

#include <gctypes.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIIUPDATE_IDLE = 0,   /* WIIUPDATE_Start not called yet */
    WIIUPDATE_CHECKING,   /* thread running */
    WIIUPDATE_UP_TO_DATE, /* no release newer than the running version */
    WIIUPDATE_AVAILABLE,  /* WIIUPDATE_Latest() is newer */
    WIIUPDATE_FAILED,     /* no network, TLS or HTTP error, bad reply */
    WIIUPDATE_CANCELLED,  /* WIIUPDATE_Cancel was called */
    WIIUPDATE_UPDATED,    /* only from WIIUPDATE_CheckConsole: the update was
                             installed; exit to the loader */
} wiiupdate_state;

typedef enum {
    WIIUPDATE_INSTALL_IDLE = 0,
    WIIUPDATE_INSTALL_DOWNLOADING,
    WIIUPDATE_INSTALL_EXTRACTING,
    WIIUPDATE_INSTALL_DONE,   /* new files are in place */
    WIIUPDATE_INSTALL_FAILED, /* see WIIUPDATE_InstallError(); the old copy is untouched */
} wiiupdate_install_state;

/* Start a background check of github.com/<owner>/<repo>/releases against
 * current_version (e.g. "1.2.0" or "v1.2.0"). Brings the network up if the
 * app has not. Returns 0 when the thread started. Strings are copied. */
int WIIUPDATE_Start(const char *owner, const char *repo, const char *current_version);

wiiupdate_state WIIUPDATE_State(void);

/* Block until the check thread has finished (cancelled or not) or timeout_ms
 * passes (<0 waits forever). Call before the app brings up or shuts down the
 * network itself, so the two do not race. */
wiiupdate_state WIIUPDATE_Wait(int timeout_ms);

/* Stop caring about the result. The thread finishes in the background; its
 * result is discarded and the state becomes WIIUPDATE_CANCELLED. During an
 * install this stops the download, or the unpacking before any file of the
 * app is replaced. */
void WIIUPDATE_Cancel(void);

/* Returns 1 exactly once, the first time it is called after a newer release
 * was found. Meant for a GUI popup: poll it every frame. */
int WIIUPDATE_TakeNotice(void);

/* Newest release tag found, e.g. "v1.3.0" ("" until known). */
const char *WIIUPDATE_Latest(void);
/* The running version as passed to WIIUPDATE_Start. */
const char *WIIUPDATE_Current(void);
/* "github.com/<owner>/<repo>/releases" */
const char *WIIUPDATE_Url(void);
/* A short human-readable line for popups, e.g.
 * "Version v1.3.0 is available (you have 1.2.0)." */
const char *WIIUPDATE_Message(void);

/* Tell the library where the running app lives, e.g. argv[0] from main
 * ("sd:/apps/MyApp/boot.dol"). Without it, updates go to
 * sd:/apps/<folder named in the zip>/ (or usb:/apps/ when there is no SD card). */
void WIIUPDATE_SetAppPath(const char *argv0);

/* Limit which installed files an update may overwrite: a NULL-terminated
 * list of paths relative to the app folder, e.g.
 *     static const char *const files[] = { "boot.dol", "meta.xml", "icon.png", NULL };
 *     WIIUPDATE_SetUpdateFiles(files);
 * Listed files are replaced when the release has different contents; every
 * other file in the zip (assets such as sounds or images) is only written
 * when it is missing, so an update does not rewrite large asset folders.
 * The list is not copied and must stay valid. Without it (or with NULL) every
 * file in the zip may be replaced. Either way files that are already
 * identical are skipped. */
void WIIUPDATE_SetUpdateFiles(const char *const *files);

/* When one repository releases several apps, only install the release asset
 * whose file name contains `word` (case-insensitive), e.g. "SheepShaver" for
 * SheepShaverWii-1.2.0-hbc.zip next to OtherAppWii-1.2.0-hbc.zip. Call before
 * WIIUPDATE_Start. The string is not copied and must stay valid. NULL or ""
 * (the default) considers every asset. */
void WIIUPDATE_SetAssetName(const char *word);

/* 1 when an update was found and its release has an installable asset (an
 * HBC .zip, or a .dol). */
int WIIUPDATE_CanInstall(void);

/* Download and install the update on a background thread. Brings up libfat
 * (fatInitDefault) if the app has not mounted its storage. WIIUPDATE_Cancel
 * stops the download; unpacking is not interrupted. Returns 0 if started. */
int WIIUPDATE_Install(void);

wiiupdate_install_state WIIUPDATE_InstallState(void);
/* 0-100 over download and unpacking. */
int WIIUPDATE_Progress(void);
/* Why the install failed, e.g. "download failed" ("" otherwise). */
const char *WIIUPDATE_InstallError(void);
/* The folder the update was installed to. */
const char *WIIUPDATE_InstallDir(void);

/* Ready-made popup logic for GUI apps. Call once per frame with the
 * WPAD_BUTTON_* bits pressed this frame; while it returns OPEN, draw a box
 * from *popup and keep the buttons away from the app. A installs (or closes
 * the popup when there is nothing to install), B closes it or cancels the
 * download. EXIT means the update is installed and the user pressed A: leave
 * the app the way it normally exits to the loader. */
enum { WIIUPDATE_POPUP_CLOSED = 0, WIIUPDATE_POPUP_OPEN, WIIUPDATE_POPUP_EXIT };
typedef struct {
    const char *title;  /* "Update available", "Updating...", "Updated", "Update failed" */
    char text[160];     /* e.g. "Version v1.3.0 is available (you have v1.2.0)." */
    const char *detail; /* a second line (the releases URL) or "" */
    const char *hint;   /* buttons, e.g. "A: Update now    B: Later", or "" */
    int progress;       /* 0-100 while updating (draw a bar), else -1 */
} wiiupdate_popup;
int WIIUPDATE_Popup(u32 buttons_down, wiiupdate_popup *popup);

/* One HTTPS POST, for an app that talks to a web API of its own with the
 * library's TLS (no second copy of mbedTLS needed). Blocks; safe to call
 * while an update check runs. The network must be up already. body
 * (body_len bytes, content_type e.g. "application/json") goes to url
 * ("https://host/path", port 443); redirects are not followed. The reply's
 * body, whatever its status, comes back in *reply: NUL-terminated, free()
 * it. Replies over max_reply bytes (0 = 1 MiB) fail. user_agent may be NULL.
 * *cancel (may be NULL) going non-zero stops the request. Returns the HTTP
 * status, or -1 when no complete reply came (network, DNS, TLS, cancel).
 * Servers are checked against the bundled roots (Let's Encrypt / ISRG,
 * DigiCert, Sectigo / USERTrust). */
int WIIUPDATE_HttpPost(const char *url, const char *content_type, const void *body, size_t body_len,
                       const char *user_agent, char **reply, size_t *reply_len, size_t max_reply, volatile int *cancel);

/* Crash reports to Sentry, off until an app turns them on (so it can offer the
 * choice). CrashInit hooks the crash handler of libogc2 or libogc 3.x: when the app crashes it
 * saves a small record (registers and call stack, no files or names) to `path`
 * (NULL: crash.bin in the app's folder, so call WIIUPDATE_SetAppPath first)
 * and then lets the normal crash screen run. Nothing is sent from the crash
 * itself; that needs the network, which is not usable by then. On a later run,
 * once the network is up, WIIUPDATE_CrashSend posts the saved record to the
 * DSN ("https://KEY@HOST/PROJECT") and removes it. CrashInit returns 0, or -1
 * for a bad DSN, no place to save, or a libogc2 whose handler it cannot hook.
 * CrashPending tells whether a record from an earlier crash is waiting.
 * CrashSend returns 0 when there was nothing to send, else the HTTP status (-1:
 * no reply; the record is kept and the next run tries again). The report
 * carries the app name, version, exception, registers and call-stack addresses;
 * Sentry also sees the sender's IP address unless the project is set to drop it.
 * CrashDiscard deletes a waiting record; CrashStop removes the hook. After a
 * successful CrashInit, WIIUPDATE_Popup asks about a waiting record before it
 * shows any update (A sends it, B discards it), sends on a thread of its own and
 * brings the network up itself, so a GUI app that already draws the popup needs
 * nothing more. CrashSend also brings the network up if it is not. */
int WIIUPDATE_CrashInit(const char *app, const char *version, const char *dsn, const char *path);
void WIIUPDATE_CrashStop(void);
int WIIUPDATE_CrashPending(void);
int WIIUPDATE_CrashSend(void);
void WIIUPDATE_CrashDiscard(void);

/* Compare two version strings numerically ("v1.10" > "1.9.2"). Leading text
 * before the first digit is skipped. Returns <0, 0 or >0. */
int WIIUPDATE_CompareVersions(const char *a, const char *b);

/* Console helper for text-mode apps: prints "Checking for updates..." on the
 * current console, waits for the check while polling buttons, and returns
 * the final state. buttons_down returns WPAD_BUTTON_* bits pressed this frame
 * (e.g. a wrapper around INPUT_Update/INPUT_ButtonsDown); pass NULL to have
 * the library scan Wii Remotes and GameCube pads itself. B skips the check.
 * When an update is available it offers "A: update now, B: later" (later is
 * picked after 20 seconds). Returns WIIUPDATE_UPDATED once a new version was
 * installed and the user pressed A; the app should then exit to the loader. */
wiiupdate_state WIIUPDATE_CheckConsole(const char *owner, const char *repo, const char *current_version,
                                       u32 (*buttons_down)(void));

/* Console counterpart of the crash prompt in WIIUPDATE_Popup, for text-mode apps: when a
 * crash report is waiting (after WIIUPDATE_CrashInit) it asks "A: Send / B: Don't send"
 * on the current console. B discards the report; no answer within 20 seconds keeps it for
 * the next start. Returns 1 when it was sent. buttons_down as for WIIUPDATE_CheckConsole.
 * Call it before WIIUPDATE_CheckConsole. */
int WIIUPDATE_CrashConsole(u32 (*buttons_down)(void));

/* A plain HTTPS GET for the app's own downloads (another project's latest release, say), following
 * redirects, with the library's certificates. Blocking: call it from the app's thread, and not while a
 * check or install runs (WIIUPDATE_Wait first). The network must be up. The body goes to the file `path`
 * when it is set (deleted again on failure), else to *data: malloc'd, NUL-terminated, at most `max`
 * bytes (free it), its length in *len (may be NULL). progress (may be NULL) gets the bytes so far and the total (-1
 * when unknown); a nonzero return stops the transfer. Returns 0 when the whole body of a 200 reply arrived. */
int WIIUPDATE_Get(const char *url, const char *accept, const char *path, char **data, size_t *len, size_t max,
                  int (*progress)(void *ctx, long long done, long long total), void *ctx);

/* The User-Agent the library's GET requests send (the update check's and WIIUPDATE_Get's), e.g.
 * "MyApp/1.2 ( https://github.com/me/MyApp )": some services, MusicBrainz among them, ask for the
 * app's name and a contact. NULL or "" goes back to "libwiiupdate/1.1". Set it before the check starts. */
void WIIUPDATE_SetUserAgent(const char *user_agent);

/* SHA-256 of a buffer, to check a download against a release's SHA256SUMS. */
void WIIUPDATE_Sha256(const void *data, size_t len, unsigned char out[32]);

#ifdef __cplusplus
}
#endif

#endif
