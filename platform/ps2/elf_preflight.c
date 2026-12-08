#include "elf_preflight.h"
#include <string.h>

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int overlaps(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a < d && c < b; }

int devlink_ps2_elf_preflight(const uint8_t *image, size_t size,
    devlink_ps2_range allowed, const devlink_ps2_range *reserved,
    size_t reserved_count, devlink_ps2_elf_plan *out)
{
    devlink_ps2_elf_plan plan;
    uint32_t phoff, entry;
    uint16_t phnum;
    size_t i, j;
    int entry_ok = 0;
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    memset(&plan, 0, sizeof(plan));
    if (!image || size < 52 || allowed.start >= allowed.end ||
        allowed.end > 0x02000000u || reserved_count > DEVLINK_PS2_MAX_RESERVED ||
        (reserved_count && !reserved)) return 0;
    for (i = 0; i < reserved_count; ++i)
        if (reserved[i].start >= reserved[i].end || reserved[i].end > 0x02000000u) return 0;
    /* ELF32, little endian, current version, fixed-address MIPS executable. */
    if (memcmp(image, "\177ELF", 4) || image[4] != 1 || image[5] != 1 || image[6] != 1 ||
        u16(image + 16) != 2 || u16(image + 18) != 8 || u32(image + 20) != 1 ||
        u16(image + 40) != 52 || u16(image + 42) != 32) return 0;
    phoff = u32(image + 28); phnum = u16(image + 44); entry = u32(image + 24);
    if (!phnum || phnum > DEVLINK_PS2_MAX_SEGMENTS || phoff > size ||
        (size_t)phnum > (size - phoff) / 32 || (entry & 3)) return 0;
    for (i = 0; i < phnum; ++i) {
        const uint8_t *p = image + phoff + i * 32;
        uint32_t off, vaddr, paddr, filesz, memsz, flags, align, end;
        devlink_ps2_segment *s;
        if (u32(p) != 1) continue;
        off = u32(p + 4); vaddr = u32(p + 8); paddr = u32(p + 12);
        filesz = u32(p + 16); memsz = u32(p + 20); flags = u32(p + 24); align = u32(p + 28);
        if (!memsz || filesz > memsz || off > size || filesz > size - off ||
            vaddr != paddr || vaddr < allowed.start || vaddr >= allowed.end ||
            memsz > allowed.end - vaddr || (flags & ~7u) ||
            (align > 1 && ((align & (align - 1)) || ((vaddr - off) & (align - 1))))) return 0;
        end = vaddr + memsz;
        for (j = 0; j < reserved_count; ++j)
            if (overlaps(vaddr, end, reserved[j].start, reserved[j].end)) return 0;
        for (j = 0; j < plan.segment_count; ++j)
            if (overlaps(vaddr, end, plan.segments[j].address,
                         plan.segments[j].address + plan.segments[j].memory_size)) return 0;
        s = &plan.segments[plan.segment_count++];
        s->file_offset = off; s->address = vaddr; s->file_size = filesz;
        s->memory_size = memsz; s->flags = flags;
        /* Entry must point into file-backed executable bytes, not zero fill. */
        if ((flags & 1u) && filesz >= 4 && entry >= vaddr && entry - vaddr <= filesz - 4) {
            entry_ok = 1;
        }
    }
    if (!entry_ok) return 0;
    plan.entry = entry;
    *out = plan;
    return 1;
}
