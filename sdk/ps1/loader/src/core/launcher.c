/* DevLink launcher: application requests (GET_STATUS, UPLOAD_*, EXECUTE)
   and UPLOAD_DATA events streaming an EXE. Hardware independent; installed
   as the handler of a dl_device device (devlink/ps1.h). */
#include "launcher.h"

#include <string.h>

enum { OFFSET_SIZE = 4 };

static void clear_run(dl_ps1_launcher *launcher)
{
    dl_psx_exe_abort(&launcher->loader);
    memset(&launcher->plan, 0, sizeof(launcher->plan));
    launcher->state = DL_PS1_IDLE;
    launcher->run = 0;
    launcher->size = 0;
    launcher->failed = false;
    memset(&launcher->execution, 0, sizeof(launcher->execution));
    launcher->execution_session = 0;
}

bool dl_ps1_launcher_init(dl_ps1_launcher *launcher, const struct dl_psx_exe_memory *memory)
{
    if (!launcher || !memory) {
        return false;
    }
    memset(launcher, 0, sizeof(*launcher));
    launcher->memory = *memory;
    return true;
}

void dl_ps1_launcher_reset(dl_ps1_launcher *launcher)
{
    if (launcher) {
        clear_run(launcher);
    }
}

bool dl_ps1_launcher_plan(const dl_ps1_launcher *launcher, struct dl_psx_exe_plan *out)
{
    if (!launcher || !out || launcher->state != DL_PS1_READY) {
        return false;
    }
    *out = launcher->plan;
    return true;
}

bool dl_ps1_launcher_take_execution(dl_ps1_launcher *launcher, const dl_device *device,
                                    struct dl_ps1_execution *out)
{
    if (!launcher || !device || !out || !launcher->execution_session ||
        launcher->execution_session != device->link.session || !dl_device_linked(device) ||
        dl_device_busy(device)) {
        return false;
    }
    *out = launcher->execution;
    launcher->execution_session = 0;
    launcher->state = DL_PS1_IDLE;
    return true;
}

