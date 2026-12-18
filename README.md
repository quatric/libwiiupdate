# libwiiupdate

Checks GitHub for a newer release of a Wii homebrew app and can install it in
place, built on libogc2.

- Runs on its own thread: brings the network up, asks the GitHub releases API
  over HTTPS and compares the newest release tag with the running version
- Ships its own small mbedTLS (TLS 1.2, certificate chain and host name
  verified against the bundled roots; dates are not checked since many Wii
  clocks are wrong). Its symbols are renamed inside the archive, so apps that
  link their own mbedTLS are unaffected
- Picks the highest numbered, non-prerelease tag, so rolling tags such as
  `latest` are ignored
- Failures are quiet: no network or no reply just means no notice
- Updates in place: downloads the release's Homebrew Channel zip (streamed to
  the SD card, so size does not matter), then unpacks its `apps/<Name>/` folder
  over the running app's folder. Every file is written under a temporary name
  first, so a failed download or unpack leaves the installed copy untouched

## Build

Requires devkitPro with devkitPPC and libogc2. An app on devkitPro's libogc 3.x builds it
from its own Makefile with `$(MAKE) -C libwiiupdate`: the `LIBOGC_INC` that
its `wii_rules` exports is passed down, so the library is built against the libogc the app links.

```sh
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
make            # produces lib/libwiiupdate.a
make install    # copies into $DEVKITPRO/portlibs/ppc
```

## Usage

### Text (console) apps

Once at boot, after the console and controllers are up:

```c
#include <wiiupdate.h>

WIIUPDATE_CheckConsole("quatric", "MyApp", APP_VERSION, NULL);
```

It prints `Checking for updates (B to skip)...` followed by `up to date.`,
`skipped.` or `could not check.` and returns. Only when a newer release exists
does it stop and offer `A: Update now    B: Later` (later after 20 seconds).
Updating shows a progress bar (B cancels the download), then
`Updated to v1.3.0. Press A to return to the loader.` and returns
`WIIUPDATE_UPDATED`, at which point the app should exit the way it normally
does:

```c
int main(int argc, char **argv)
{
    ...
    WIIUPDATE_SetAppPath(argc > 0 ? argv[0] : NULL);
    if (WIIUPDATE_CheckConsole("quatric", "MyApp", APP_VERSION, NULL) == WIIUPDATE_UPDATED)
        return 0;
```

