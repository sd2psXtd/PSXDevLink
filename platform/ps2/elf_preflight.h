#ifndef DEVLINK_PS2_ELF_PREFLIGHT_H
#define DEVLINK_PS2_ELF_PREFLIGHT_H

#include <stddef.h>
#include <stdint.h>

#define DEVLINK_PS2_MAX_SEGMENTS 16
#define DEVLINK_PS2_MAX_RESERVED 16

typedef struct { uint32_t start, end; } devlink_ps2_range; /* half-open */
typedef struct {
    uint32_t file_offset, address, file_size, memory_size, flags;
} devlink_ps2_segment;
typedef struct {
    uint32_t entry;
    size_t segment_count;
    devlink_ps2_segment segments[DEVLINK_PS2_MAX_SEGMENTS];
} devlink_ps2_elf_plan;

/* Read-only check of a complete, immutable ELF32 image. No loading or execution.
 * allowed and reserved addresses must be canonical, non-aliased EE addresses.
 * On failure, *out is zeroed. No plan is valid if the image changes afterwards. */
int devlink_ps2_elf_preflight(const uint8_t *image, size_t size,
    devlink_ps2_range allowed, const devlink_ps2_range *reserved,
    size_t reserved_count, devlink_ps2_elf_plan *out);
#endif
