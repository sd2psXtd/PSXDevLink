/* Streaming PS-X EXE loader: validates the header, load range, stack, BSS
   and CRC-32 against a memory contract before anything may run. */
#include "psx_exe.h"

#include <string.h>

#include "devlink/frame.h"

static uint32_t read_le32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
        ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static bool fits(const struct dl_psx_exe_memory *memory, uint32_t address, uint32_t size)
{
    return address >= memory->start && address <= memory->end &&
        size <= memory->end - address;
}

/* Call only with nonempty, range-checked intervals. */
static bool overlaps(uint32_t address, uint32_t size, uint32_t other, uint32_t other_size)
{
    return address < other + other_size && other < address + size;
}

static enum dl_psx_exe_status parse_header(struct dl_psx_exe *loader)
{
    const struct dl_psx_exe_memory *memory = &loader->memory;
    const uint8_t *header = loader->header_fields;
    struct dl_psx_exe_plan plan = {
        .pc = read_le32(header + 0x10),
        .gp = read_le32(header + 0x14),
        .load_address = read_le32(header + 0x18),
        .load_size = read_le32(header + 0x1c),
        .bss_address = read_le32(header + 0x28),
        .bss_size = read_le32(header + 0x2c),
    };
    uint32_t stack_base = read_le32(header + 0x30);
    uint32_t stack_offset = read_le32(header + 0x34);
    uint32_t stack_bottom;
    int64_t sp = memory->default_sp;

    if (memcmp(header, "PS-X EXE", 8) != 0 || read_le32(header + 0x20) != 0 ||
        read_le32(header + 0x24) != 0 || (stack_base == 0 && stack_offset != 0))
        return DL_PSX_EXE_BAD_HEADER;
    if (plan.load_size != loader->file_size - DL_PSX_EXE_HEADER_SIZE)
        return DL_PSX_EXE_BAD_SIZE;
    if ((plan.load_address & 3u) || !fits(memory, plan.load_address, plan.load_size) ||
        (plan.pc & 3u) || plan.pc < plan.load_address ||
        plan.pc - plan.load_address > plan.load_size - 4u ||
        (plan.gp != 0 && ((plan.gp & 3u) || !fits(memory, plan.gp, 4u))))
        return DL_PSX_EXE_BAD_RANGE;

    if (stack_base != 0) {
        /* Decode the signed offset explicitly to avoid host-dependent conversion. */
        int64_t offset = stack_offset;
        if (stack_offset > INT32_MAX)
            offset -= INT64_C(0x100000000);
        sp = (int64_t)stack_base + offset;
    }
    bool low_stack = sp >= memory->start + memory->stack_reserve && sp <= memory->end;
    bool high_stack = memory->reclaimable_stack_start &&
        sp >= memory->reclaimable_stack_start + memory->stack_reserve && sp <= DL_PSX_RAM_END;
    if ((!low_stack && !high_stack) || (sp & 7))
        return DL_PSX_EXE_BAD_RANGE;
    plan.sp = (uint32_t)sp;
    stack_bottom = plan.sp - memory->stack_reserve;
    if (overlaps(plan.load_address, plan.load_size, stack_bottom, memory->stack_reserve))
        return DL_PSX_EXE_BAD_RANGE;

    if (plan.bss_size != 0) {
        if (((plan.bss_address | plan.bss_size) & 3u) ||
            !fits(memory, plan.bss_address, plan.bss_size) ||
            overlaps(plan.bss_address, plan.bss_size, plan.load_address, plan.load_size) ||
            overlaps(plan.bss_address, plan.bss_size, stack_bottom, memory->stack_reserve))
            return DL_PSX_EXE_BAD_RANGE;
    } else {
        plan.bss_address = 0;
    }
    loader->plan = plan;
    return DL_PSX_EXE_OK;
}

