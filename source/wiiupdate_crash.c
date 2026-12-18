/* Crash reports: a hook on the crash handler of libogc2 or libogc 3.x that saves
 * what its crash screen shows, and a sender that posts it to Sentry on a later run.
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
#include <malloc.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

static wiiupdate_crash_record rec; /* static: the hook cannot allocate */
static char crash_path[256], crash_dsn[256];
static volatile int busy;
static volatile int written; /* lets a debugger see the write finished */

static int sane(uint32_t p)
{
    return (p >= 0x80000020u && p < 0x81800000u) || (p >= 0x90000000u && p < 0x94000000u);
}

/* Taking the exception to ordinary code. Writing the file needs libfat, whose
 * SD access goes through IOS and the scheduler; inside the exception both are
 * dead (a write from there never finishes). The handler may return though, and
 * then the saved context is resumed, so the hook points that context at code that
 * runs on a fresh stack, with interrupts as they were. From there the thread is a
 * normal one again: it starts the crash screen in a second thread (so the screen
 * shows even if the write stalls), then writes the file. */
#define RECOVER_STACK (16 * 1024)
#define PANIC_STACK   (32 * 1024)
uint8_t wiiupdate_crash_stack[RECOVER_STACK] __attribute__((aligned(32)));
static uint8_t panic_stack[PANIC_STACK] __attribute__((aligned(32)));

/* Fills the record from the registers of the fault: its call stack is the faulting
 * address, then the link register, then the saved return addresses up the back chain. */
static void fill_record(unsigned exid, uint32_t pc, uint32_t lr, uint32_t msr, uint32_t cr, uint32_t ctr, uint32_t xer,
                        const uint32_t *gpr)
{
    rec.exid = exid;
    rec.pc = pc;
    rec.lr = lr;
    rec.msr = msr;
    rec.cr = cr;
    rec.ctr = ctr;
    rec.xer = xer;
    rec.dar = mfspr(19);
    rec.dsisr = mfspr(18);
    memcpy(rec.gpr, gpr, sizeof rec.gpr);

    /* EABI: 0(sp) is the caller's frame and 4(caller's frame) holds the LR this
     * function saved. A leaf has no frame yet, so LR is its first return address. */
    rec.nframes = 0;
    rec.frames[rec.nframes++] = pc;
    if (sane(lr)) rec.frames[rec.nframes++] = lr;
    uint32_t sp = gpr[1];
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
}

/* The recovered thread's job, common to both runtimes. */
static void write_record(void)
{
    FILE *f = fopen(crash_path, "wb");
    if (f) {
        fwrite(&rec, sizeof rec, 1, f);
        fclose(f);
    }
    written = 1;
    for (;;)
        usleep(100000);
}

#ifdef WIIUPDATE_LIBOGC3

/* libogc 3.x (devkitPro's tuxedo runtime) keeps a panic function pointer, called
 * with the exception number and the saved context; if it returns, that context
 * is resumed. */
#include <tuxedo/ppc/exception.h>

static PPCExcptPanicFn prev_panic;
static int hooked;
static PPCContext saved_ctx; /* a full copy: the crash screen reads it later, from another thread */
static unsigned saved_exid;

static void *panic_thread(void *arg)
{
    (void)arg;
    if (prev_panic) prev_panic(saved_exid, &saved_ctx);
    for (;;)
        usleep(100000);
    return NULL;
}

static void recover(void)
{
    lwp_t th;
    LWP_CreateThread(&th, panic_thread, NULL, panic_stack, PANIC_STACK, 64);
    write_record();
}

static void crash_hook(unsigned exid, PPCContext *ctx)
{
    fill_record(exid, ctx->pc, ctx->lr, ctx->msr, ctx->cr, ctx->ctr, ctx->xer, ctx->gpr);

    /* Only a fault in an ordinary thread (interrupts were on) can be resumed into
     * working code; a fault in an interrupt handler or with the scheduler locked
     * cannot, so there the normal crash screen runs at once. A fault inside the
     * recovery itself does the same. */
    if (!(ctx->msr & 0x8000u) || busy) {
        if (prev_panic) prev_panic(exid, ctx);
        for (;;)
            ;
    }
    busy = 1;

    saved_exid = exid;
    saved_ctx = *ctx;
    ctx->pc = (uint32_t)recover;
    ctx->gpr[1] = ((uint32_t)wiiupdate_crash_stack + RECOVER_STACK - 32) & ~15u;
    *(uint32_t *)ctx->gpr[1] = 0; /* end of the back chain */
    ctx->lr = 0;
}

static int install_hook(void)
{
    if (!hooked) {
        prev_panic = PPCExcptCurPanicFn;
        PPCExcptCurPanicFn = crash_hook;
        hooked = 1;
    }
    return 0;
}

