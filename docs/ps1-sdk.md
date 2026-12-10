# PS1 DevLink SDK

The PS1 SDK is the console side of DevLink as a small C library. Any PS1
program can link it to talk to the host through a DevLink adapter: print to
the host terminal, read typed input, answer requests, and send its own
events. The DevLink loader (separate `ps1-devlink-loader` repository) is built on it.

The device itself (`dl_device`) is console independent; the PS2 module
`devlink.irx` runs the same code over SIO2 ([PS2 SDK](ps2-sdk.md)). The PS1
part is the SIO0 transport and the rate calibration settings.

| File | Contents |
| --- | --- |
| `include/devlink/frame.h`, `src/frame.c` | Frames and CRC ([protocol](protocol.md#sio-frames)). |
| `include/devlink/link.h`, `src/link.c` | Session, go-back-N window, retransmission. |
| `include/devlink/app.h`, `src/app.c` | Application packets, command and status numbers. |
| `include/devlink/device.h`, `src/device.c` | The `dl_device` device: polling, slot search, rate calibration, TTY, dispatch, deferred responses. |
| `sdk/ps1/include/devlink/ps1.h`, `sdk/ps1/src/ps1.c` | `dl_ps1_init`: the PS1 rate settings (SIO0 reloads 0x88 down to 0x02, calibration on). |
| `sdk/ps1/src/ps1_sio0.c` | `dl_ps1_sio0_exchange`, the SIO0 register transport (PS1 target only). |

The code is freestanding C99. It needs only `memcpy`, `memset` and
`memcmp`, has no heap and no BIOS calls. A `dl_device` is about 5 KB (2 KB TTY
output ring, 256 B input ring, frame buffers). Set `DL_TTY_OUT_SIZE` /
`DL_TTY_IN_SIZE` (powers of two) at compile time to change the rings.

## Minimal program

```c
#include "devlink/ps1.h"

static dl_device dev;

int main(void)
{
    dl_ps1_init(&dev, dl_ps1_sio0_exchange, NULL, timer_value());
    dev.identity = "My game";            /* GET_INFO reply */

    for (unsigned frame = 0;; ++frame) {
        dl_device_poll(&dev);               /* one SIO0 exchange */
        if (frame % 60 == 0)
            dl_device_printf(&dev, "frame %u\n", frame);

        char line[64];
        size_t n = dl_device_tty_read(&dev, line, sizeof(line) - 1);
        if (n) { line[n] = 0; handle_command(line); }
        /* game work */
    }
}
```

On the host:

```sh
python3 -m devlink.cli run game.exe --tty     # upload, execute, show output
python3 -m devlink.cli tty                    # attach later; typed lines go to the console
python3 -m devlink.cli send "stats"
```

## Polling

`dl_device_poll` does one exchange of at most 256 bytes (1–2 ms at the
calibrated rate). Each poll:

1. finds the adapter (both slots, starting at `dev.slot`, default slot 1)
   and starts a session;
2. sends a queued response first, then TTY output;
3. receives packets, acknowledges them, and dispatches them;
4. calibrates the fastest reliable SIO0 rate after each link-up
   (`dev.calibrate`, on by default; [details](protocol.md#ps1-transport)).

The adapter cannot reach the console between polls, so host requests wait
for the next one. Polling once per frame is enough for TTY and occasional
requests; a loop that only polls (as the loader does during an upload) moves
about 60 KiB/s. A session survives pauses in polling; it ends when the host
or console resets it or when exchanges fail.

**SIO0 ownership.** The device owns SIO0 only inside `dl_device_poll`. Nothing
else may use SIO0 at the same time: no BIOS pad or memory-card driver
running from an interrupt during a poll. The simplest arrangement is to poll
with interrupts masked, or between your own pad reads. The register
transport saves and restores SIO0 `MODE` and `BAUD`, deselects the port
afterwards and clears the SIO0 bit in `I_STAT`, so a pad driver that runs
between polls keeps working. Replace `dl_ps1_sio0_exchange` with your own
`dl_exchange_fn` to integrate with a different SIO0 driver or to test on
the host (`tests/test_ps1_device.c` drives the device against the firmware's
SIO responder).

`dl_device_poll` returns `DL_POLL_NO_ADAPTER`, `DL_POLL_BAD_FRAME` or
`DL_POLL_EXCHANGED`. After four failed exchanges the device drops the session,
returns to the standard 250 kHz rate and, if no adapter has been seen yet,
tries the other slot. `dl_device_linked` reports the session; `dev.rate` is
the current SIO0 reload.

## TTY

| Call | Behaviour |
| --- | --- |
| `dl_device_tty_write(dev, data, n)` | Never blocks. Returns the bytes accepted; the rest is counted in `dev.tty_dropped`. |
| `dl_device_puts`, `dl_device_printf`, `dl_device_vprintf` | While the buffer is full and the link is up, poll (bounded) until there is room, so nothing is lost while a host listens. Inside the handler a full buffer drops output instead. |
| `dl_device_flush(dev, max_polls)` | Poll until all output is sent. Call before handing control to code that will not poll (the loader flushes before `EXEC`). |
| `dl_device_tty_read`, `dl_device_tty_available` | Typed input from the host (`TTY_IN` events). |
| `dl_format`, `dl_vformat` | Freestanding `snprintf`: `%c %s %d %i %u %x %X %p %%`, `-`/`0` flags, width, `l`/`z`. |

Output goes out as `TTY_OUT` events packed to full frames. On the rig the
console reached 48.7 KiB/s of TTY output without loss. The adapter keeps
output that arrives while no host has the data port open in its backlog and
delivers it when the host connects.

## Requests and events

The device answers `PING` and `GET_INFO` (from `dev.identity`) itself and
handles `TTY_IN`. Everything else goes to the handler:

```c
static enum dl_app_status handle(void *ctx, dl_device *dev, const dl_packet *p,
                                 uint8_t *reply, size_t *reply_length)
{
    if (!reply)                          /* an event: no response */
        return DL_APP_OK;
    switch (p->command) {
    case MY_CMD_READ_STATE:
        *reply_length = write_state(reply, DL_APP_MAX_BODY);
        return DL_APP_OK;
    default:
        return DL_APP_NOT_SUPPORTED;
    }
}

dev.handler = handle;
dev.handler_context = &my_state;
```

Packets arrive in order. A request's response is queued before the next
packet is taken, so a handler never has two requests open. A handler that
cannot answer at once returns `DL_APP_DEFERRED` and later calls
`dl_device_respond(dev, status, body, n)`; no further packet is taken in
between (the PS2 module uses this to hand requests to the EE). Replies carry up
to `DL_APP_MAX_BODY` (223) bytes. Use `dl_device_send_event(dev, command,
run_id, body, n)` to push your own data; it returns false when the link is
down or the window is full, in which case poll and retry. Application
commands use `DL_CMD_APP_FIRST` (`0x8000`) and up; lower numbers are
reserved for the protocol ([command table](protocol.md#application-packets)).

The loader's `dl_ps1_launcher_handle` (`src/core/launcher.c` in the loader
repository) is a complete handler for `UPLOAD_*` and `EXECUTE`.

## Building

Add `frame.c`, `link.c`, `app.c`, `device.c`, `sdk/ps1/src/ps1.c` and
`ps1_sio0.c` and both include directories to your PS1 build. In the
loader repository, `third_party/devlink-protocol/` is a synced copy
(`tools/check_protocol_sync.sh` checks it against this tree) and the
`devlink-ps1-ttytest` target is a complete example: it mirrors its screen log
to TTY, echoes input and understands `flood [KIB]` and `stats`.

On the host, the `devlink_ps1` CMake target builds the same device for
tests (`tests/test_device.c`).
