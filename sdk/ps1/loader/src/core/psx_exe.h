#ifndef DEVLINK_PSX_EXE_H
#define DEVLINK_PSX_EXE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DL_PSX_EXE_HEADER_SIZE 2048u
#define DL_PSX_APP_RAM_MIN UINT32_C(0x80010000)
#define DL_PSX_RAM_END UINT32_C(0x80200000)
#ifndef DL_PSX_MONITOR_START /* the -low EXE overrides it */
#define DL_PSX_MONITOR_START UINT32_C(0x801e0000)
#endif

enum dl_psx_exe_status {
    DL_PSX_EXE_OK,
    DL_PSX_EXE_INVALID_ARGUMENT,
    DL_PSX_EXE_INACTIVE,
    DL_PSX_EXE_WRONG_OFFSET,
    DL_PSX_EXE_BAD_SIZE,
    DL_PSX_EXE_BAD_HEADER,
    DL_PSX_EXE_BAD_RANGE,
    DL_PSX_EXE_INCOMPLETE,
    DL_PSX_EXE_BAD_CRC,
    DL_PSX_EXE_MEMORY_ERROR
};

struct dl_psx_exe_memory {
    /* One contiguous, cached KSEG0 interval [start, end). The caller must
       exclude its code, stack, transport buffers and other live memory. */
    uint32_t start;
    uint32_t end;
    uint32_t default_sp;
    /* Minimum writable stack space immediately below the initial SP. */
    uint32_t stack_reserve;
    void *context;
    bool (*write)(void *context, uint32_t address, const uint8_t *data, size_t size);
    bool (*zero)(void *context, uint32_t address, size_t size);
    /* Optional stack-only RAM [reclaimable_stack_start, DL_PSX_RAM_END).
       No upload writes are allowed there. The caller must retire any live
       stack in this interval before the application uses it. */
    uint32_t reclaimable_stack_start;
};

struct dl_psx_exe_plan {
    uint32_t pc;
    uint32_t gp;
    uint32_t sp;
    uint32_t load_address;
    uint32_t load_size;
    uint32_t bss_address;
    uint32_t bss_size;
};

/* Allocate this in launcher-owned memory and use the functions below to edit it. */
struct dl_psx_exe {
    struct dl_psx_exe_memory memory;
    struct dl_psx_exe_plan plan;
    uint32_t file_size;
    uint32_t file_offset;
    uint32_t expected_crc;
    uint32_t running_crc;
    uint8_t header_fields[0x38];
    bool active;
};

/* The checksum is CRC-32/ISO-HDLC over the entire PS-X EXE file. A new
   begin invalidates any previous upload, including on an invalid argument. */
enum dl_psx_exe_status dl_psx_exe_begin(struct dl_psx_exe *loader,
    const struct dl_psx_exe_memory *memory, uint32_t file_size, uint32_t crc);

/* Append a non-empty fragment at the current file offset. Wrong offsets and
   invalid arguments leave the upload active so the caller can retry. */
enum dl_psx_exe_status dl_psx_exe_append(struct dl_psx_exe *loader,
    uint32_t offset, const uint8_t *data, size_t size);

/* Verify the checksum, zero BSS and return the validated handoff metadata.
   An incomplete upload may be resumed. Finish clears the output on failure. */
enum dl_psx_exe_status dl_psx_exe_finish(struct dl_psx_exe *loader,
    struct dl_psx_exe_plan *plan);

/* Discard the current upload. Previously streamed writes remain in app RAM. */
void dl_psx_exe_abort(struct dl_psx_exe *loader);

#endif