static void remove_hook(void)
{
    if (hooked && PPCExcptCurPanicFn == crash_hook) PPCExcptCurPanicFn = prev_panic;
    hooked = 0;
}

#else /* libogc2 */

/* libogc2 sends every exception without a handler of its own to the assembly
 * default_exceptionhandler, which saves the context, calls the C function
 * below with it, then restores the context and returns from the exception. */
extern void default_exceptionhandler(void);
extern void c_default_exceptionhandler(frame_context *ctx);

static uint32_t *patch_at, patch_orig; /* the call to the C handler, and what it was */
static frame_context saved_ctx;

/* Switches to the recovery stack, then goes on as a normal function. */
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
    write_record();
}

static void crash_hook(frame_context *ctx)
{
    fill_record(ctx->nExcept, ctx->srr0, ctx->lr, ctx->srr1, ctx->cr, ctx->ctr, ctx->xer, ctx->gpr);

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

static void remove_hook(void)
{
    if (!patch_at) return;
    *patch_at = patch_orig;
    DCFlushRange(patch_at, 4);
    ICInvalidateRange(patch_at, 4);
    patch_at = NULL;
}

#endif

/* The prompt for GUI apps that draw WIIUPDATE_Popup: "send the crash report?", the send on a
 * thread of its own (the network and TLS take seconds), then what came of it. */
#define SEND_STACK (128 * 1024)
enum { CP_UNCHECKED, CP_ASK, CP_SENDING, CP_SENT, CP_FAILED, CP_REFUSED, CP_DONE };
static int cp_state;
static volatile int send_running, send_status;
static lwp_t send_thread_id;
static void *send_stack;
static char cp_text[160];

static void *send_thread(void *arg)
{
    (void)arg;
    send_status = WIIUPDATE_CrashSend();
    send_running = 0;
    return NULL;
}

static int crash_popup(unsigned down, void *vp)
{
    wiiupdate_popup *p = vp;
    int a = (down & WPAD_BUTTON_A) != 0, b = (down & WPAD_BUTTON_B) != 0;

    if (cp_state == CP_UNCHECKED) cp_state = WIIUPDATE_CrashPending() ? CP_ASK : CP_DONE;
    if (cp_state == CP_DONE) return 0;

    if (cp_state == CP_ASK) {
        if (a) {
            send_stack = memalign(32, SEND_STACK);
            send_running = 1;
            if (send_stack && LWP_CreateThread(&send_thread_id, send_thread, NULL, send_stack, SEND_STACK, 40) >= 0) {
                cp_state = CP_SENDING;
            } else {
                send_running = 0;
                free(send_stack);
                send_stack = NULL;
                cp_state = CP_FAILED;
            }
        } else if (b) {
            WIIUPDATE_CrashDiscard();
            cp_state = CP_DONE;
            return 0;
        }
    } else if (cp_state == CP_SENDING) {
        if (!send_running) {
            LWP_JoinThread(send_thread_id, NULL);
            free(send_stack);
            send_stack = NULL;
            int st = send_status;
            cp_state = (st >= 200 && st < 300) || st == 0
                           ? CP_SENT
                           : (st >= 400 && st < 500 && st != 429 ? CP_REFUSED : CP_FAILED);
        }
    } else if (a || b) {
        cp_state = CP_DONE;
        return 0;
    }

    p->progress = -1;
    p->detail = "";
    switch (cp_state) {
    case CP_ASK:
        p->title = "Crash report";
        snprintf(cp_text, sizeof cp_text, "%s crashed last time. Send a report to help fix it?", rec.app);
        snprintf(p->text, sizeof p->text, "%s", cp_text);
        p->detail = "It has the error, the call stack and your IP address. No files or names.";
        p->hint = "A: Send    B: Don't send";
        break;
    case CP_SENDING:
        p->title = "Crash report";
        snprintf(p->text, sizeof p->text, "Sending...");
        p->hint = "";
        break;
    case CP_SENT:
        p->title = "Crash report";
        snprintf(p->text, sizeof p->text, "Sent. Thank you.");
        p->hint = "Press A to continue";
        break;
    case CP_REFUSED:
        p->title = "Crash report";
        snprintf(p->text, sizeof p->text, "The report was refused, so it was dropped.");
        p->hint = "Press A to continue";
        break;
    default:
        p->title = "Crash report";
        snprintf(p->text, sizeof p->text, "Could not send it. You will be asked again next start.");
        p->hint = "Press A to continue";
        break;
    }
    return 1;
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
    wiiupdate_crash_popup = crash_popup;
    cp_state = CP_UNCHECKED;
    return install_hook();
}

void WIIUPDATE_CrashStop(void)
{
    remove_hook();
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
    wiiupdate_net_up(); /* a no-op when it is up; may take a few seconds when it is not */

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
