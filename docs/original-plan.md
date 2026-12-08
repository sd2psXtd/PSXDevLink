# **PSX DevLink – PS1/PS2 hardware development interface**

I would approach this as a **unified development interface for both PlayStation generations**, rather than simply adding another executable upload command to MMCE.

Working title: **PSX DevLink**.

The long-term goal should be to provide something comparable to a USB Gecko combined with PS2Link, specifically designed for automated development on real hardware. An agent should be able to compile an application, deploy it, execute it, retrieve its output, evaluate the results and iterate without requiring human interaction during normal operation.

The sd2psXtd hardware is particularly suitable for this because it already provides the necessary USB interface, programmable SIO implementations and dual-core architecture.

## **1. Overall architecture**

Identical host API and logical protocol for both consoles, with platform-specific SIO drivers and executable loaders.

The most important architectural decision is to keep the firmware largely **console-agnostic at the application-protocol level**.

The RP2040 should not need to understand PS-X EXE files, ELF files, IRX modules or debugger commands. It should primarily provide a reliable, bidirectional communication bridge between the PC and the console.

This also makes the protocol implementable by other memory-card emulators in the future.

## **2. Functional scope**

| Feature                       | PS1                       | PS2            |
| ----------------------------- | ------------------------- | -------------- |
| Executable upload             | PS-X EXE                  | EE ELF         |
| IOP module upload             | —                         | IRX            |
| Remote execution              | Yes                       | Yes            |
| Command-line arguments        | Supported by launcher ABI | Yes            |
| Debug/TTY output              | Yes                       | EE and IOP     |
| Bidirectional communication   | Yes                       | Yes            |
| Host filesystem               | Later                     | `host:` device |
| Application restart           | Conditional               | Conditional    |
| Memory read/write             | Planned                   | Planned        |
| Exception reporting           | Planned                   | Planned        |
| Hardware breakpoint debugging | Later                     | Later          |
| Automated testing             | Yes                       | Yes            |
| GDB integration               | Optional                  | Optional       |

I would specifically design the communication protocol to accommodate all of these features, but not require implementing the full debugger before the executable deployment workflow is functional.

## **3. SIO protocol**

### **3.1 Dedicated device identifier**

I would strongly prefer a new top-level device identifier rather than extending the existing `0x81` memory-card protocol or the MMCEMAN protocol.

PS1 and PS2 share several device identifiers on their respective buses:

| Identifier | Existing purpose                | Availability |
| ---------- | ------------------------------- | ------------ |
| `0x01`     | Controller                      | Occupied     |
| `0x21`     | Net Yaroze / PS2 multitap       | Occupied     |
| `0x61`     | PS2 DVD remote                  | Occupied     |
| `0x81`     | Memory card                     | Occupied     |
| `0x8B`     | PS2 MMCEMAN                     | Occupied     |
| `0x8D`     | **Proposed DevLink identifier** | Candidate    |

The standard identifiers are documented in PSX-SPX. I additionally checked the PS1 and PS2 command dispatchers in your firmware's `develop` branch. Neither currently implements `0x8D`.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://psx-spx.consoledev.net\&sz=32)

psx-spx



Relevant firmware sources:

