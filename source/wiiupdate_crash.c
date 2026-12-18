/* Crash reports: a hook on libogc2's crash handler that saves what its crash
 * screen shows, and a sender that posts it to Sentry on a later run.
 *
 * Nothing is sent from the exception: the network stack needs the scheduler and
 * interrupts, which a crash has already lost (a connect from the handler never
 * returns). The hook only writes a small file; the next run sends it. */
#include "wiiupdate_internal.h"
#include <gccore.h>
#include <ogc/cache.h>
#include <ogc/lwp.h>
#include <ogc/machine/processor.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* libogc2 sends every exception without a handler of its own to the assembly
 * default_exceptionhandler, which saves the context, calls the C function
 * below with it, then restores the context and returns from the exception. */
extern void default_exceptionhandler(void);
extern void c_default_exceptionhandler(frame_context *ctx);

static wiiupdate_crash_record rec; /* static: the hook cannot allocate */
static char crash_path[256], crash_dsn[256];
static uint32_t *patch_at, patch_orig; /* the call to the C handler, and what it was */
static volatile int busy;
static volatile int written; /* lets a debugger see the write finished */

static int sane(uint32_t p)
{
    return (p >= 0x80000020u && p < 0x81800000u) || (p >= 0x90000000u && p < 0x94000000u);
}

/* Taking the exception to ordinary code. Writing the file needs libfat, whose
 * SD access goes through IOS and the scheduler; inside the exception both are
 * dead (a write from there never finishes). The handler may return though, and
 * then the saved context is resumed, so the hook points that context at
 * wiiupdate_crash_trampoline: it switches to a fresh stack and calls
 * crash_recover, with interrupts as they were. From there the thread is a
 * normal one again: it starts the crash screen in a second thread (so the
 * screen shows even if the write stalls), then writes the file. */
#define RECOVER_STACK (16 * 1024)
#define PANIC_STACK   (32 * 1024)
uint8_t wiiupdate_crash_stack[RECOVER_STACK] __attribute__((aligned(32)));
static uint8_t panic_stack[PANIC_STACK] __attribute__((aligned(32)));
static frame_context saved_ctx;

void wiiupdate_crash_trampoline(void);
__asm__(".text\n"
        ".globl wiiupdate_crash_trampoline\n"
        "wiiupdate_crash_trampoline:\n"
        "  lis 1, (wiiupdate_crash_stack + 16384 - 32)@ha\n"
        "  addi 1, 1, (wiiupdate_crash_stack + 16384 - 32)@l\n"
        "  li 0, 0\n"
        "  stw 0, 0(1)\n" /* end of the back chain */
        "  b wiiupdate_crash_recover\n");

static void *panic_thread(void *arg)
{
    (void)arg;
    c_default_exceptionhandler(&saved_ctx); /* the normal crash screen; does not return */
    for (;;)
        usleep(100000);
    return NULL;
}

void wiiupdate_crash_recover(void);
void wiiupdate_crash_recover(void)
{
    lwp_t th;
    LWP_CreateThread(&th, panic_thread, NULL, panic_stack, PANIC_STACK, 64);

    FILE *f = fopen(crash_path, "wb");
    if (f) {
        fwrite(&rec, sizeof rec, 1, f);
        fclose(f);
    }
    written = 1;
    for (;;)
        usleep(100000);
}

static void crash_hook(frame_context *ctx)
{
    rec.exid = ctx->nExcept;
    rec.pc = ctx->srr0;
    rec.lr = ctx->lr;
    rec.msr = ctx->srr1;
    rec.cr = ctx->cr;
    rec.ctr = ctx->ctr;
    rec.xer = ctx->xer;
    rec.dar = mfspr(19);
    rec.dsisr = mfspr(18);
    memcpy(rec.gpr, ctx->gpr, sizeof rec.gpr);

    /* EABI: 0(sp) is the caller's frame and 4(caller's frame) holds the LR this
     * function saved. A leaf has no frame yet, so LR is its first return address. */
    rec.nframes = 0;
    rec.frames[rec.nframes++] = ctx->srr0;
    if (sane(ctx->lr)) rec.frames[rec.nframes++] = ctx->lr;
    uint32_t sp = ctx->gpr[1];
    while (rec.nframes < WIIUPDATE_CRASH_FRAMES && sane(sp)) {
        uint32_t fp = *(uint32_t *)sp;
        if (!sane(fp) || fp <= sp) break;
        uint32_t ret = ((uint32_t *)fp)[1];
        if (sane(ret)) rec.frames[rec.nframes++] = ret;
        sp = fp;
    }

    rec.magic = WIIUPDATE_CRASH_MAGIC;
    rec.size = sizeof rec;
    rec.check = wiiupdate_crash_check(&rec);

    /* Only a fault in an ordinary thread (interrupts were on) can be resumed into
     * working code; a fault in an interrupt handler or with the scheduler locked
     * cannot, so there the normal crash screen runs at once. A fault inside the
     * recovery itself does the same. */
    if (!(ctx->srr1 & 0x8000u) || busy) c_default_exceptionhandler(ctx);
    busy = 1;

    saved_ctx = *ctx;
    ctx->srr0 = (uint32_t)wiiupdate_crash_trampoline;
}