enum dl_psx_exe_status dl_psx_exe_begin(struct dl_psx_exe *loader,
    const struct dl_psx_exe_memory *memory, uint32_t file_size, uint32_t crc)
{
    if (loader == NULL)
        return DL_PSX_EXE_INVALID_ARGUMENT;
    loader->active = false;
    if (memory == NULL || memory->write == NULL || memory->zero == NULL ||
        memory->start < DL_PSX_APP_RAM_MIN || memory->end > DL_PSX_RAM_END ||
        memory->start >= memory->end || ((memory->start | memory->end) & 3u) ||
        memory->stack_reserve == 0 || (memory->stack_reserve & 7u) ||
        memory->stack_reserve > memory->end - memory->start ||
        memory->default_sp < memory->start + memory->stack_reserve ||
        memory->default_sp > memory->end || (memory->default_sp & 7u) ||
        (memory->reclaimable_stack_start &&
         (memory->reclaimable_stack_start < memory->end ||
          memory->reclaimable_stack_start > DL_PSX_RAM_END - memory->stack_reserve)))
        return DL_PSX_EXE_INVALID_ARGUMENT;
    if (file_size < 2u * DL_PSX_EXE_HEADER_SIZE ||
        (file_size % DL_PSX_EXE_HEADER_SIZE) != 0 ||
        file_size - DL_PSX_EXE_HEADER_SIZE > memory->end - memory->start)
        return DL_PSX_EXE_BAD_SIZE;

    loader->memory = *memory;
    loader->file_size = file_size;
    loader->file_offset = 0;
    loader->running_crc = 0;
    loader->expected_crc = crc;
    loader->active = true;
    return DL_PSX_EXE_OK;
}

enum dl_psx_exe_status dl_psx_exe_append(struct dl_psx_exe *loader,
    uint32_t offset, const uint8_t *data, size_t size)
{
    size_t body_start = 0;
    uint32_t end;

    if (loader == NULL || data == NULL || size == 0)
        return DL_PSX_EXE_INVALID_ARGUMENT;
    if (!loader->active)
        return DL_PSX_EXE_INACTIVE;
    if (offset != loader->file_offset)
        return DL_PSX_EXE_WRONG_OFFSET;
    if (size > loader->file_size - offset)
        return DL_PSX_EXE_BAD_SIZE;
    end = offset + (uint32_t)size;

    if (offset < sizeof(loader->header_fields)) {
        size_t field_bytes = sizeof(loader->header_fields) - offset;
        if (field_bytes > size)
            field_bytes = size;
        memcpy(loader->header_fields + offset, data, field_bytes);
    }
    if (offset < DL_PSX_EXE_HEADER_SIZE && end >= DL_PSX_EXE_HEADER_SIZE) {
        enum dl_psx_exe_status result = parse_header(loader);
        if (result != DL_PSX_EXE_OK) {
            loader->active = false;
            return result;
        }
        body_start = DL_PSX_EXE_HEADER_SIZE - offset;
    }
    if (end > DL_PSX_EXE_HEADER_SIZE) {
        uint32_t payload_offset = offset + (uint32_t)body_start - DL_PSX_EXE_HEADER_SIZE;
        if (!loader->memory.write(loader->memory.context, loader->plan.load_address + payload_offset,
                data + body_start, size - body_start)) {
            loader->active = false;
            return DL_PSX_EXE_MEMORY_ERROR;
        }
    }
    loader->running_crc = dl_crc32_update(loader->running_crc, data, size);
    loader->file_offset = end;
    return DL_PSX_EXE_OK;
}

enum dl_psx_exe_status dl_psx_exe_finish(struct dl_psx_exe *loader,
    struct dl_psx_exe_plan *plan)
{
    if (plan == NULL)
        return DL_PSX_EXE_INVALID_ARGUMENT;
    memset(plan, 0, sizeof(*plan));
    if (loader == NULL)
        return DL_PSX_EXE_INVALID_ARGUMENT;
    if (!loader->active)
        return DL_PSX_EXE_INACTIVE;
    if (loader->file_offset != loader->file_size)
        return DL_PSX_EXE_INCOMPLETE;

    loader->active = false;
    if (loader->running_crc != loader->expected_crc)
        return DL_PSX_EXE_BAD_CRC;
    if (loader->plan.bss_size != 0 && !loader->memory.zero(loader->memory.context,
            loader->plan.bss_address, loader->plan.bss_size))
        return DL_PSX_EXE_MEMORY_ERROR;
    *plan = loader->plan;
    return DL_PSX_EXE_OK;
}

void dl_psx_exe_abort(struct dl_psx_exe *loader)
{
    if (loader != NULL)
        loader->active = false;
}
