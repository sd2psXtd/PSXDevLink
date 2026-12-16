/* Peripheral ownership, the application memory contract and the hand-off. */
#include "loader.h"
#include "regs.h"
#include "text.h"

#include <string.h>

extern char __dl_bss_end[];
extern uint32_t dl_ps1_irq_off(void);
extern void dl_ps1_irq_restore(uint32_t status);
#ifdef DL_PS1_CARTRIDGE
extern void dl_ps1_raw_flush_cache(void);
#else
extern void dl_ps1_bios_flush_cache(void);
#endif
extern void dl_ps1_jump(uint32_t entry, uint32_t gp, uint32_t sp, size_t argc,
                        const char *const *argv) __attribute__((noreturn));

static uint16_t original_mask, original_mode, original_baud;
static uint16_t original_timer2_mode, original_timer2_target;

void dl_peripherals_save(void)
{
    original_mask = IRQ_MASK;
    original_mode = SIO0_MODE;
    original_baud = SIO0_BAUD;
    original_timer2_mode = TIMER2_MODE;             /* Owned by the MMCE SDK. */
    original_timer2_target = TIMER2_TARGET;
    IRQ_MASK = 0;                                   /* Own SIO0 without BIOS IRQ users. */
}

/* Everything except the interrupt mask, which the caller restores last. */
static void restore_devices(void)
{
    SIO0_CTRL = 0;
    SIO0_MODE = original_mode;
    SIO0_BAUD = original_baud;
    IRQ_STATUS = (uint16_t)~IRQ_SIO0;
    TIMER2_MODE = original_timer2_mode;
    TIMER2_TARGET = original_timer2_target;
}

void dl_peripherals_restore(void)
{
    restore_devices();
    IRQ_MASK = original_mask;
}

static bool write_image(void *context, uint32_t address, const uint8_t *data, size_t size)
{
    (void)context;
    memcpy((void *)(uintptr_t)address, data, size);
    return true;
}

static bool zero_image(void *context, uint32_t address, size_t size)
{
    (void)context;
    memset((void *)(uintptr_t)address, 0, size);
    return true;
}

const struct dl_psx_exe_memory *dl_application_memory(void)
{
    static const struct dl_psx_exe_memory application_ram = {
        .start = DL_PSX_APP_RAM_MIN,
        .end = DL_PSX_MONITOR_START,
        .default_sp = DL_PSX_MONITOR_START,
        .stack_reserve = 4096,
        .write = write_image,
        .zero = zero_image,
        /* Executable data and argv remain below this linker boundary. The
           monitor stops using its own stack in dl_ps1_jump before entry. */
        .reclaimable_stack_start = (uint32_t)(uintptr_t)__dl_bss_end,
    };
    return &application_ram;
}

void dl_launch(const struct dl_psx_exe_plan *plan, size_t argc, const char *const *argv)
{
    dl_log("START PC %08X GP %08X SP %08X ARGC %u", (unsigned)plan->pc, (unsigned)plan->gp,
           (unsigned)plan->sp, (unsigned)argc);
    restore_devices();
    uint32_t status = dl_ps1_irq_off();
#ifdef DL_PS1_CARTRIDGE
    dl_ps1_raw_flush_cache();
#else
    dl_ps1_bios_flush_cache();
#endif
    IRQ_MASK = original_mask;
    dl_ps1_irq_restore(status);
    dl_ps1_jump(plan->pc, plan->gp, plan->sp, argc, argv);
}

void dl_stop(const char *message)
{
    dl_text_status(DL_COLOR_ERROR, "STOPPED - RESET THE CONSOLE");
    dl_log("%s", message);
    for (;;)
        __asm__ volatile("nop");
}
