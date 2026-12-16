/* DevLink monitor entry: banner, then poll the DevLink adapter until the host
   uploads and starts an executable. Called from src/hw/startup.S. */
#include "loader.h"
#include "regs.h"
#include "text.h"

#ifdef DL_PS1_MIDBOOT
#include "cartridge_layout.h"
#endif

extern char __dl_bss_end[];

#ifndef DL_PS1_IDENTITY
#define DL_PS1_IDENTITY "PS1 DevLink loader"
#endif

static dl_device device;
static dl_ps1_launcher launcher;
static struct dl_ps1_execution execution;
static const char *arguments[sizeof(execution.arguments) + 1];

static size_t execution_argv(void)
{
    size_t count = 0;
    for (size_t i = 0; i < execution.arguments_length; ++i)
        if (i == 0 || !execution.arguments[i - 1])
            arguments[count++] = (const char *)execution.arguments + i;
    arguments[count] = NULL;
    return count;
}

static void banner(void)
{
#ifdef DL_PS1_MIDBOOT
    dl_log("PSX DEVLINK CARTRIDGE LOADER (MID-BOOT)");
    dl_log("BIOS KERNEL %s - A0 TABLE %08X", BIOS_A0_TABLE ? "READY" : "MISSING",
           (unsigned)BIOS_A0_TABLE);
    const uint32_t *saved = (const uint32_t *)(uintptr_t)DL_CART_SAVE_AREA;
    dl_log("SHELL ENTRY EPC %08X SP %08X RA %08X", (unsigned)saved[DL_CART_SAVE_EPC / 4],
           (unsigned)saved[29], (unsigned)saved[31]);
    dl_log("FALLBACK AFTER %u MS: BOOT.EXE OR BIOS SHELL", DL_PS1_FALLBACK_MS);
#elif defined(DL_PS1_CARTRIDGE)
    dl_log("PSX DEVLINK CARTRIDGE LOADER (PRE-BOOT)");
#else
    dl_log("PSX DEVLINK LOADER (EXE)");
#endif
    bool paced;
    uint32_t gpustat = dl_text_gpu_status(&paced);
    dl_log("GPU STATUS %08X%s", (unsigned)gpustat, paced ? " - PACED WRITES" : "");
    dl_log("MONITOR %08X-%08X APP %08X-%08X", (unsigned)DL_PSX_MONITOR_START,
           (unsigned)(uintptr_t)__dl_bss_end, (unsigned)DL_PSX_APP_RAM_MIN,
           (unsigned)DL_PSX_MONITOR_START);
    dl_log("SEARCHING FOR DEVLINK: SLOT 2 THEN SLOT 1");
}

static void log_state_change(enum dl_ps1_state *last)
{
    if (launcher.state == *last)
        return;
    if (launcher.state == DL_PS1_RECEIVING)
        dl_log("UPLOAD STARTED: %u BYTES", (unsigned)launcher.loader.file_size);
    else if (launcher.state == DL_PS1_READY)
        dl_log("UPLOAD VERIFIED: PC %08X", (unsigned)launcher.plan.pc);
    else if (*last != DL_PS1_IDLE)
        dl_log("UPLOAD CANCELLED");
    *last = launcher.state;
}

static void log_link(bool *linked, uint32_t *session, bool *seen)
{
    for (unsigned slot = 0; slot < 2; ++slot) {
        if (device.adapter[slot] && !seen[slot]) {
            seen[slot] = true;
            dl_log("DEVLINK ADAPTER FOUND IN SLOT %u", slot + 1);
        }
    }
    bool up = dl_device_linked(&device);
    if (up && (!*linked || device.link.session != *session)) {
        dl_log("LINK UP ON SLOT %u SESSION %08X RELOAD %02X", device.slot + 1,
               (unsigned)device.link.session, (unsigned)device.rate);
    } else if (!up && *linked) {
        dl_log("LINK LOST ON SLOT %u", device.slot + 1);
    }
    /* A new or lost session cancels the upload and any pending execution. */
    if (up != *linked || (up && device.link.session != *session))
        dl_ps1_launcher_reset(&launcher);
    *linked = up;
    *session = device.link.session;
}

/* The on-screen log also goes to DevLink TTY (buffered until a host links). */
static void log_to_tty(const char *line)
{
    size_t length = 0;
    while (line[length])
        ++length;
    dl_device_tty_write(&device, line, length);
    dl_device_tty_write(&device, "\n", 1);
}

void dl_ps1_main(void)
{
    uint32_t seed = ((uint32_t)TIMER0_COUNT << 16) | TIMER1_COUNT;
    dl_ps1_init(&device, dl_ps1_sio0_exchange, NULL, seed);
    dl_log_copy = log_to_tty;
    dl_peripherals_save();
    dl_text_init();
    dl_text_status(DL_COLOR_SEARCH, "DEVLINK: STARTING");
#ifdef DL_PS1_MIDBOOT
    dl_fallback_arm();
#endif
    banner();

    IRQ_STATUS = (uint16_t)~IRQ_SIO0;
    device.identity = DL_PS1_IDENTITY;
    device.slot = DL_PS1_START_SLOT;
    device.handler = dl_ps1_launcher_handle;
    device.handler_context = &launcher;
    dl_ps1_launcher_init(&launcher, dl_application_memory());

    bool linked = false, seen[2] = {false, false};
    uint32_t session = 0;
    enum dl_ps1_state last_state = DL_PS1_IDLE;
    for (;;) {
        dl_status_update(&device, &launcher);
        (void)dl_device_poll(&device);
        log_link(&linked, &session, seen);
        log_state_change(&last_state);
#ifdef DL_PS1_MIDBOOT
        if (dl_fallback_due(device.adapter[0] || device.adapter[1]))
            dl_fallback();
#endif
        if (dl_ps1_launcher_take_execution(&launcher, &device, &execution)) {
            size_t argc = execution_argv();
            dl_log("RUN %u: PC %08X ARGC %u", (unsigned)execution.run,
                   (unsigned)execution.plan.pc, (unsigned)argc);
            (void)dl_device_flush(&device, 64);
            dl_launch(&execution.plan, argc, arguments);
        }
    }
}
