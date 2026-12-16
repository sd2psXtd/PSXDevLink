#ifndef DL_LOADER_H
#define DL_LOADER_H

/* Internal interface of the DevLink monitor (the loader that runs on the
   console). Module overview: docs/architecture.md.

   main.c      start-up banner and the DevLink poll loop (PS1 SDK device,
               sdk/ps1)
   status.c    status bar text and colour
   launch.c    peripheral save/restore, application RAM, hand-off
   fallback.c  mid-boot cartridge only: BOOT.EXE from MMCE or BIOS resume */

#include "launcher.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Status bar colours, GPU 0xBBGGRR. */
enum {
    DL_COLOR_SEARCH = 0xa04514,                     /* Blue: looking for an adapter or host. */
    DL_COLOR_RECEIVE = 0x1362bb,                    /* Amber: upload in progress. */
    DL_COLOR_READY = 0x386618,                      /* Green: link is up. */
    DL_COLOR_FALLBACK = 0x702060,                   /* Purple: fallback boot. */
    DL_COLOR_ERROR = 0x1010b0,                      /* Red: stopped, reset needed. */
};

/* launch.c */
void dl_peripherals_save(void);
void dl_peripherals_restore(void);
const struct dl_psx_exe_memory *dl_application_memory(void);
void dl_launch(const struct dl_psx_exe_plan *plan, size_t argc, const char *const *argv)
    __attribute__((noreturn));
void dl_stop(const char *message) __attribute__((noreturn));

/* status.c */
void dl_status_update(const dl_device *device, const dl_ps1_launcher *launcher);

/* fallback.c (DL_PS1_MIDBOOT only) */
void dl_fallback_arm(void);
bool dl_fallback_due(bool adapter_seen);
void dl_fallback(void) __attribute__((noreturn));

#ifndef DL_PS1_FALLBACK_MS
#define DL_PS1_FALLBACK_MS 3000u                    /* No adapter in either slot. */
#endif
#ifndef DL_PS1_START_SLOT
#define DL_PS1_START_SLOT 1                         /* Port 2 first; slot 1 holds the MMCE card. */
#endif

#endif
