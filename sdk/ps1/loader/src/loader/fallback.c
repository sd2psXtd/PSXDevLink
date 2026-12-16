/* Mid-boot cartridge fallback, used when neither slot holds a DevLink adapter:
   load BOOT.EXE from an MMCE card (slot 1, then 2), or resume the BIOS boot at
   the shell entry with the CPU state saved by the cartridge's mid-boot hook. */
#include "loader.h"
#include "text.h"

#include "mmce/mcfs.h"
#include "sio/sio.h"
#include "util/time.h"

extern void dl_cartridge_resume(void) __attribute__((noreturn));

static uint8_t file_buffer[4096];
static uint32_t search_start;

void dl_fallback_arm(void)
{
    util_time_init();                               /* Timer 2 at CPU/8, also for the SDK. */
    search_start = util_ticks32();
}

/* Call at least every 15 ms (timer 2 wraps after about 15.5 ms). */
bool dl_fallback_due(bool adapter_seen)
{
    return !adapter_seen &&
           util_ticks32() - search_start >= DL_PS1_FALLBACK_MS * (UTIL_TIMER_HZ / 1000u);
}

/* Read BOOT.EXE. Without a loader only measure it (size and CRC).
   *wrote reports whether application RAM may already have been changed. */
static int read_boot_exe(mcfs_t *fs, struct dl_psx_exe *loader, uint32_t *size,
                         uint32_t *crc, bool *wrote)
{
    mcfs_file_t file;
    int error = mcfs_open(fs, "BOOT.EXE", MMCE_FS_OPEN_READ, &file);
    if (error)
        return error;
    uint32_t offset = 0;
    for (;;) {
        uint32_t received = 0;
        error = mcfs_read(fs, &file, file_buffer, sizeof(file_buffer), &received);
        if (received) {
            if (loader) {
                if (offset + received > DL_PSX_EXE_HEADER_SIZE)
                    *wrote = true;
                enum dl_psx_exe_status status =
                    dl_psx_exe_append(loader, offset, file_buffer, received);
                if (status != DL_PSX_EXE_OK) {
                    dl_log("  LOADER REJECTED DATA AT %u (STATUS %u)", (unsigned)offset,
                           (unsigned)status);
                    error = -100;
                    break;
                }
            } else {
                *crc = dl_crc32_update(*crc, file_buffer, received);
            }
            offset += received;
        }
        if (error == MMCE_FS_RESULT_EOF) {
            error = 0;                              /* End of file is the normal exit. */
            break;
        }
        if (error || received < sizeof(file_buffer))
            break;
    }
    int closed = mcfs_close(fs, &file);
    if (!loader)
        *size = offset;
    return error ? error : closed;
}

/* Returns only if this slot has no usable BOOT.EXE and RAM is untouched. */
static void boot_from_mmce(unsigned slot)
{
    mcfs_t fs;
    int error = mcfs_init(&fs, sio_bus_default(), slot);
    if (error) {
        dl_log("SLOT %u: NO MMCE FILESYSTEM (%d)", slot + 1, error);
        return;
    }
    uint32_t size = 0, crc = 0;
    bool wrote = false;
    error = read_boot_exe(&fs, NULL, &size, &crc, &wrote);
    if (error) {
        dl_log("SLOT %u: NO BOOT.EXE (%d)", slot + 1, error);
        return;
    }
    dl_log("SLOT %u: BOOT.EXE %u BYTES CRC %08X", slot + 1, (unsigned)size, (unsigned)crc);
    struct dl_psx_exe loader;
    enum dl_psx_exe_status status = dl_psx_exe_begin(&loader, dl_application_memory(), size, crc);
    if (status != DL_PSX_EXE_OK) {
        dl_log("  NOT A LOADABLE PS-X EXE (STATUS %u)", (unsigned)status);
        return;
    }
    dl_text_status(DL_COLOR_FALLBACK, "FALLBACK: LOADING BOOT.EXE");
    error = read_boot_exe(&fs, &loader, &size, &crc, &wrote);
    struct dl_psx_exe_plan plan;
    if (!error) {
        status = dl_psx_exe_finish(&loader, &plan);
        if (status != DL_PSX_EXE_OK) {
            dl_log("  VERIFICATION FAILED (STATUS %u)", (unsigned)status);
            error = -101;
        }
    } else {
        dl_log("  READ FAILED (%d)", error);
    }
    if (error) {
        if (wrote)
            dl_stop("BOOT.EXE LOAD FAILED AFTER WRITING RAM");
        return;
    }
    static const char *const no_arguments[] = {NULL};
    dl_launch(&plan, 0, no_arguments);
}

void dl_fallback(void)
{
    dl_text_status(DL_COLOR_FALLBACK, "FALLBACK: NO DEVLINK ADAPTER");
    dl_log("NO DEVLINK ADAPTER IN SLOT 1 OR 2 AFTER %u MS", DL_PS1_FALLBACK_MS);
    dl_log("LOOKING FOR BOOT.EXE ON MMCE SLOT 1 THEN 2");
    sio_init();
    for (unsigned slot = 0; slot < 2; ++slot)
        boot_from_mmce(slot);
    dl_text_status(DL_COLOR_FALLBACK, "FALLBACK: CONTINUING BIOS BOOT");
    dl_log("NO BOOT.EXE - CONTINUING THE BIOS BOOT");
    dl_peripherals_restore();
    dl_cartridge_resume();
}