/* Points the C-handler call inside default_exceptionhandler at crash_hook. The
 * call is found by decoding the first branch-and-link whose target is
 * c_default_exceptionhandler; if the code looks different, nothing is hooked. */
static int install_hook(void)
{
    if (patch_at) return 0;
    uint32_t *code = (uint32_t *)(void *)default_exceptionhandler;
    for (int i = 0; i < 64; i++) {
        uint32_t w = code[i];
        if ((w & 0xFC000003u) != 0x48000001u) /* bl */
            continue;
        int32_t off = (int32_t)((w & 0x03FFFFFCu) << 6) >> 6;
        if ((uint32_t)(code + i) + (uint32_t)off != (uint32_t)c_default_exceptionhandler) continue;
        int32_t to = (int32_t)((uint32_t)crash_hook - (uint32_t)(code + i));
        if (to < -0x2000000 || to >= 0x2000000) return -1;
        patch_at = code + i;
        patch_orig = w;
        *patch_at = 0x48000001u | ((uint32_t)to & 0x03FFFFFCu);
        DCFlushRange(patch_at, 4);
        ICInvalidateRange(patch_at, 4);
        return 0;
    }
    return -1;
}

int WIIUPDATE_CrashInit(const char *app, const char *version, const char *dsn, const char *path)
{
    char url[320];
    if (!app || !version || wiiupdate_crash_url(dsn, url, sizeof url) < 0) return -1;
    if (path && path[0])
        snprintf(crash_path, sizeof crash_path, "%s", path);
    else if (wiiupdate_app_dir()[0])
        snprintf(crash_path, sizeof crash_path, "%s/crash.bin", wiiupdate_app_dir());
    else
        return -1;
    snprintf(crash_dsn, sizeof crash_dsn, "%s", dsn);

    memset(&rec, 0, sizeof rec);
    snprintf(rec.app, sizeof rec.app, "%s", app);
    snprintf(rec.version, sizeof rec.version, "%s", version);
    return install_hook();
}

void WIIUPDATE_CrashStop(void)
{
    if (!patch_at) return;
    *patch_at = patch_orig;
    DCFlushRange(patch_at, 4);
    ICInvalidateRange(patch_at, 4);
    patch_at = NULL;
}

/* Reads the saved record; 1 when there is a whole one. A damaged file is removed. */
static int load(wiiupdate_crash_record *out)
{
    if (!crash_path[0]) return 0;
    FILE *f = fopen(crash_path, "rb");
    if (!f) return 0;
    size_t got = fread(out, 1, sizeof *out, f);
    fclose(f);
    if (got == sizeof *out && wiiupdate_crash_valid(out)) return 1;
    unlink(crash_path);
    return 0;
}

int WIIUPDATE_CrashPending(void)
{
    static wiiupdate_crash_record tmp;
    return load(&tmp);
}

void WIIUPDATE_CrashDiscard(void)
{
    if (crash_path[0]) unlink(crash_path);
}

int WIIUPDATE_CrashSend(void)
{
    static wiiupdate_crash_record saved;
    if (!load(&saved)) return 0;

    char url[320];
    if (wiiupdate_crash_url(crash_dsn, url, sizeof url) < 0) return -1;
    char *body = malloc(8192);
    if (!body) return -1;
    int len = wiiupdate_crash_envelope(&saved, body, 8192);
    if (len < 0) {
        free(body);
        unlink(crash_path);
        return -1;
    }

    char *reply = NULL;
    size_t reply_len = 0;
    int status = WIIUPDATE_HttpPost(url, "application/x-sentry-envelope", body, (size_t)len, "libwiiupdate", &reply,
                                    &reply_len, 4096, NULL);
    free(reply);
    free(body);
    /* Sent, or refused for good (a wrong DSN or a bad event will not get better): drop it.
     * No reply, a busy server (429) or a server error: keep it for the next run. */
    if ((status >= 200 && status < 300) || (status >= 400 && status < 500 && status != 429)) unlink(crash_path);
    return status;
}