/* Reject malformed UTF-8 and unterminated argument lists. */
static bool valid_arguments(const uint8_t *p, size_t n)
{
    if (n && p[n - 1] != 0) return false;
    for (size_t i = 0; i < n;) {
        uint8_t c = p[i++];
        if (c < 0x80) continue;
        unsigned count;
        uint32_t value, minimum;
        if (c >= 0xc2 && c <= 0xdf) { count = 1; value = c & 0x1f; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { count = 2; value = c & 0x0f; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { count = 3; value = c & 7; minimum = 0x10000; }
        else return false;
        if (count > n - i) return false;
        while (count--) {
            c = p[i++];
            if ((c & 0xc0) != 0x80) return false;
            value = (value << 6) | (c & 0x3f);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
    }
    return true;
}

/* UPLOAD_DATA: u32 file offset, then file bytes. */
static enum dl_app_status upload_data(dl_ps1_launcher *launcher, uint32_t run,
                                      const uint8_t *request, size_t length)
{
    if (length <= OFFSET_SIZE) {
        return DL_APP_INVALID;
    }
    if (!run || run != launcher->run || launcher->state != DL_PS1_RECEIVING) {
        return DL_APP_WRONG_STATE;
    }
    if (dl_psx_exe_append(&launcher->loader, dl_get32(request), request + OFFSET_SIZE,
                          length - OFFSET_SIZE) != DL_PSX_EXE_OK) {
        if (!launcher->loader.active) {
            clear_run(launcher);
        }
        return DL_APP_INVALID;
    }
    return DL_APP_OK;
}

static enum dl_app_status process(dl_ps1_launcher *launcher, const dl_device *device,
                                  uint16_t command, uint32_t run, const uint8_t *request,
                                  size_t length, uint8_t *reply, size_t *written)
{
    enum dl_psx_exe_status result;
    bool same_run = run && run == launcher->run;

    switch (command) {
    case DL_CMD_GET_STATUS:
        if (length) {
            return DL_APP_INVALID;
        }
        reply[0] = (uint8_t)launcher->state;
        reply[1] = launcher->state == DL_PS1_IDLE ? 0 : DL_TARGET_PS1_EXE;
        dl_put32(reply + 2, launcher->size);
        dl_put32(reply + 6, launcher->state == DL_PS1_IDLE ? 0 : launcher->loader.file_offset);
        *written = 10;
        return DL_APP_OK;
    case DL_CMD_UPLOAD_BEGIN:
        if (length != 9 || !run || request[0] != DL_TARGET_PS1_EXE) {
            return DL_APP_INVALID;
        }
        if (launcher->state == DL_PS1_RECEIVING) {
            return DL_APP_BUSY;
        }
        clear_run(launcher); /* replaces a verified but unstarted upload */
        result = dl_psx_exe_begin(&launcher->loader, &launcher->memory,
                                  dl_get32(request + 1), dl_get32(request + 5));
        if (result != DL_PSX_EXE_OK) {
            return DL_APP_INVALID;
        }
        launcher->run = run;
        launcher->size = dl_get32(request + 1);
        launcher->state = DL_PS1_RECEIVING;
        return DL_APP_OK;
    case DL_CMD_UPLOAD_DATA: { /* also accepted as a request */
        enum dl_app_status status = upload_data(launcher, run, request, length);
        if (status == DL_APP_OK) {
            dl_put32(reply, launcher->loader.file_offset);
            *written = OFFSET_SIZE;
        }
        return status;
    }
    case DL_CMD_UPLOAD_END:
        if (length) {
            return DL_APP_INVALID;
        }
        if (!same_run || launcher->state != DL_PS1_RECEIVING) {
            return DL_APP_WRONG_STATE;
        }
        if (launcher->failed) {
            clear_run(launcher);
            return DL_APP_INVALID;
        }
        result = dl_psx_exe_finish(&launcher->loader, &launcher->plan);
        if (result != DL_PSX_EXE_OK) {
            if (!launcher->loader.active) {
                clear_run(launcher);
            }
            return result == DL_PSX_EXE_BAD_CRC ? DL_APP_CHECKSUM : DL_APP_INVALID;
        }
        launcher->state = DL_PS1_READY;
        return DL_APP_OK;
    case DL_CMD_EXECUTE: {
        static const char receipt[] = "PS1 handoff accepted";
        if (!same_run || launcher->state != DL_PS1_READY || launcher->execution_session) {
            return DL_APP_WRONG_STATE;
        }
        if (length > sizeof(launcher->execution.arguments) || !valid_arguments(request, length)) {
            return DL_APP_INVALID;
        }
        launcher->execution.plan = launcher->plan;
        launcher->execution.run = run;
        memcpy(launcher->execution.arguments, request, length);
        launcher->execution.arguments_length = length;
        launcher->execution_session = device->link.session;
        memcpy(reply, receipt, sizeof(receipt) - 1);
        *written = sizeof(receipt) - 1;
        return DL_APP_OK;
    }
    case DL_CMD_UPLOAD_ABORT:
        if (length) {
            return DL_APP_INVALID;
        }
        if (!same_run || launcher->state == DL_PS1_IDLE) {
            return DL_APP_WRONG_STATE;
        }
        clear_run(launcher);
        return DL_APP_OK;
    default:
        return DL_APP_NOT_SUPPORTED;
    }
}

enum dl_app_status dl_ps1_launcher_handle(void *context, dl_device *device,
                                          const dl_packet *packet, uint8_t *reply,
                                          size_t *reply_length)
{
    dl_ps1_launcher *launcher = context;
    if (packet->kind == DL_APP_EVENT) {
        /* A rejected chunk fails the run at UPLOAD_END (events get no reply). */
        if (packet->command == DL_CMD_UPLOAD_DATA &&
            upload_data(launcher, packet->run_id, packet->body, packet->length) != DL_APP_OK &&
            launcher->state == DL_PS1_RECEIVING && packet->run_id == launcher->run) {
            launcher->failed = true;
        }
        return DL_APP_OK;
    }
    if (packet->status != DL_APP_OK) {
        return DL_APP_INVALID;
    }
    return process(launcher, device, packet->command, packet->run_id, packet->body,
                   packet->length, reply, reply_length);
}
