# PodLink

PodLink connects a running AstraPod application to a computer over USB CDC-ACM.
It uses RAM for messages. It does not use disk files or USB mass storage for
communication. The default USB mode still provides mass storage. The simulator
has no PodLink USB transport or PodLink menu entry.

The demo is a native screen at **System > Debug > PodLink**. The reusable message API
is `firmware/export/podlink.h`; its protocol version is 1.

## Connect

1. Unplug the USB cable.
2. Enable **Settings > System > Show Debug Menu**. Open
   **System > Debug > PodLink** on the iPod.
3. Connect USB. The screen shows `USB up / waiting OPEN` until a host connects.
4. Run the host client from [AstraPod-Desktop](https://github.com/gfhdhytghd/AstraPod-Desktop):

```sh
python3 -m venv .venv-podlink
.venv-podlink/bin/pip install pyserial websockets
.venv-podlink/bin/python podlink.py ping
.venv-podlink/bin/python podlink.py info
.venv-podlink/bin/python podlink.py echo 'hello'
.venv-podlink/bin/python podlink.py latency --samples 100
.venv-podlink/bin/python podlink.py bench --bytes 1048576
```

If the iPod is already connected in PodLink mode, open the demo from the
host with `podlink_shell.py --serial USB_SERIAL open-bench`. The shell sends
a vendor OUT request on EP0 with `bRequest=0x5d`, `wIndex=0x4951`,
`wValue=5` and no data. Commands 1 through 4 retain their values for reboot,
play, seek and stop. The UI marks the command complete when it attaches
the demo. Leave any other PodLink foreground client before requesting the
demo. The shell does not need the tty. Borrow the tty for the benchmark.

The client finds a tty with VID `05ac` and PID `1261`. To select a port, pass
`--port /dev/serial/by-id/<identified-device>` before the subcommand.
Check its USB manufacturer and serial before selecting it; ttyACM numbering
alone does not identify a device. The OS user needs access to that tty. Each
command opens and cleanly closes its own message session.

Press Menu on the screen to close and exit. USB then re-enumerates using the
normal USB setting. With the default setting, the disk becomes available.
Charge-only selection (including the USBPOWER button) takes precedence over
PodLink, so the screen waits until a normal data connection is selected.
Unplugging while the screen is open reports a close event. Reconnect USB and
run the host again; restarting the screen is unnecessary.

## WebSocket

```sh
.venv-podlink/bin/python podlink.py serve --listen-port 8765
```

Connect one client to `ws://127.0.0.1:8765/`. Text and binary messages retain
boundaries and content; each becomes one PodLink frame. The demo echoes them.
The text `INFO` returns a JSON description. The server binds only to localhost.
A second simultaneous client receives close code 1013. The server closes the
WebSocket when the USB session ends. After replug, open a new WebSocket; the
server discovers the tty again. It does not replay messages from a lost session.

`free_ram_bytes` is the firmware core allocator's currently available bytes;
`free_ram_scope` is `core_allocator`. It is not the device's physical RAM total.

## Message API

Call `podlink_open()` with USB unplugged, then call `podlink_poll(&message)`
regularly. A poll never waits for USB data. A positive result contains one whole
message; its data pointer remains valid until the next poll. `podlink_send`
copies an entire payload or returns `PODLINK_BUSY` without accepting it. Retry
busy sends after polling. At most two application frames can be queued; a
third slot is reserved for control traffic. Messages are at most 16384 bytes,
or 4096 with legacy peers.
`podlink_max_message()` returns the negotiated outgoing limit.
`PODLINK_INVALID` rejects an oversized or malformed send; drop or resize that
message instead of retrying it unchanged. The demo drops rejected replies
and sizes download blocks to the peer limit.

`podlink_state()` distinguishes waiting for USB, handshaking, open and closing.
Call `podlink_close()` and continue polling until closed. It sends CLOSE and
releases USB mode after an acknowledgement or one second. A remote CLOSE ends
only the message session; the screen waits for another OPEN. USB unplug produces
one CLOSE event with code 1006. The screen retains link mode until it exits.

## Wire v1 (internal reference)

All integers are little-endian. CRC32 uses the IEEE polynomial and standard
initial/final inversion (compatible with Python `zlib.crc32`).

| Offset | Bytes | Value |
| --- | --- | --- |
| 0 | 4 | ASCII `PLNK` |
| 4 | 1 | Type |
| 5 | 1 | Flags, zero |
| 6 | 2 | Reserved, zero |
| 8 | 4 | Sequence |
| 12 | 4 | Payload length, 0..negotiated maximum (currently 16384) |
| 16 | length | Payload |
| 16 + length | 4 | CRC32 of bytes 4 through the end of the payload |

Types are OPEN=1, TEXT=2, BINARY=3, PING=4, PONG=5, CLOSE=6, HELLO=7.
HELLO and OPEN contain version `u16` followed by maximum message size `u32`.
The device sends HELLO when USB configures. The host sends OPEN; the device
acknowledges OPEN with its sequence and negotiated limit. Each side uses the
smaller of its own maximum and its peer's advertised maximum. A peer advertising
a larger maximum is supported; zero is invalid. This keeps new hosts compatible
with 4096-byte firmware and new firmware compatible with 4096-byte hosts.
An outgoing payload above the session limit is rejected before writing;
an incoming payload above the limit ends the session with CLOSE 1009.
PONG retains the
PING sequence and payload. Both ends send an idle keepalive after five seconds
and time out an unanswered keepalive after fifteen seconds. CLOSE starts with
a `u16` code, followed by a UTF-8 reason. Bad CRC or magic triggers scanning for
the next valid frame. An oversized length triggers CLOSE 1009 without allocating
memory for that length. The two sides reset their byte queues on USB reconnect.

The System > Debug > PodLink demo handles TEXT `BENCH TX N` / `BENCH RX N`.
Borrow the tty from HerdRemote before running `podlink.py bench`. After TEXT
`READY TX N` / `READY RX N`, exactly N bytes travel in BINARY messages. Host
uploads and demo downloads use chunks up to the negotiated limit. Ordinary
echo messages obey the same limit in either direction.
Byte at offset i is `i % 251`. Final TEXT is `OK TX N errors=0` or
`OK RX N`. A valid BENCH command replaces any active transfer. A rejected size
preserves the active transfer. Both directions verify the complete pattern.
Latency measures protocol PING/PONG and 64-byte binary echo separately.

## Plugin channel extension (APL1)

Native ipod6g builds with the [AstraPod SDK](podbox/rock-compat-sdk.md#podlink)
can open one named channel from the foreground module. The resident link
routes APL1 before its media and foreground consumers. Send and receive
complete UTF-8 or binary messages. Push or pull one file at a time with a
desktop companion registered for the same name. APL1 uses the established
PodLink connection and shows no additional confirmation prompt.

Use PLNK v1 type BINARY and the existing FAST IN path. Prefix its payload
with this little-endian header. The extension announces itself with its first
APL1 OPEN.

| Offset | Bytes | Value |
| --- | --- | --- |
| 0 | 4 | ASCII `APL1` |
| 4 | 1 | Opcode |
| 5 | 3 | Reserved, zero |
| 8 | 4 | Nonzero channel number allocated by the device |
| 12 | 4 | Nonzero transfer number allocated by the device, or zero for opcodes 1–5 |

| Code | Operation | Sender and body |
| --- | --- | --- |
| 1 | OPEN | Device. Channel name, 1–32 ASCII bytes |
| 2 | OPEN_OK | Companion. Empty |
| 3 | CLOSE | Either side. Result code as u16 |
| 4 | TEXT | Either side. Complete UTF-8 message |
| 5 | BINARY | Either side. Binary message |
| 6 | PUSH | Device. u32 file length, then object name |
| 7 | PULL | Device. Object name |
| 8 | ACCEPT | Companion. u32 file length |
| 9 | CREDIT | Receiver. One byte with value 1 or 2 |
| 10 | CHUNK | Sender. ASCII `MSF1`, u32 offset, then file bytes |
| 11 | FINISH | Sender. u32 total length, then u32 IEEE CRC32 |
| 12 | DONE | Receiver. Empty |
| 13 | CANCEL | Either side. Result code as u16 |

Use lowercase letters and digits in channel names. Use uppercase or
lowercase letters and digits in object names. Both names also allow
`.`, `_` and `-` after the first byte. An object name is one component
of 1–64 bytes. Send names without a NUL byte. The device module supplies
the local path separately.

Messages and chunk data are limited to 2,048 bytes each. Files are limited
to 64 MiB. Each receiver can grant up to two outstanding chunk credits
and can replenish credits after writing data. Every chunk must start at
the next consecutive offset. The PLNK CRC covers the full frame body.
The FINISH CRC covers the whole file and matches `zlib.crc32`. A receiver
closes its temporary file, verifies the transfer and replaces the target
with a same-directory rename before sending DONE. A sender records success
after DONE. OPEN has a three-second deadline. Transfers time out after
ten seconds without progress.

Result codes are 0 success, 1 no companion, 2 busy, 3 invalid frame,
4 I/O error, 5 timeout, 6 cancelled, 7 link lost and 8 limit exceeded.
If the module exits, the cable disconnects, the player enters Disk Mode
or PLNK resets, open a new channel. Frames addressed to an old channel
number are discarded.

## Host verification

```sh
sh tools/tests/run_podlink.sh
```

These checks use synthetic serial/controller state. The [desktop test suite](https://github.com/gfhdhytghd/AstraPod-Desktop/blob/master/README.md#tests)
covers the Python client and its local WebSocket. These checks do not
measure physical USB, iPod startup, or real-device throughput.

The USB mode lease lasts until the screen exits. Cable removal or USB
reconfiguration resets the byte queues and message handshake. A queued close
from an older lease cannot release a newer screen's lease. Normal USB profiles
return after the current lease closes.

The CDC driver does not request a CPU boost. Legacy serial logging remains
disabled by default. Idle logging returns without taking the serial mutex;
interrupt-context log messages are not forwarded to CDC on targets that expose
`is_thread_context()`. PodLink always excludes log messages from its stream.

## Charging in PodLink

PodLink and normal storage use the same saved **Charge During USB Connection**
setting (**Settings > Battery & Power**). With `on` or `force`, both request 500 mA
(`bMaxPower` byte 250, in 2 mA units). With `off`, both request 100 mA
(`bMaxPower` byte 50) and do not enable USB battery charging, including the
unconfigured state. The default is `on`; an absent `usb charging`
line in config.cfg uses that default. Select the setting before reconnecting:
a host's existing 100 mA
grant is not raised merely because the setting changed.

Before configuration, the device restores USB input to 100 mA on every attach,
including after boot settings or unplug set SUSP. With `on`, charging is enabled
at that safe limit even before a computer configures us, with the backlight
lit or dark. Charge Only keeps the USB device stack running in the normal UI
so the computer can configure a 500 mA grant. `force`
retains the explicit 500 mA no-host override after ten seconds. This override
is not a negotiated host grant. A configured
500 mA source enables the iPod6g charger and reports a charging source to the
battery status bar, without waiting for a storage-mode handover. Suspend
disables USB input and battery charging; resume restores the existing grant.
Unplug clears the grant. A bus reset requires configuration again. The
LTC4066 still controls battery charge termination and the battery's charge
current (the 100/500 mA limit includes device consumption).

On iPod6g, an automatic weak-source guard monitors `!CHRG` every 10 ms whenever
USB battery charging is enabled, including the normal UI, PodLink, wall
chargers and the powered USB host-DAC path. A qualified dropout is 20-490 ms
high following at least one second low. Eight completed dropouts in a rolling
90-second window inhibit battery charging for 1, 2, 4, 8, 16, then at most
30 minutes on successive detections. SUSP and HPWR retain the applicable USB
budget during this back-off; the battery icon reports USB power without a
charging source. Each pause ends in an automatic retry. Unplugging or applying
the charging setting resets the guard; ten continuous minutes of low `!CHRG`
reset the next delay to one minute. Suspend stops sampling and clears partial
pulse evidence; resume observes a new trace and respects any remaining pause.

A steady high pin, including full-battery indication or a long thermal pause,
does not trigger the guard. Repeated load/source/temperature transitions that
match the same short-pulse signature can cause a temporary false trigger;
`!CHRG` does not identify a DAC or measure battery current. A configured MFi DAC
can receive a 500 mA grant just like a PC, so enumeration never bypasses the
guard. The separate USB host-audio path is known via `usb_host_probe_active()`;
its external-VBUS 500 mA allowance is not a computer's negotiated grant.
**System > Debug > Battery** shows C1/C2, SUSP, HPWR, host grant, USB device
state (0=Default, 1=Address, 2=Configured), host presence, stack enabled,
dropout/trigger counts, remaining back-off, next delay and last trigger time
in seconds since boot. No physical charging result follows from these fields.

Run the production USB core and iPod6g power code against RAM-backed hardware:

```sh
cc -std=gnu11 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -Itools/tests/charging_stubs -Ifirmware/export -Ifirmware/usbstack \
  tools/tests/usb_charging_test.c -o /tmp/podlink-usb-charging-test
/tmp/podlink-usb-charging-test
```

Physical acceptance remains separate. With a partially discharged battery,
select `on`, unplug, enter **System > Debug > PodLink**, and reconnect.
Read the host descriptor using `lsusb -v -d 05ac:1261`: expect `bMaxPower 500mA`,
one configuration, and CDC interfaces in link mode. Find the matching USB
device directory under `/sys/bus/usb/devices` by its `idVendor=05ac` and
`idProduct=1261`; read its `bMaxPower` and `bConfigurationValue` (expect `500mA`
and `1`). Record the directory and serial. Do not select a tty by number.

Confirm the battery animation while the link is active. For a separate
diagnostic run, select Settings > System > Show Debug Menu = Yes, then open
System > Debug > Battery. Scroll down once from the voltage graph to the status
page. Record `USB current limit`, `Input: USB / dock`, `Host grant`,
`Charge enabled` (C1/C2 gates), `USB setting`, `SUSP`, `HPWR`, battery mV,
and `Pwr status` (the hardware !CHRG pin). `Host grant` is zero before host
configuration or during suspend, reset and unplug; force/DAC allowances are
shown only in `USB current limit`. These are policy and GPIO observations,
not a battery current meter. Opening that
screen requires leaving PodLink, so do not label it a simultaneous observation
of PodLink charging. A full battery may correctly stop charging.
Repeat after the screen/backlight has been off for at least 15 seconds.
Check unplug/replug without leaving PodLink. Press Menu to return to storage.
Confirm storage enumeration and charging.
Repeat with `off` (100 mA, no host battery charging) and `force` (500 mA after
configuration). For each setting, unplug/replug before reading descriptors.

Run a separate host suspend/resume check.
During suspend, confirm charger input/charge stops with a USB power meter;
after resume, confirm the prior grant, battery animation and link recovery.
Keep the normal storage volume unmounted for its suspend comparison.
Do not infer physical charge current or link throughput from host-only tests.


### Resident Disk Mode extension (`disk-mode-v1`)

These TEXT records do not alter the six-byte wire OPEN/HELLO negotiation:

| Direction | Record | Meaning |
| --- | --- | --- |
| Device to host | `DH\t1\tdisk-mode-v1` | Resident hello/capability for this OPEN |
| Host to device | `DA\t1\t<32 lowercase hex>` | Install a session-scoped random bearer token after HR hello |
| Host to device | `DK\t1\t<same token>` | One-shot consent to enter Disk Mode |

The resident service intercepts authorization and disk records before any
foreground/background consumer. Invalid length, token, version, disconnected
session, pre-HR authorization and replayed requests have no effect. A transport
revision invalidates the bearer token. This extension trusts physical USB
possession; it does not add pairing or encryption.

While configured, EP0 `0xc0/0x5c`, value/index 0 and length 8 reads
`[version=1, exclusive_storage, exit_pending, warning, request_id_u32_le]`.
Only body long-MENU creates an exit notification. EP0 `0x40/0x5c` with length 0
acknowledges a completed host unmount, with `wValue=request_id & 65535` and
`wIndex=request_id >> 16`. Stale, unsolicited, wrong-direction and malformed
acknowledgements stall. The USB thread owns these states. It detaches before
local remount on acknowledgement or after the three-second timeout. See
[HerdRemote Disk Mode](https://github.com/gfhdhytghd/AstraPod-Desktop/blob/master/docs/herdremote-usage.md#disk-mode-control-fu42) for host installation and safety limits.

If Disk Mode stalls on an iPod Classic 6G, copy
`/.rockbox/usb-handoff.log` the next time the disk mounts on the computer.
AstraPod writes completed records after the disk returns to the player. The
file keeps the last 20 handoffs. Sort by the leading hexadecimal record number
to read the records in order. Each `q=` field names a queue that owed an
acknowledgement. `ackN` points to the Nth `ack=` field on that line. `missing`
means the queue did not acknowledge the request. `unconfirmed` means at least
one acknowledgement could not be matched to a queue.

## Rust firmware build requirement

PodLink firmware is Rust-only. Native normal ipod6g builds always link
`firmware/usbstack/podlink-rust` and `podlink_rust_platform.c`. There is no
implementation switch. Other players do not enable `HAVE_USB_PODLINK`.
Bootloader, simulator, CheckWPS, database and Warble tool builds disable
PodLink and do not require Cargo. This also applies to advanced simulator
and bootloader configurations; advanced native firmware still requires Rust.

Install the exact toolchain pinned by the crate's `rust-toolchain.toml`:

```sh
rustup toolchain install nightly-2026-02-03 --profile minimal --component rust-src,rustfmt,clippy
mkdir -p build
cd build
../tools/configure --target=ipod6g --type=n --appsdir=apps-ipod
make -j8
```

`nightly-2026-02-03` is rustc 1.95.0-nightly
`f60a0f1bc (2026-02-02)`, the compiler used by FU48. Both configure and make
require Cargo through rustup. Configure rejects a missing pinned toolchain
or missing `rust-src` before writing its generated files. The library is built
with `--locked --release --features firmware --target armv5te-none-eabi
-Zbuild-std=core`. This tier-3 target requires building core from source;
`rustup target add` alone is insufficient. Firmware uses ARM926EJ-S, EABI soft
float, strict alignment, no_std, fixed buffers, no allocator and panic=abort.
Never enable the `host-test` feature for firmware packaging. The Rust archive
is prelinked into one relocatable object whose only global definitions are
`podlink_*`. Otherwise the weak `memset`/`memmove`/`memcmp`/`strlen` and EABI
helpers from `core`/`compiler_builtins` would replace the firmware's own for
every caller. `tools/tests/arm_podlink_link.py` checks this on the linked ELF.

The base C ABI and PLNK framing are shared by the SDK extension and existing services. Public headers remain
for C callers and the platform/test adapters. Rust copies nullable callback
fields into typed Option entries under the service mutex. Unregistration uses
that same mutex. State and host-connected queries use IRQ-protected snapshots.
Time-record consumption uses an independent IRQ-protected mailbox. Read
`firmware/usbstack/podlink-rust/AUDIT.md` for ownership and validation limits.

Offline checks (put temporary files under your build directory):

```sh
sh tools/tests/run_podlink.sh
cargo +nightly-2026-02-03 test --manifest-path firmware/usbstack/podlink-rust/Cargo.toml
python3 tools/tests/run_podlink_rust.py --build build
python3 tools/tests/arm_podlink_rust.py --elf build/rockbox.elf
python3 tools/tests/arm_podlink_link.py --elf build/rockbox.elf
python3 tools/tests/podlink_ram.py --build build --baseline saved-c-baseline.elf
```

The runner compares Rust C-ABI results with frozen C goldens in
`tools/tests/fixtures/podlink-golden/`; it never compiles a second protocol
implementation. All original assertions still execute. The 10,000-stream fuzz
corpus stores seeds and SHA256 hashes of encoded bytes, decoder results,
consumption, parser bytes and delivered messages. The session/resident goldens
include USB output, state transitions and callback/front-end events. These are
synthetic protocol-shaped inputs, not device captures.

Host C-ABI tests need a C compiler, OpenSSL development headers (`libcrypto`),
and the pinned Cargo toolchain. ARM/RAM scripts need Unicorn and pyelftools.
`PODLINK_TEST_BUILD` chooses the host artifact directory (default `build-fu49`). The native32 Agents integration
fixture also builds Rust core for `i686-unknown-linux-gnu` and needs multilib C
libraries. RAM comparison uses a saved C baseline ELF; retired C objects are
not required. Offline acceptance does not establish device, playback or live
USB acceptance.

## Sync Jellyfin from the desktop

Run this command from AstraPod-Desktop:

```sh
python3 podlink_gui.py          # add --tray to start hidden in the tray
```

AstraPod manages the iPod's music from the computer; it does not play audio.
It browses the iPod library by song, album, artist, genre and composer, shows
Get Info for any track, imports FLAC, M4A and MP3 files, deletes tracks that
an import or a Jellyfin sync put on the iPod, and syncs from Jellyfin. It also
shows HerdRemote's agents, usage and voice input, the input plugins and the
logs. It needs Python with PySide6; reading the library, importing and syncing
also need pyserial, ffprobe and FFmpeg.

Connect the iPod in its PodLink USB mode; current firmware answers from any
screen, and **System > Debug > PodLink** is for diagnostics. The application runs
HerdRemote in the background and borrows its serial connection while it reads
the library, imports or syncs, then hands it back. Run one copy of the remote
engine: stop the separate legacy service before using the application.
Closing the window keeps AstraPod in the system tray; use the tray menu to
reopen it or quit.

Connect the desktop window to Jellyfin over HTTPS. Sign in with a username
and password, or select access-token mode. Passwords are cleared from the
form when submitted and never written to settings. The returned user token
stays in the current window session. The source can be all music visible to
that user, one music library,
or the audio items in one playlist. The computer keeps downloads only while
preparing and transmitting each track. The iPod holds the selected set under
`/Music/PodLink/Jellyfin/`. The database scan roots must include this folder.
The playlist selection controls membership of the synchronized collection.

Preview compares the selected Jellyfin tracks to the iPod's synchronized
files for the server and user. It also checks existing songs in the Rockbox
database. Matching requires normalized title, track artist and album,
duration within 1.5 seconds, and matching disc and track numbers when both
sides supply them. Ambiguous or incomplete metadata stays eligible for
upload. Keep the Rockbox database up to date before previewing. The preview
lists additions and matched originals by title and removals by device filename. An explicit confirmation is required to remove files. Apply
uploads additions first. It checks the Jellyfin snapshot, USB serial number
and owned files before deleting. A later preview reconciles any partial batch.
Files in other folders and other Jellyfin account namespaces are excluded.
The firmware queues a Rockbox database update after a changed batch and the
artwork cache follows the database revision.

The Connection Settings page saves Jellyfin, Cider, Rufin, herdr, voice and
Usage options for the desktop and HerdRemote. Run the updated HerdRemote
from the same checkout or refresh its installed copy to read these settings
on its next start. Explicit service environment settings take priority.
Player tokens entered in the GUI are saved separately in private files.
Jellyfin user tokens entered on the sync page stay in the current window
session. Existing HerdRemote Jellyfin credentials can also be used if they
identify a user with download permission.

## Import audio files from the command line

Connect the iPod using its PodLink USB mode and run from AstraPod-Desktop:

```sh
python3 podlink.py import-media "/path/to/track.mp3" "/path/to/album-track.flac"
```

The command needs pyserial, ffprobe and exclusive access to the PodLink tty. If
HerdRemote owns the tty, pause its service during the import and resume it
after the command exits. The import does not use disk mode. It accepts MP3,
FLAC and M4A files of up to 128 MiB per file. The folder `/Music/PodLink`
must be within the Rockbox database scan roots.

Before opening USB, the command probes each input. It sends audio at 48 kHz
or below unchanged. For higher sample rates, FFmpeg converts multiples of
44.1 kHz (such as 88.2 and 176.4 kHz) to 44.1 kHz. All other higher rates,
including 92, 96 and 192 kHz, go to 48 kHz. Conversion uses temporary files,
copies the tags and attached cover, and keeps FLAC and ALAC in their respective
lossless codecs. AAC inputs that need conversion are encoded as AAC again.
The result reports the source and uploaded sample rate for each track.

The iPod stages each track in `/.rockbox/podlink-media/`. It checks the byte
count and CRC before publishing the track under `/Music/PodLink/`, with a
SHA-256 filename and the original file type. Audio tags and embedded covers
travel with the file. Each track commits independently. Existing filenames
are reported as conflicts. The command stops at the first error. On disconnect,
the firmware discards the active partial file and queues a library update
if the session stored any complete files. A retry checks for an existing
destination before accepting another copy.

The successful command queues a Rockbox tag database update. Its result shows
which files the iPod stored and whether it acknowledged the update request.
Indexing and artwork cache updates run in the background. The Apple firmware
library is outside this import path.

The text protocol uses `MS1 PUT <8 hex length> <8 hex CRC32> <filename>`,
with `MS1 READY` as the response. Prefix each binary chunk with `MSD1` and
wait for `MS1 ACK` before sending the next chunk. Send `MS1 END` to publish
and wait for `MS1 STORED`.
Once all tracks are stored, send `MS1 REFRESH` and wait for `MS1 QUEUED`.
`MS1 STOP` aborts the active track and queues any pending database update.


The Jellyfin sync protocol adds `MS2 LIST` / `MS2 NEXT` for regular files in
the dedicated sync directory, `MS2 PUT` for staging a synchronized file and
`MS2 DEL` for removing a validated filename from that directory. Upload
chunks, checksum verification, final acknowledgements and refresh still use
the existing media transfer protocol.

## MS3 library

Use MS3 on the iPod Classic in PodLink USB mode. Outside windowed downloads,
send one TEXT request and wait for its reply before sending the next request.
TEXT replies are
at most 500 bytes. A request that conflicts with an open media upload,
inventory, database walk, file transfer, or artwork stream returns `MS1 ERR busy`, `MS2 ERR busy` or `MS3 ERR busy`
with the requesting command's prefix.

| Request | Reply |
| --- | --- |
| `MS3 SUMMARY` | `MS3 SUMMARY <model>\t<firmware>\t<total_bytes>\t<free_bytes>\t<track_count>\t<commit_id>\t<ready>\t<busy>`, or `MS3 MORE` while counting |
| `MS3 FILES` | Lists the database snapshot and file sizes |
| `MS3 FILE <name>` | `MS3 FILE <size>` opens a listed file |
| `MS3 DB` | `MS3 READY` opens the track walk |
| `MS3 NEXT` | Advances the current count, track walk, legacy file transfer, or legacy artwork stream |
| `MS3 STREAM FILE <name>` | Opens a file and sends the first window after `MS3 FILE <size>` |
| `MS3 STREAM ARTBIN <size> <path>` | Opens artwork and sends the first window after the normal `MS3 ARTBIN` reply |
| `MS3 CREDIT` | Grants the next window of an open stream |
| `MS3 PROFILE BASE\|FAST` | Clears timing counters and selects the IN submission mode |
| `MS3 PROFILE` | Stops timing and returns counters |
| `MS3 PROFILE CPU` | Stops timing and appends core idle time and the capture interval |
| `MS3 STREAM SAMPLE <path>` | Opens an allowlisted sample file for the same windowed download |
| `MS3 STOP` | `MS3 STOPPED` closes the current MS3 operation |
| `MS3 DETAIL <path>` | `MS3 DETAIL <size_bytes>\t<codec>\t<sample_rate_hz>\t<channels>\t<has_art>` |
| `MS3 ART <size> <path>` | `MS3 ART <width> <height> <rows\|columns>`, `MS3 NOART`, or `MS3 PLACEHOLDER` |
| `MS3 ARTBIN <size> <path>` | `MS3 ARTBIN <width> <height> <rows\|columns>`, `MS3 NOART`, or `MS3 PLACEHOLDER` |
| `MS3 DEL <path>` | `MS3 DELETED` removes one regular file |

In the table, `\t` is a literal tab. Booleans are `0` or `1`. Paths are
absolute, extend to the end of the request, and use the exact bytes from a
track record, including any spaces. A summary with `ready=0` reports zero
tracks. Disk figures describe the main volume.

### Bulk database read

Send `MS3 FILES` before downloading. The reply is a single TEXT frame:

```text
MS3 FILES <commit_id>\t<generation>\t<scan_removed>\t<numeric_revision>\t<name>:<size>...
```

All numbers in this reply are decimal. Each file has a tab-separated
`name:size` field. The files live under `/.rockbox/library/database`.
The allowlist is `database_idx.tcd` and `database_{0,1,2,3,4,5,6,7,8,12}.tcd`.
Send only the basename.

For each file, send `MS3 FILE <name>` and check its size against the manifest.
Request one chunk at a time with `MS3 NEXT`. Each BINARY reply contains
four ASCII bytes `MSF1`, a little-endian unsigned 32-bit byte offset, and
the raw file bytes. The first offset is zero. Require contiguous offsets
and keep each frame within the negotiated PodLink maximum, including the
eight-byte prefix. After the last data chunk, send one more `MS3 NEXT` for
TEXT `MS3 DONE <length> <crc32>`. The length is decimal. The CRC is eight
lowercase hexadecimal digits using standard reflected CRC32 (as in zlib)
over the complete file, excluding the chunk prefixes.

After all files pass their length and CRC checks, request `MS3 FILES`
again. Compare all four snapshot values and every file size with the first
manifest. If they differ, discard the snapshot. A busy database or pending
playback-statistics write can return `MS3 ERR database unavailable` when
opening a file or reading the manifest. A change during a transfer returns
`MS3 ERR database changed`. Use `MS3 STOP` to abandon a transfer.
If the first `MS3 FILES` returns `MS3 ERR command`, use the track walk.

The files use the `TCH10` tagcache layout (`0x54434810`). Detect byte order
from the magic. The master contains a 24-byte header and 96-byte rows.
The header's commit ID is the fifth 32-bit word. Each row has 23 signed
32-bit tag slots and one flags word. Keep the zero-based row index and
skip rows with flags bit 0 set. Other files start with a 12-byte header.
String slots are absolute offsets into the corresponding tag file. At each
offset, a signed 32-bit length and a signed 32-bit index precede the
NUL-terminated UTF-8 string. Read up to the first NUL within the stated
length. The tag slots and display rules are defined in
`apps-ipod/database/tagcache.h` and `tagcache.c`. The desktop reference
parser is in `herdremote/hrlibrary.py`.

### Windowed binary downloads

Try `MS3 STREAM FILE <name>` or `MS3 STREAM ARTBIN <size> <path>` to open
a download. An old player returns `MS3 ERR command`. Retry the legacy open
command and use `MS3 NEXT` for each reply. All other errors retain their meaning.
`MS3 NOART` and `MS3 PLACEHOLDER` terminate the request without a stream.

After the usual file size or artwork dimensions, the player emits up to
eight replies without another request. An MSF1 chunk consumes one reply.
`MS3 DONE <length> <crc32>` or `MS3 ERR ...` consumes a reply and ends the
stream. If eight MSF1 chunks arrive without a terminal reply, send exactly
one `MS3 CREDIT` for the next eight replies. This also applies when the
eighth chunk provided the last data bytes. Wait for the terminal reply
before starting another download. One stream can be open at a time.

Use the same offset, length, file CRC and before/after manifest checks as
the legacy transfer. The player can use less than the negotiated maximum
to fit a full PLNK frame inside its 16 KiB CDC transmit ring. `MS3 STOP`
cancels the current stream. Stop reading it only after `MS3 STOPPED`:
frames already queued on the wire can precede the acknowledgement.
Disconnect clears the stream and unused credits.

### Bulk performance on iPod6g

On firmware content `30929e1d8e` (version `dc0b299c10`), a 1 MiB BENCH
measured 0.522 MB/s host-to-iPod and 0.269 MB/s iPod-to-host. Negotiating
16364 payload bytes on the same firmware measured 0.530 and 0.522 MB/s.
This fits the 20 framing bytes in the 16 KiB CDC TX ring.

With the original payload limit, a full legacy MSF1 request took about
120 ms. About 90 ms elapsed before the first bytes. The first 16 KiB of
the wire frame arrived within about 0.6 ms, then the 20-byte tail took
another 29 ms. A FILE or DONE reply also took about 90 ms. The fixed
resident tick and stop-and-wait requests therefore cost time even when
there were no data bytes to read. A separate resident PING probe measured
the same 30 ms median RTT for 8-byte and 16364-byte payloads. Warm large
echoes spent 24–26 ms between write return and the first read. Host frame
CRC and codec work took about 7 µs each for encode and decode. Short file
replies also had outliers. Their cause remains unknown.

High-Speed USB uses 512-byte bulk packets. The CDC class feeds the
DesignWare DMA engine in 4 KiB IN transfers and arms a single packet at
a time on OUT. This means four IN completions and 32 OUT completions for
16 KiB. The link's 480 Mbit/s signaling rate allows up to 53.248
MB/s of bulk payload in the [USB 2.0 scheduling model](https://www.usb.org/document-library/usb-20-specification).
The measured burst
leaves headroom beyond 1.4 MB/s. It does not measure sustained file reads.

After flashing, time MSF1 and BENCH separately. Time cold and warm FILE
downloads and ARTBIN opens. At 1.4 MB/s, a continuous 16356-byte MSF1
chunk has a budget of 11.7 ms. If the firmware misses that budget, measure
file read, media and frame CRC32, and TX-ring stalls separately. The
ARM926 computes two CRCs and copies from the disk buffer to the Rust TX
slot, the CDC ring and its DMA buffer. A larger CDC DMA batch or a
direct DMA buffer would need separate tests for short packets, cache
coherency, backpressure and reconnect. Profile Linux tty reads before
replacing CDC-ACM or adding another stream.

### Profile a large download

Choose a stable regular file under `/Music/`, `/iPod_Control/Music/`, or
`/Recordings/` (up to 128 MiB), or a large allowlisted tagcache file.
`MS3 STREAM SAMPLE <path>` replies `MS3 SAMPLE <size>`, then uses the
same MSF1 offsets, credits and terminal CRC32 as FILE. SAMPLE is read-only.
It also accepts the exact diagnostic log paths listed under
[playback diagnostics](podbox/podlink-shell.md#播放诊断) and
[LCD experiments](podbox/podlink-shell.md#lcd-实验).
Tagcache mode keeps the firmware's normal revision checks.

`MS3 PROFILE BASE` clears counters and selects the original 4 KiB IN
submissions. `MS3 PROFILE FAST` selects two aligned 16 KiB buffers.
Both return `MS3 PROFILE READY`. A mode change requires an idle IN queue
and returns `MS3 ERR busy` otherwise. The producer copies straight into
the second aligned DMA buffer while DMA owns the first. The USB thread
submits the second immediately after completion. DesignWare still owns one active IN request at a time.
FAST is the default at boot and after USB reconfiguration. Profiles stop counting at `MS3 PROFILE`,
which leaves the selected mode in effect.

The reply has eight fields after `MS3 PROFILE`. Each is
`count,bytes,total_us,max_us`, in this order:

1. File reads.
2. File CRC32, including the shared pass over MSF1 data.
3. Outgoing PLNK frame CRC32, including the MSF1 prefix and CRC combination.
4. Media mailbox to Rust frame.
5. Rust frame to CDC ring.
6. Copy into the aligned DMA buffer. In FAST this is directly from the
   Rust frame and the ring-copy counter stays zero.
7. USB submission to completion callback.
8. Completion callback to next submission. The byte count is zero.

Counters time elapsed intervals and can include thread preemption. USB
counters are measured at class callbacks and include control traffic.
Gaps include periods with no data ready, such as waits for credits.
Different stages can overlap, so their totals need not add to wall time.
The host normalizes each counter by MiB (1,048,576 bytes). These counters
measure elapsed time, including preemption and any storage wait. They
do not attribute CPU time to individual threads. The `MS3 PROFILE CPU`
reply appends `idle_us,wall_us`, measured at the ARM926's wait-for-interrupt
instruction and over the whole capture. Older firmware supports the original
eight-field reply. Frame and file checksum bytes are unchanged: the player
scans MSF1 data with a slicing-by-four CRC32, then combines its raw remainder
with the file history and the PLNK/MSF1 prefix.

Run from AstraPod-Desktop with the HerdRemote venv. The client borrows
the tty, validates offsets, length and CRC32, and discards the payload.

```sh
export PYTHONPATH="$PWD:$PWD/herdremote:/usr/lib/python3.14/site-packages"
~/.local/share/podbox-herdremote/venv/bin/python -m hrlibrary --mode base --mbit 26 '/iPod_Control/Music/F00/example.m4a'
~/.local/share/podbox-herdremote/venv/bin/python -m hrlibrary --mode fast --mbit 26 '/iPod_Control/Music/F00/example.m4a'
```

The client defaults to `--mode fast`. Use `--tagcache database_idx.tcd`
to profile a database file.

Use a multi-MiB file for the 25 Mbit/s gate. To pace a run at 26 Mbit/s,
space out `MS3 CREDIT` requests based on the cumulative bytes received.
For unpaced runs, send each credit as soon as the previous window is consumed.
Record cold and warm results separately.

For UI validation, enable the existing `/.rockbox/ui-perf.enable` marker
before boot. Run the same list glide or cover-flow animation at idle and
during a multi-second transfer. Compare skipped frames, work misses and
frame intervals in `/.rockbox/ui-perf.txt`. The PodLink worker remains at
`PRIORITY_BACKGROUND` and yields between service steps. A download step
takes one resident binary reply of at most 16 KiB. Each USB-thread staging
copy also has a 16 KiB limit.

### Track walk

After `MS3 READY`, request `MS3 NEXT` until `MS3 END`. On `MS3 MORE`, send
another `MS3 NEXT`. Each track is one record split over one or more replies.
An `MS3 DATA + <base64>` reply continues the record. An `MS3 DATA . <base64>`
reply ends the record. Decode each chunk separately, then concatenate its
bytes. The result contains these fields in order, each followed by a NUL.

```text
index path title artist album album_artist genre composer grouping comment
year disc track length_ms bitrate_kbps play_count rating play_time_ms
last_played mtime managed
```

Strings are the tagcache values. Numbers are decimal ASCII. Use the index
only within its database snapshot. `last_played` is a play serial, with zero
for no recorded play. Larger values sort later. `mtime` is the stored
tagcache value, with zero for unknown. On iPod firmware it encodes the FAT
local wall time as seconds since 1970 without a timezone offset. Display it
as a wall time. The commit ID tracks tagcache commits. A deletion-only scan
can change the track count under the same commit ID. Check the track count
before reusing a cached walk, and request a fresh walk for current playback
statistics.

If a database operation returns `MS3 ERR database changed`, discard the
partial result and start a new operation after the database is ready.
`MS3 STOP` or disconnect also releases an abandoned walk or artwork stream.

In a detail reply, `size_bytes` is the full file size. Channels are zero
when the stream configuration is unavailable. `has_art` covers embedded
art and image files Rockbox finds beside the track or above a disc folder.

### Artwork

Request `MS3 ARTBIN <size> <path>` for a cached thumbnail. The size names
are `list` (44), `coverflow` (128), and `wps` (300). The reply gives the
actual dimensions and pixel order. Use `MS3 STREAM ARTBIN` for windowed
downloads and `MS3 ARTBIN` with `MS3 NEXT` for legacy downloads. Both use
the same `MSF1` and `MS3 DONE <length> <crc32>` framing as database reads. Check the
offsets, length, and CRC32. The stream contains exactly `width * height * 2`
bytes of little-endian RGB565 pixels without the on-disk thumbnail header.
`MS3 STOP` or disconnect releases an abandoned stream.

If `MS3 ARTBIN` returns `MS3 ERR command`, use `MS3 ART <size> <path>`.
After an `MS3 ART` reply, send `MS3 NEXT` until the final `MS3 DATA .` reply.
Concatenate the decoded chunks to get the same pixels.
`MS3 NOART` means the requested thumbnail is unavailable.
`MS3 PLACEHOLDER` means only the shared fallback thumbnail is available.

### Deletion

Only absolute paths under `/Music/PodLink/` on the internal volume are
deletable. This includes the Jellyfin subdirectory. After `MS3 DELETED`,
send `MS1 REFRESH` to queue the database update. Disconnect also queues
any pending update.


## Computer clock sync

The resident transport replies to `tz\t?` with `tz\t1` and routes `TS` TEXT records to
the clock mailbox. See [Computer clock sync](podbox/herdremote-protocol.md#computer-clock-sync-follow-up-19)
for the legacy and extended layouts, the UTC offset convention and the
player settings.

## Resident Rufin artwork fill

The `artbulk1` extension uses the negotiated PLNK BINARY payload size
(up to 16364 bytes) and the ordinary `cg` artwork credit window. The daemon
rechecks foreground work before each low-priority bulk frame. See
[the Cider protocol](podbox/cider-remote-protocol.md#rufin-idle-bulk-fill-artbulk1) for
the records and fallback.