The last argument returns the `WPAD_BUTTON_*` bits pressed this frame. With
`NULL` the library scans Wii Remotes, Classic Controllers and GameCube pads
itself; apps on [libwiiinput](https://github.com/quatric/libwiiinput) pass a small wrapper instead:

```c
static u32 buttons(void) { INPUT_Update(); return INPUT_ButtonsDown(); }
WIIUPDATE_CheckConsole("quatric", "MyApp", APP_VERSION, buttons);
```

### GUI apps

Start the check at launch and show a popup when it finds something:

```c
WIIUPDATE_SetAppPath(argc > 0 ? argv[0] : NULL);
WIIUPDATE_Start("quatric", "MyApp", APP_VERSION);

while (running) {
    if (WIIUPDATE_TakeNotice()) popup_open = true;  /* true once */
    if (popup_open) {
        draw_box(WIIUPDATE_Message());              /* "Version v1.3.0 is available (you have v1.2.0)." */
        switch (WIIUPDATE_InstallState()) {
        case WIIUPDATE_INSTALL_IDLE:
            draw_text(WIIUPDATE_CanInstall() ? "A: Update now   B: Later" : WIIUPDATE_Url());
            if ((buttons_down & WPAD_BUTTON_A) && WIIUPDATE_CanInstall()) WIIUPDATE_Install();
            else if (buttons_down & (WPAD_BUTTON_A | WPAD_BUTTON_B)) popup_open = false;
            break;
        case WIIUPDATE_INSTALL_DOWNLOADING:
        case WIIUPDATE_INSTALL_EXTRACTING:
            draw_progress(WIIUPDATE_Progress());    /* 0-100 */
            if (buttons_down & WPAD_BUTTON_B) WIIUPDATE_Cancel();
            break;
        case WIIUPDATE_INSTALL_DONE:
            draw_text("Updated. Press A to return to the loader.");
            if (buttons_down & WPAD_BUTTON_A) running = false;
            break;
        case WIIUPDATE_INSTALL_FAILED:
            draw_text(WIIUPDATE_InstallError());    /* "download failed", ... */
            if (buttons_down & (WPAD_BUTTON_A | WPAD_BUTTON_B)) popup_open = false;
            break;
        }
    }
}
```

Or let the library run that state machine and only draw the box:

```c
wiiupdate_popup pop;
int st = WIIUPDATE_Popup(buttons_down, &pop);
if (st == WIIUPDATE_POPUP_EXIT) running = false;   /* installed, back to the loader */
else if (st == WIIUPDATE_POPUP_OPEN) {
    buttons_down = 0;                              /* the popup has the controls */
    draw_box(pop.title, pop.text, pop.detail, pop.hint);
    if (pop.progress >= 0) draw_progress(pop.progress);
}
```

### Installing

`WIIUPDATE_Install()` picks the release's `.zip` asset (names containing
`hbc`, `homebrew` or `wii` win when there are several), or a `.dol` if there is
no zip. Zips for the Wii U (`wiiu`, `wup` or `aroma` in the name, as
[libwiiuupdate](https://github.com/quatric/libwiiuupdate) picks them) are never
installed, so one release can carry both builds. It needs the app's storage mounted through libfat; if the app has not
called `fatInitDefault()` the library does, provided the app links `-lfat`.

The target folder is the folder of `argv[0]` as given to
`WIIUPDATE_SetAppPath` (the Homebrew Channel passes e.g.
`sd:/apps/MyApp/boot.dol`). Without it, the zip's own `apps/<Name>/` folder on
`sd:` (or `usb:` when there is no SD card) is used. Files in the app folder
that the zip does not contain, such as saved settings, are left alone, and
files that are already identical are not rewritten.

Apps with large asset folders can limit what an update overwrites:

```c
static const char *const files[] = { "boot.dol", "meta.xml", "icon.png", NULL };
WIIUPDATE_SetUpdateFiles(files);
```

The listed files are replaced when they changed; every other file in the zip
is only written when it is missing from the SD card.

A repository that releases several apps tells each one which asset is its
own: `WIIUPDATE_SetAssetName("SheepShaver")` only installs assets whose file
name contains that word (case-insensitive).

### Other calls

* `WIIUPDATE_State()`: `CHECKING`, `UP_TO_DATE`, `AVAILABLE`, `FAILED` or `CANCELLED`.
* `WIIUPDATE_Wait(ms)`: block until the check is done. Apps that bring up the
  network themselves should call this first so the two do not race.
* `WIIUPDATE_Cancel()`: drop the result; the thread winds down by itself.
* `WIIUPDATE_Latest()`, `WIIUPDATE_Current()`, `WIIUPDATE_CompareVersions(a, b)`.
* `WIIUPDATE_InstallDir()`: the folder the update went to.
* `WIIUPDATE_HttpPost(url, content_type, body, len, user_agent, &reply, &reply_len, max, cancel)`:
  one HTTPS POST with the library's TLS, for an app's own web API (no second mbedTLS).
  Returns the HTTP status (the reply body comes back whatever it is; `free()` it) or -1.
  Each request has its own TLS state, so it can run while an update check does.
* `WIIUPDATE_Get(url, accept, path, &data, &len, max, progress, ctx)`: a plain HTTPS GET
  (redirects followed) for the app's own downloads, such as another project's
  latest release: to a file, or into memory. Blocking; call it after
  `WIIUPDATE_Wait`, with the network up.
* `WIIUPDATE_SetUserAgent(ua)`: the User-Agent for the check's and `WIIUPDATE_Get`'s
  requests, such as `"MyApp/1.2 ( https://github.com/me/MyApp )"`, for services that ask
  for one (MusicBrainz does). The default is `libwiiupdate/1.1`.
* `WIIUPDATE_Sha256(data, len, out)`: to check such a download against a
  release's `SHA256SUMS`.

### Crash reports (Sentry)

Off until the app turns it on, so it can be an opt-in setting:

```c
WIIUPDATE_SetAppPath(argv[0]);
WIIUPDATE_CrashInit("MyApp", APP_VERSION, "https://KEY@HOST/PROJECT", NULL);
...
/* later, with the network up (for example once the update check has finished) */
if (WIIUPDATE_CrashPending()) WIIUPDATE_CrashSend();
```

`WIIUPDATE_CrashInit` hooks the crash handler of libogc2 or libogc 3.x. When the app crashes, the
hook saves a small record (exception, registers, call-stack addresses, app name
and version) to `crash.bin` in the app's folder (or the path you pass), then
shows the normal crash screen. Nothing is sent from the crash itself: the
network stack needs the scheduler and interrupts, and a connect from inside the
handler never returns. The next run posts the saved record with the library's
TLS and deletes it on success (a failed send keeps it for the next run).

Writing the file needs libfat, which does not work inside the exception either,
so the hook resumes the crashed thread in a small recovery function on a fresh
stack (the exception handler may return), and starts the crash screen in a
second thread, so the screen still shows if the write stalls. A fault in an
interrupt handler, or inside the recovery itself, skips the file and goes
straight to the crash screen. On libogc 3.x the hook is its panic function
pointer; on libogc2 it is installed by redirecting the call to
`c_default_exceptionhandler`, and if that code does not look as expected
`WIIUPDATE_CrashInit` returns -1 and nothing is changed.

A GUI app that already draws `WIIUPDATE_Popup` needs nothing more than the
`WIIUPDATE_CrashInit` call: once it has succeeded, the popup asks "send the crash
report?" first (A sends it on a thread of its own, B discards it), then goes on
to the update popup. A text-mode app calls `WIIUPDATE_CrashConsole(NULL)` before `WIIUPDATE_CheckConsole`. Other apps ask in
their own way, then call `WIIUPDATE_CrashSend` or `WIIUPDATE_CrashDiscard`.

Reports have addresses only; to get function names, upload the app's ELF to the
Sentry project. Sentry also sees the sender's IP address unless the project is
set to not store it.

### Using it from an app

Add it as a git submodule, build it before the app and link it:

```sh
git submodule add https://github.com/quatric/libwiiupdate.git libwiiupdate
```

```make
LIBS    := -lwiiupdate $(LIBS)        # ahead of -lfat -lwiiuse -lbte -logc
LIBDIRS += $(CURDIR)/libwiiupdate     # include/ and lib/

# after the $(BUILD) rule, so it stays the default goal
$(BUILD): libwiiupdate-lib
.PHONY: libwiiupdate-lib
libwiiupdate-lib:
	@$(MAKE) --no-print-directory -C libwiiupdate
```

The library builds from its own sources (mbedTLS and miniz are vendored), so CI needs
nothing beyond devkitPPC and `submodules: true` on checkout.

See `example/main.c` for a complete program.

## Tests

`tests/host_test.c` checks version comparison, release and asset parsing and
zip unpacking on a desktop; `build/host_check` runs the whole network path
against plain sockets for an end-to-end run against GitHub, and with an app
path also downloads and installs the update there:

```sh
make -f tests/Makefile.host
./build/host_test
./build/host_check quatric GodModeWii 0.1.0
./build/host_check quatric GodModeWii 0.1.0 build/sd/apps/GodModeWii/boot.dol
```

`make -C example` builds a small test program; `make -C example AUTO=1` presses
A by itself, for unattended runs in Dolphin.

## Root certificates

`source/wiiupdate_certs.h` is generated from the Mozilla CA bundle:

```sh
curl -sSLf -o cacert.pem https://curl.se/ca/cacert.pem
python3 scripts/gen_certs.py cacert.pem > source/wiiupdate_certs.h
```

## License

AGPL-3.0, see `LICENSE`. mbedTLS in `vendor/mbedtls` is Apache-2.0 (or
GPL-2.0-or-later), see `vendor/mbedtls/LICENSE`. miniz in `vendor/miniz` is
MIT, see `vendor/miniz/LICENSE`.


---

## Contact

- Email: quatricsoftware@gmail.com
- Discord: https://discord.gg/GDsUqK498S