- [PS1 memory-card dispatcher](https://github.com/sd2psXtd/firmware/blob/develop/src/ps1/ps1_memory_card.c?utm_source=chatgpt.com)
- [PS2 memory-card dispatcher](https://github.com/sd2psXtd/firmware/blob/develop/src/ps2/card_emu/ps2_memory_card.c?utm_source=chatgpt.com)

I would provisionally define:

```
#define DEVLINK_SIO_IDENTIFIER 0x8D
```

However, before permanently allocating this identifier, the implementation agent must check additional third-party peripherals, MemCard PRO extensions, MMCE implementations, PS2 multitap addressing and SIO2 hardware behavior. I found no documented collision in the sources checked, but that is not proof of universal availability.

Having a dedicated identifier provides several advantages:

- Normal memory-card functionality remains available.
- DevLink does not depend on MMCE.
- PS1 and PS2 can use an identical logical protocol.
- Other memory-card emulator manufacturers can implement it independently.
- It does not consume any standard memory-card subcommands.
- It could eventually be used by a dedicated, inexpensive development adapter without an SD card or PSRAM.

### **3.2 Transport model**

One fundamental limitation is that both consoles are the bus master.

The RP2040 cannot initiate a transaction to the PlayStation. Consequently, what appears to be a push operation from the PC must internally be implemented as a polling mechanism on the console.

The communication should be full duplex wherever possible. During an executable upload, the console should simultaneously be able to send debug output, acknowledgements or status information back to the PC.

### **3.3 Protocol layering**

I would introduce three layers:

| Layer              | Responsibility                                                            |
| ------------------ | ------------------------------------------------------------------------- |
| Physical transport | PS1 SIO0, PS2 SIO2 or USB                                                 |
| Reliable link      | Framing, CRC, sequencing, retransmission, flow control                    |
| DevLink protocol   | Executable loading, logging, debugging, file access and execution control |

Only the physical transport layer should differ significantly between PS1 and PS2.

### **3.4 SIO packet format**

For the initial implementation, use fixed-size, full-duplex exchanges. This simplifies both the RP2040 implementation and the PS2 SIO2 DMA implementation.

Start with a total transaction length of 128 bytes, including the identifier.

| Offset    | Size    | Description                                |
| --------- | ------- | ------------------------------------------ |
| 0         | 1       | Device identifier `0x8D` / turnaround byte |
| 1         | 2       | Protocol magic `DL`                        |
| 3         | 1       | Protocol version                           |
| 4         | 1       | Frame type                                 |
| 5         | 4       | Link session ID                            |
| 9         | 2       | Sequence number                            |
| 11        | 2       | Acknowledgement number                     |
| 13        | 2       | Payload length                             |
| 15        | 2       | Flags                                      |
| 17        | 107     | Payload and padding                        |
| 124       | 4       | CRC32                                      |
| **Total** | **128** |                                            |

All multibyte values shall be little-endian. The CRC should use CRC-32/ISO-HDLC over the header, payload and zero-filled padding, excluding the identifier and CRC itself.

Frame types:

```
typedef enum {
    DEVLINK_FRAME_IDLE  = 0x00,
    DEVLINK_FRAME_HELLO = 0x01,
    DEVLINK_FRAME_DATA  = 0x02,
    DEVLINK_FRAME_ACK   = 0x03,
    DEVLINK_FRAME_RESET = 0x04
} devlink_frame_type_t;
```

The implementation should support:

- Independent sequence numbers for both directions.
- Duplicate detection and retransmission.
- Explicit receiver flow control.
- Session invalidation after resets.
- Incomplete transaction detection.
- Negotiable larger packet sizes in later protocol revisions.

For version 1, a stop-and-wait mechanism in each direction is sufficient. Acknowledgements should be piggybacked on subsequent transactions.

**Important timing consideration:** The response to a SIO transaction must already be prepared before the relevant bytes are clocked out. Do not design the protocol around the assumption that a complete request can be parsed and answered within the same transaction.

The proposed packet length and turnaround alignment must be validated on actual SIO2 hardware before the wire format is frozen.

### **3.5 Application-level commands**

I would define a common application protocol on top of the reliable link.

| Command ID      | Command         | Purpose                             |
| --------------- | --------------- | ----------------------------------- |
| `0x0001`        | `GET_INFO`      | Console, launcher and capabilities  |
| `0x0002`        | `PING`          | Connection health                   |
| `0x0003`        | `GET_STATUS`    | Current execution state             |
| `0x0100`        | `UPLOAD_BEGIN`  | Initiate executable upload          |
| `0x0101`        | `UPLOAD_DATA`   | Transfer executable data            |
| `0x0102`        | `UPLOAD_END`    | Validate and finalize upload        |
| `0x0103`        | `UPLOAD_ABORT`  | Cancel upload                       |
| `0x0104`        | `EXECUTE`       | Execute uploaded application        |
| `0x0105`        | `TERMINATE`     | Cooperative application termination |
| `0x0106`        | `RESTART`       | Restart launcher where supported    |
| `0x0200`        | `TTY_OUT`       | Console debug output                |
| `0x0201`        | `TTY_IN`        | Host input                          |
| `0x0202`        | `EVENT`         | Structured application event        |
| `0x0300`        | `MEM_READ`      | Read memory                         |
| `0x0301`        | `MEM_WRITE`     | Write memory                        |
| `0x0302`        | `REG_READ`      | Read CPU registers                  |
| `0x0303`        | `REG_WRITE`     | Write CPU registers                 |
| `0x0304`        | `BREAK`         | Suspend execution                   |
| `0x0305`        | `CONTINUE`      | Resume execution                    |
| `0x0400–0x04FF` | File operations | Host filesystem                     |
| `0x0500–0x05FF` | Test operations | Automated hardware testing          |

Commands that have not yet been implemented should return `NOT_SUPPORTED`. Their presence in the specification does not imply they are required for the initial release.

Executable targets should be explicitly defined:

```
typedef enum {
    DEVLINK_TARGET_PS1_EXE = 0x01,
    DEVLINK_TARGET_PS2_EE  = 0x02,
    DEVLINK_TARGET_PS2_IOP = 0x03
} devlink_target_t;
```

Each application request should carry a request ID. Upload and execution requests additionally need a unique run ID so that an automated development agent can associate messages and results with the correct execution.

## **4. sd2psXtd firmware implementation**

After looking at the current firmware architecture, I would avoid introducing another independent PIO implementation initially.

Your existing PS1 and PS2 backend abstraction is already suitable for this purpose.

### **Proposed source structure**

```
src/
├── devlink/
│   ├── CMakeLists.txt
│   ├── devlink.c
│   ├── devlink.h
│   ├── devlink_protocol.c
│   ├── devlink_protocol.h
│   ├── devlink_sio.c
│   ├── devlink_sio.h
│   ├── devlink_queue.c
│   └── devlink_queue.h
│
├── usb/
│   ├── usb_devlink.c
│   └── usb_devlink.h
│
├── ps1/
│   └── ps1_memory_card.c
│
└── ps2/
    └── card_emu/
        └── ps2_memory_card.c
```

### **4.1 Integration into existing card emulation**

Conceptually, both dispatchers receive an additional branch:

```
else if (cmd == DEVLINK_SIO_IDENTIFIER) {
    if (devlink_is_enabled()) {
        devlink_handle_transaction(&transport);
    }
}
```

The common DevLink implementation receives a minimal transport abstraction:

```
typedef struct {
    int  (*receive_byte)(uint8_t *value);
    int  (*send_byte)(uint8_t value);
    bool (*transaction_aborted)(void);
} devlink_sio_ops_t;
```

The existing PS1 and PS2 backends are adapted to this interface.

There should be no duplication of packet parsing or application message handling between PS1 and PS2.

### **4.2 Core separation**

## **Core 0**

Non-real-time processing

- TinyUSB
- USB framing
- Connection management
- GUI and settings
- USB-side flow control
- Inter-core queues

## **Core 1**

Real-time communication

- SIO / SIO2
- PIO FIFOs
- ACK timing
- DevLink packet exchange
- CRC verification
- Inter-core queues

Communication between the cores should use bounded single-producer/single-consumer queues with explicit memory ordering.

The SIO handler must never wait for the PC, USB, SD card or an operation on Core 0.

If no data is available, simply return an idle frame. If an inbound queue is full, advertise backpressure without acknowledging data that could not be stored.

### **4.3 USB interface**

I recommend adding a **second CDC interface** for DevLink in the normal console-connected USB profile.

| Interface | Purpose                             |
| --------- | ----------------------------------- |
| CDC 0     | Existing sd2psXtd logs and commands |
| CDC 1     | Binary DevLink protocol             |

The current `develop` branch configures one CDC instance in `tusb_config.h`, and the normal USB configuration contains CDC plus the reset interface. This makes a second CDC interface a reasonable starting point, subject to endpoint and USB buffer validation.

Relevant sources:

- [USB descriptors](https://github.com/sd2psXtd/firmware/blob/develop/src/usb/usb_descriptors.c?utm_source=chatgpt.com)
- [TinyUSB configuration](https://github.com/sd2psXtd/firmware/blob/develop/src/usb/tusb_config.h?utm_source=chatgpt.com)
- [USB session management](https://github.com/sd2psXtd/firmware/blob/develop/src/usb/usb_session.h?utm_source=chatgpt.com)

This is preferable to multiplexing the existing serial console because firmware logs must not contaminate the binary data stream.

A vendor-specific bulk interface could be introduced later if benchmarks reveal limitations with CDC.

USB framing should support partial reads and writes. COBS framing with a CRC is a reasonable solution.

### **4.4 Memory requirements**

There is no reason to buffer an entire executable on the RP2040.

| Component                   | Initial RAM budget |
| --------------------------- | ------------------ |
| Host-to-console queue       | 8 KiB              |
| Console-to-host queue       | 8 KiB              |
| USB framing buffers         | 2 KiB              |
| SIO packet buffers          | 1 KiB              |
| Protocol state and metadata | 1 KiB              |
| **Estimated total**         | **20 KiB**         |

This is a proposed budget, not a measured allocation.

The implementation should work without PSRAM and without accessing the SD card. This would make it usable on PicoMemcard variants as well.

### **4.5 Electrical safety and regression protection**

There is one particularly important consideration in your current implementation.

The [PS2 PIO backend](https://github.com/sd2psXtd/firmware/blob/develop/src/ps2/card_emu/ps2_card_backend_pio.c?utm_source=chatgpt.com) currently keeps the outputs in a protected state until the console has been identified through the standard PS2 `0x81 0x11` probe.

DevLink must not bypass this protection.

The PS2 launcher should perform the standard probe before attempting DevLink communication. Firmware must reject DevLink traffic while the relevant host-confirmation requirement is not satisfied.

Furthermore:

- DevLink should be opt-in through settings.
- Standard memory-card emulation must remain functional.
- Existing MMCEMAN transfers must not be interrupted.
- USB MCA and mass-storage profiles must not expose an active DevLink bridge.
- Switching console modes must invalidate the current session.
- Do not claim additional PIO state machines or DMA channels in the initial implementation unless necessary.

## **5. PS1 launcher**

The PS1 launcher is probably the most interesting part because it has considerably more restrictive memory and execution constraints than the PS2.

### **5.1 Build targets**

Produce the following artifacts from the same source base:

| Artifact           | Purpose                                |
| ------------------ | -------------------------------------- |
| `devlink-ps1.exe`  | Standard PS-X EXE                      |
| `devlink-ps1.rom`  | Autoboot cheat-cartridge ROM           |
| `libdevlink-ps1.a` | Application-side communication library |
| `devlink-ps1.h`    | Public SDK interface                   |

Optional later target: a launcher packaged using an existing supported memory-card boot mechanism.

I would use PSn00bSDK for the initial implementation, keeping the SIO transport and core launcher logic as independent from the SDK as reasonably possible.

### **5.2 Launcher behavior**

Proposed minimal launcher UI. All functionality must also work without user interaction.

The launcher should automatically detect a compatible adapter in either memory-card slot, establish a session and wait for executable uploads.

There must be no requirement to interact with the controller or menu before launching an executable.

### **5.3 Loading executables**

The PS-X EXE format is particularly suitable for direct streaming. Its 2 KiB header specifies the load address, entry point, initial GP, stack configuration and executable size.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://psx-spx.consoledev.net\&sz=32)

psx-spx+1



The launcher should:

1. Receive and validate the PS-X EXE header.
2. Validate target address ranges and executable size.
3. Check for overlap with the launcher, stack and reserved memory.
4. Stream the executable directly into its destination RAM.
5. Verify the complete upload checksum.
6. Perform required memory initialization.
7. Flush the instruction cache using a validated mechanism.
8. Shut down conflicting launcher resources.
9. Initialize execution registers and transfer control.

The executable should not have to fit twice into PS1 RAM.

### **5.4 Resident versus non-resident launcher**

This requires an explicit design decision.

The PS1 only has 2 MiB of main RAM. Arbitrary applications may overwrite the launcher or any resident debugger.

I would therefore support two operating modes.

**Standalone mode**

Maximum application compatibility. Launcher hands over execution and may cease to exist. Returning to the launcher may require a console reset.

**Development mode**

A reserved memory region contains a resident monitor. Applications are linked to preserve that region and can communicate with or return to the monitor.

The initial resident memory layout could look like this:

Illustrative development-mode layout, not to scale. The application linker script and stack placement must respect the reserved monitor region.

For the initial implementation, 128 KiB is a reasonable upper-bound target for the reserved region. Optimize it later based on actual linker maps.

Applications that do not respect this region must either use the non-resident mode or be explicitly rejected.

### **5.5 Cheat-cartridge ROM**

This would be especially valuable for agentic development.

Instead of having to manually start an executable every time, the PS1 should boot directly into DevLink whenever the cheat cartridge is enabled.

I would investigate the ROM startup and packaging implementations of:

- [Unirom](https://unirom.github.io/?utm_source=chatgpt.com)
- [PCSX-Redux](https://github.com/grumpycoders/pcsx-redux?utm_source=chatgpt.com)
- Existing PS1 expansion-ROM bootstraps.

Unirom already demonstrates booting from several Action Replay, GameShark and Xplorer cartridge variants. A 128 KiB ROM target would cover many common cartridges.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://unirom.github.io\&sz=32)

unirom.github.io+1



The ROM bootstrap should initialize the system, copy the necessary launcher components into RAM and enter the same launcher code used by the normal executable.

Eventually, it may also be worthwhile to investigate executing some launcher components directly from cartridge ROM to reduce the reserved RAM footprint.

The deliverable should initially be a flashable ROM image, not a new universal cartridge flashing tool.

### **5.6 PS1 application SDK**

Provide a small reusable C library:

```
int devlink_init(void);
int devlink_connected(void);

void devlink_poll(void);

int devlink_write(
    const void *data, size_t length);

int devlink_read(
    void *data, size_t length);

int devlink_printf(
    const char *format, ...);

void devlink_test_result(
    const char *name, int result);

void devlink_exit(int exit_code);
```

Support integration with `printf()` and existing SDK logging where possible.

Initially, applications should explicitly call `devlink_poll()`. An interrupt-driven or kernel-resident implementation can follow later.

The library must coordinate access to SIO0 with existing controller and memory-card communication. It must not blindly access SIO registers while another driver owns the bus.

## **6. PS2 launcher**

For the PS2, I would go further than implementing a standalone executable loader.

**I would use PS2Link as the architectural starting point and replace its dependency on Ethernet with DevLink.**

PS2Link already provides executable launching, IOP module loading and host-side integration. Its companion `ps2client` supports commands such as `execee`, `execiop` and `reset`.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://github.com\&sz=32)

GitHub+2



### **6.1 Architecture**

The IOP owns SIO2 and normally provides EE-side services through SIF RPC. DevLink should follow that existing architecture.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://ps2build.dev\&sz=32)

PS2BUILD



I would separate transport, filesystem and TTY functionality logically, but they could initially be built into one IRX to simplify deployment.

### **6.2 Build targets**

| Artifact           | Purpose                        |
| ------------------ | ------------------------------ |
| `devlink-ps2.elf`  | Main launcher                  |
| `devlink.irx`      | SIO2 transport and IOP service |
| `devlinkfs.irx`    | Host filesystem                |
| `devlinktty.irx`   | Console logging                |
| `libdevlink-ee.a`  | EE application SDK             |
| `libdevlink-iop.a` | IOP application SDK            |

The launcher should embed all required custom IRX modules so that a single ELF is sufficient to start it.

It should be launchable by existing PS2 homebrew boot environments and configurable as the default application for an unattended development console.

### **6.3 EE executable loading**

Reuse the existing PS2Link execution approach wherever appropriate.

The launcher should accept ordinary PS2 ELF executables without requiring developers to convert them into a custom binary format.

The implementation agent should investigate:

- PS2Link's EE executable loading and handover.
- Its high-loading and low-loading variants.
- PS2SDK's ELF loading facilities.
- Loading ELF segments directly into their destination addresses.
- Cache synchronization.
- Argument passing.
- Preserving the IOP-side DevLink service.

The high-loading variant is particularly relevant because ordinary EE applications may overwrite a launcher located in lower application memory. PS2Link already exposes a `LOADHIGH` build option.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://github.com\&sz=32)

GitHub



As with PS1, no arbitrary ELF should be allowed to overwrite an active loader while the transfer is still in progress.

### **6.4 IOP executable loading**

The PS2 launcher shall also support uploading IRX modules independently of EE execution.

For example:

```
devlink execiop build/my_driver.irx
devlink execiop build/mmceman.irx
devlink execiop build/test_module.irx arg1 arg2
```

The IRX loader should:

- Load an uploaded module from a bounded memory buffer or host-backed source.
- Use PS2SDK module-loading functions.
- Support module arguments.
- Return the module ID and start result.
- Report module-loading errors.
- Support unloading or stopping modules where the module and platform permit it.

This would be particularly useful when developing IOP modules such as MMCEMAN or low-level device drivers without rebuilding or relaunching the complete EE application every time.

### **6.5 Host filesystem**

I would consider this a high-priority feature after the basic upload mechanism works.

PS2Link's `host:` device allows applications to access files on the development PC. DevLink should eventually provide the same functionality.

```
int fd = open("host:assets/texture.bin", O_RDONLY);
```

From the development PC:

```
devlink serve --root ./build
```

The advantage is that an agent can repeatedly change assets, configuration files and executables without copying anything to a physical memory card or SD card.

The host filesystem must be restricted to an explicitly configured directory, with path traversal protection and read-only access by default.

### **6.6 Handling IOP resets**

This is the biggest architectural limitation of the PS2 approach.

Many PS2 applications reset the IOP during startup. This would unload the DevLink driver and destroy the communication channel.

I would define three compatibility levels:

| Level          | Behavior                                       |
| -------------- | ---------------------------------------------- |
| Standalone     | Executable runs; DevLink may disconnect        |
| DevLink-aware  | Application preserves DevLink IOP modules      |
| Reinitializing | Application reloads DevLink after an IOP reset |

The SDK should eventually make reinitialization straightforward.

The transport must not treat a temporary IOP reset as successful application termination. It should report a connection loss and attempt session reestablishment when the driver becomes available again.

## **7. PC-side tooling**

I would implement the initial host tooling in Python, using `pyserial` and a proper reusable library underneath the CLI.

The host tool should run on Windows, Linux and macOS.

### **7.1 CLI specification**

```
# Detect all connected development adapters
devlink discover

# Query a connected console
devlink info

# Wait for the console launcher
devlink wait --timeout 30

# PS1 executable
devlink run build/main.exe

# PS2 EE executable
devlink execee build/main.elf

# PS2 IOP module
devlink execiop build/module.irx

# Upload without executing
devlink upload build/main.elf

# Execute previously uploaded artifact
devlink execute

# Show console output
devlink monitor

# Request a launcher restart
devlink reset

# Run an automated test
devlink test build/test.exe --timeout 30 --json

# Measure transport performance
devlink benchmark
```

Both console types should support the generic `run` command, which automatically determines the target from the executable format.

### **7.2 Machine-readable results**

Every relevant CLI command must support JSON output.

For example:

```
{
  "run_id": "run-0042",
  "platform": "ps2",
  "target": "iop",
  "artifact": "build/mmceman.irx",
  "upload": {
    "bytes": 65536,
    "verified": true
  },
  "execution": {
    "status": "started",
    "module_id": 12
  },
  "errors": []
}
```

This is much more useful to a development agent than relying on parsing arbitrary human-readable terminal output.

Standardized exit codes:

| Exit code | Meaning                       |
| --------- | ----------------------------- |
| 0         | Requested operation succeeded |
| 1         | General error                 |
| 2         | Adapter not found             |
| 3         | Console not responding        |
| 4         | Transfer failed               |
| 5         | Invalid executable            |
| 6         | Execution failed              |
| 7         | Timeout                       |
| 8         | Application test failed       |
| 9         | Console disconnected          |
| 10        | Operation not supported       |

An executable having started must not automatically be interpreted as a successful test.

### **7.3 Background service**

I would eventually introduce a local `devlinkd` daemon.

Without this, each invocation of the CLI may reopen the USB serial interface, lose pending debug output or interfere with an existing session.

```
devlink CLI ─────────┐
                     │
DevLink MCP server ──┼── devlinkd ── USB
                     │
VS Code extension ───┘
```

The daemon maintains the connection, records logs and manages execution sessions.

Multiple clients can subscribe to logs, but only one client should control an active execution session at a time.

## **8. Agentic development integration**

This is where the project becomes considerably more useful than just another console uploader.

### **8.1 MCP server**

The MCP server should be a thin wrapper around the same host library used by the CLI.

| MCP tool             | Purpose                               |
| -------------------- | ------------------------------------- |
| `list_devices`       | Discover consoles                     |
| `get_device_info`    | Query capabilities                    |
| `get_console_state`  | Current execution state               |
| `upload_executable`  | Upload a local artifact               |
| `run_executable`     | Deploy and run                        |
| `load_iop_module`    | Start an IRX                          |
| `get_console_output` | Read structured logs                  |
| `wait_for_event`     | Wait for application event            |
| `run_hardware_test`  | Execute test and collect results      |
| `reset_console`      | Request supported reset operation     |
| `read_memory`        | Inspect memory, later                 |
| `write_memory`       | Modify memory, later                  |
| `get_crash_report`   | Retrieve exception information, later |

This would allow Codex, OpenCode or another development agent to directly interact with physical PlayStation hardware.

### **8.2 Structured hardware tests**

The application SDK should provide a simple hardware testing interface.

For example:

```
int main(void)
{
    devlink_init();

    DEVLINK_TEST_BEGIN("sio_transfer");

    DEVLINK_ASSERT(
        test_device_detection());

    DEVLINK_ASSERT(
        test_read_operation());

    DEVLINK_ASSERT(
        test_write_operation());

    DEVLINK_TEST_END();

    devlink_exit(0);
}
```

The test result is returned to the PC as structured events, rather than only as a series of `printf()` messages.

The agent receives something like:

```
{
  "suite": "sio_transfer",
  "tests": [
    {
      "name": "device_detection",
      "passed": true
    },
    {
      "name": "read_operation",
      "passed": true
    },
    {
      "name": "write_operation",
      "passed": false
    }
  ],
  "status": "failed"
}
```

It can then correlate the failing operation with the source code, make a change, rebuild and rerun the test.

For your MMCE development specifically, this would enable automated hardware regression tests for filesystem operations, SIO timing, protocol implementations and IOP drivers.&#x20;

### **8.3 Crash handling and automated recovery**

The protocol should distinguish the following console states:

```
DISCONNECTED
WAITING_FOR_LAUNCHER
READY
UPLOADING
VERIFYING
EXECUTING
RUNNING
TEST_PASSED
TEST_FAILED
CRASHED
UNRESPONSIVE
```

Eventually, the resident monitor should capture exception details, including the program counter, cause register, general-purpose registers and relevant stack contents.

The host should retain the original ELF and symbol files, allowing it to automatically symbolize crash addresses.

For example:

```
Exception: Address error
PC:        0x800145A8
Function:  mmce_read_sector
Source:    mmce.c:142
```

There is, however, a fundamental limitation: **a completely frozen console cannot necessarily be recovered through its memory-card slot.**

For genuinely unattended development, I would consider adding an optional hardware reset interface in a later revision.

With the PS1 autoboot cartridge and a remotely controllable reset, even applications that completely destroy RAM or lock up the CPU could be tested repeatedly without human intervention.

A launcher restart, IOP reset and physical console reset should be represented as distinct capabilities in the protocol.

## **9. Performance targets**

Using the previously observed approximately 135 kB/s MMCE sequential read performance as a reference, a reasonably efficient DevLink implementation should be useful even on the PS1. The actual DevLink throughput will depend heavily on packet size, polling, ACK timing and framing overhead.

### **Executable upload performance estimator**

Illustrative payload throughput, adjustable to measured hardware performance.

Executable size

128 KiB512 KiB1 MiB4 MiB

**PS1 throughput**

100 KiB/s

**PS2 throughput**

500 KiB/s

PS1

## **10.24 s**

PS2

## **2.05 s**

Excludes startup, verification and execution overhead. Large PS1 executables are additionally constrained by the reserved launcher and kernel memory.

Suggested engineering targets:

| Metric                          | PS1        | PS2        |
| ------------------------------- | ---------- | ---------- |
| Initial payload throughput goal | 50 KiB/s   | 200 KiB/s  |
| Optimized throughput goal       | 100+ KiB/s | 500+ KiB/s |
| Idle polling interval           | 10 ms      | 5 ms       |
| Active transfer polling         | Continuous | Continuous |
| Additional firmware RAM budget  | 20 KiB     | 20 KiB     |

These are targets for the implementation and benchmarking, not verified performance figures.

Optimization should focus on larger packets, pipelined acknowledgements, SIO2 DMA, direct loading into destination memory and avoiding unnecessary copying.

Compression could also be beneficial, but I would not introduce it until uncompressed transfers are reliable.

## **10. Repository structure**

I would create an independent repository for the project rather than putting the launchers and host tools inside the sd2psXtd firmware repository.

```
psx-devlink/
├── AGENTS.md
├── README.md
├── LICENSE
│
├── docs/
│   ├── architecture.md
│   ├── protocol.md
│   ├── sio-identifiers.md
│   ├── ps1-memory-layout.md
│   ├── ps2-integration.md
│   └── hardware-testing.md
│
├── common/
│   ├── include/
│   ├── protocol/
│   └── test-vectors/
│
├── firmware/
│   └── rp2040/
│
├── ps1/
│   ├── launcher/
│   ├── rom/
│   ├── sdk/
│   └── examples/
│
├── ps2/
│   ├── launcher/
│   ├── iop/
│   ├── ee/
│   ├── sdk/
│   └── examples/
│
├── host/
│   ├── devlink/
│   ├── cli/
│   ├── daemon/
│   └── mcp/
│
├── tests/
│   ├── protocol/
│   ├── simulated-device/
│   └── hardware/
│
├── .devcontainer/
└── .github/workflows/
```

The shared protocol definitions and portable C implementation could be included in sd2psXtd through a Git submodule or another pinned dependency.

This makes DevLink an independent open standard rather than an sd2psXtd-specific extension.

## **11. Agentic implementation plan**

I would divide the implementation into independent work packages, allowing several coding agents to work concurrently after the protocol is agreed upon.

### **Implementation dependencies**

WP2–WP5 can proceed in parallel using the common protocol and simulated endpoints.

### **Work package checklist**

0/9 complete

**WP0 — Research and protocol definition**

Verify device identifiers, SIO timing, SIO2 packet limits, electrical safety, USB endpoint availability, PS2Link and cheat-cartridge ROM formats.

Acceptance: Documented identifier allocation and protocol decisions.

**WP1 — Shared protocol implementation**

Portable C framing, CRC, retransmission, flow control, session management, Python interoperability and golden test vectors.

Acceptance: Host-native unit tests and simulated full-duplex communication pass.

**WP2 — sd2psXtd firmware**

Shared SIO handler, dispatcher integration, inter-core queues, USB interface and opt-in setting.

Acceptance: Simulated transfers work; firmware builds for supported boards; existing card functionality is preserved.

**WP3 — PS1 launcher**

SIO0 transport, PS-X EXE parsing, streaming loader, startup UI, linker layout and cheat-cartridge ROM packaging.

Acceptance: Normal EXE and ROM artifacts build; uploaded test executable runs.

**WP4 — PS2 launcher**

SIO2 IOP driver, SIF RPC, PS2Link adaptation, EE ELF and IOP IRX execution.

Acceptance: EE and IOP test applications can be uploaded and started.

**WP5 — Host CLI**

Python client, device discovery, upload, execution, monitoring, status, benchmarking and JSON output.

Acceptance: End-to-end tests pass against simulated adapter and console.

**WP6 — Hardware validation**

Validate real SIO timings, packet sizes, electrical safeguards, transfer integrity, resets, throughput and regression scenarios.

Acceptance: PS1 and PS2 complete repeated executable uploads on real hardware.

**WP7 — Agent integration**

Application SDKs, structured test events, daemon, MCP server and example automated development workflows.

Acceptance: An agent can build, deploy, execute and evaluate a hardware test.

**WP8 — Advanced debugging**

Resident monitor, exception reporting, memory inspection, register access, GDB evaluation and optional hardware reset.

Acceptance: Supported applications can be debugged and recovered remotely.

## **12. Master prompt for the implementation agent**

I would give the orchestrating agent the following instructions together with this specification.

# PSX DevLink — Implementation Assignment

Implement PSX DevLink, a unified PlayStation 1 and PlayStation 2 hardware development interface using a custom SIO protocol over the memory-card slot and USB communication through an RP2040-based memory-card emulator.

The project shall enable autonomous development agents to compile, upload, execute, test and debug applications on real PlayStation hardware.

## Source repositories

Use the following projects as implementation references:

- [https://github.com/sd2psXtd/firmware](https://github.com/sd2psXtd/firmware) — develop branch
- [https://github.com/ps2dev/ps2link](https://github.com/ps2dev/ps2link)
- [https://github.com/ps2dev/ps2client](https://github.com/ps2dev/ps2client)
- [https://github.com/ps2dev/ps2sdk](https://github.com/ps2dev/ps2sdk)
- [https://github.com/Lameguy64/PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK)
- [https://github.com/grumpycoders/pcsx-redux](https://github.com/grumpycoders/pcsx-redux)
- Unirom and its associated cheat-cartridge ROM implementation

Record the exact upstream revisions and applicable licenses.

## Implementation principles

- Share the application protocol between PS1 and PS2.
- Use a dedicated SIO device identifier independent of standard memory-card commands.
- Treat 0x8D as a provisional identifier until collision checks and hardware feasibility validation are complete.
- Reuse the existing sd2psXtd PS1 and PS2 backend abstractions wherever possible.
- Keep changes to existing memory-card emulation minimally invasive.
- Preserve all existing electrical safety mechanisms.
- Keep USB communication on Core 0 and SIO communication on Core 1.
- Never block the SIO handler while waiting for USB communication, filesystem operations or host-side processing.
- Do not require PSRAM or an SD card for DevLink operation.
- Support bounded buffering, reliable transfers, session management, flow control and clean cancellation.
- Do not modify or persistently write user memory-card contents as part of executable deployment.
- Keep the implementation portable to other memory-card emulator hardware.

## Deliverables

1. A versioned protocol specification and shared portable protocol library.
2. An sd2psXtd firmware integration.
3. A PS1 launcher as a normal PS-X EXE.
4. A PS1 launcher packaged as an autoboot cheat-cartridge ROM.
5. A PS2 launcher supporting EE ELF and IOP IRX execution.
6. Reusable PS1, PS2 EE and PS2 IOP application libraries.
7. A cross-platform Python CLI with machine-readable output.
8. A simulated adapter and console for automated integration testing.
9. A local connection daemon and MCP server for agentic development.
10. Example applications, hardware tests and build instructions.

## Execution strategy

Begin with research and the protocol definition. Verify identifier allocations, hardware requirements and existing implementation details before freezing the wire protocol.

Once the protocol contract is available, delegate the firmware, PS1 launcher, PS2 launcher and host tooling to separate implementation agents.

All agents must use the same protocol definitions and interoperability test vectors.

Reuse existing PS2Link execution functionality where appropriate instead of unnecessarily reimplementing proven functionality. Separate the existing network transport from executable loading, TTY and host filesystem behavior.

For PS1, implement the standalone launcher first, then the cartridge ROM variant and resident monitor.

Use simulated endpoints to test all components independently before requiring real hardware.

## Testing requirements

Test at least:

- Successful uploads in both directions.
- Invalid CRCs and malformed packets.
- Truncated SIO transactions.
- USB disconnection during uploads.
- Console resets during uploads.
- Duplicate packets and lost acknowledgements.
- Queue exhaustion and flow control.
- Executables with invalid headers and overlapping memory regions.
- Repeated executable deployment.
- EE ELF and IOP IRX execution.
- Continued normal memory-card operation.
- Continued MMCEMAN operation.
- Correct electrical safety behavior.
- Structured logging and automated hardware test reporting.

Never report a hardware test as passed unless it has actually been executed on the relevant hardware. Keep simulated results distinct from real hardware results.

## Scope management

Prioritize reliable executable deployment and bidirectional logging.

Do not delay the first functional release for GDB integration, a graphical host interface, advanced breakpoint handling or universal crash recovery.

Document unsupported operations and architectural limitations.

At the end of each work package, provide the implementation, tests, reproducible build instructions, known limitations and remaining hardware validation requirements.

The final project must be maintainable by humans and suitable for independent adoption by other developers and hardware manufacturers.

## **13. Recommended release strategy**

| Capability              | v0.1 | v0.2 | v0.3 | v1.0 |
| ----------------------- | ---- | ---- | ---- | ---- |
| Shared SIO protocol     |      |      |      |      |
| PS1 EXE upload          |      |      |      |      |
| PS2 EE ELF upload       |      |      |      |      |
| PS2 IOP IRX upload      |      |      |      |      |
| Bidirectional TTY       |      |      |      |      |
| PS1 cheat-cartridge ROM | —    |      |      |      |
| PS2 host filesystem     | —    |      |      |      |
| Application SDKs        | —    |      |      |      |
| MCP server              | —    | —    |      |      |
| Automated testing       | —    | —    |      |      |
| Resident debugger       | —    | —    | —    |      |
| Exception reporting     | —    | —    | —    |      |

## **14. Estimated implementation complexity**

| Component               | Relative complexity |
| ----------------------- | ------------------- |
| Shared protocol         | Medium              |
| RP2040 integration      | Medium              |
| PS1 standalone launcher | Medium–high         |
| PS1 cartridge ROM       | Medium–high         |
| PS2Link adaptation      | High                |
| Python CLI              | Low                 |
| MCP server              | Low                 |
| Resident debugging      | Very high           |

The most difficult aspects are unlikely to be the protocol or RP2040 firmware itself. They will be maintaining communication after arbitrary applications take control of the console, handling memory overlap on the PS1 and surviving IOP resets on the PS2.

The identifier allocation, proposed packet dimensions, second USB CDC interface, memory budgets and throughput targets remain engineering decisions that require validation. I inspected the existing sd2psXtd source, but have not compiled or tested any of these proposed changes.

**My preferred end result would be a dedicated PS1 and PS2 development station permanently connected to a PC through sd2psXtd.** Combined with the MCP server, an agent could develop and validate low-level console software directly on original hardware rather than relying exclusively on emulators. That is the feature that would make this considerably more valuable than a conventional executable uploader.