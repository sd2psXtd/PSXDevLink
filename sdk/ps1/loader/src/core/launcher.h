#ifndef DEVLINK_PS1_LAUNCHER_H
#define DEVLINK_PS1_LAUNCHER_H
#include "devlink/ps1.h"
#include "psx_exe.h"

/* DevLink launcher: the application side of the loader, installed as the
 * dl_device device handler. It answers GET_STATUS, UPLOAD_BEGIN/END/ABORT and
 * EXECUTE requests and consumes UPLOAD_DATA events, streaming the EXE into
 * application RAM. GET_INFO and PING are answered by the device. */

enum dl_ps1_state { DL_PS1_IDLE, DL_PS1_RECEIVING, DL_PS1_READY };

struct dl_ps1_execution {
    struct dl_psx_exe_plan plan;
    uint32_t run;
    uint8_t arguments[DL_APP_MAX_BODY];
    size_t arguments_length;
};

typedef struct {
    struct dl_psx_exe loader;
    struct dl_psx_exe_memory memory;
    struct dl_psx_exe_plan plan;
    uint32_t run, size;
    enum dl_ps1_state state;
    bool failed;                  /* an UPLOAD_DATA event was rejected */
    struct dl_ps1_execution execution;
    uint32_t execution_session;   /* session the EXECUTE arrived in, 0 if none */
} dl_ps1_launcher;

bool dl_ps1_launcher_init(dl_ps1_launcher *, const struct dl_psx_exe_memory *);
/* Cancel any upload or pending execution (call when the session changes). */
void dl_ps1_launcher_reset(dl_ps1_launcher *);
/* dl_device_handler; the context is the launcher. */
enum dl_app_status dl_ps1_launcher_handle(void *launcher, dl_device *device,
                                          const dl_packet *packet, uint8_t *reply,
                                          size_t *reply_length);
/* Only valid while READY. */
bool dl_ps1_launcher_plan(const dl_ps1_launcher *, struct dl_psx_exe_plan *);
/* Available once, only after the host acknowledged the EXECUTE response
 * (and everything queued before it) in the same session. */
bool dl_ps1_launcher_take_execution(dl_ps1_launcher *, const dl_device *device,
                                    struct dl_ps1_execution *);
#endif
