#undef NDEBUG
#include "elf_preflight.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void w16(unsigned char *p, unsigned x) { p[0] = x; p[1] = x >> 8; }
static void w32(unsigned char *p, unsigned x) { w16(p, x); w16(p + 2, x >> 16); }
static void segment(unsigned char *p, unsigned off, unsigned addr, unsigned fs, unsigned ms, unsigned flags) {
    w32(p, 1); w32(p + 4, off); w32(p + 8, addr); w32(p + 12, addr);
    w32(p + 16, fs); w32(p + 20, ms); w32(p + 24, flags); w32(p + 28, 4);
}
static void fixture(unsigned char *p) {
    memset(p, 0, 256); memcpy(p, "\177ELF", 4); p[4] = p[5] = p[6] = 1;
    w16(p + 16, 2); w16(p + 18, 8); w32(p + 20, 1); w32(p + 24, 0x100000);
    w32(p + 28, 52); w16(p + 40, 52); w16(p + 42, 32); w16(p + 44, 2);
    segment(p + 52, 128, 0x100000, 32, 64, 5);
    segment(p + 84, 160, 0x110000, 16, 32, 6);
}
int main(void) {
    unsigned char b[256]; devlink_ps2_elf_plan plan; devlink_ps2_range allow = {0x100000, 0x200000};
    devlink_ps2_range reserved = {0x100040, 0x100050};
#define CHECK(expected) do { memset(&plan, 0xa5, sizeof(plan)); assert(devlink_ps2_elf_preflight(b, sizeof(b), allow, &reserved, 1, &plan) == (expected)); if (!(expected)) assert(plan.entry == 0 && plan.segment_count == 0); } while (0)
    fixture(b); CHECK(1); assert(plan.segment_count == 2 && plan.segments[0].memory_size == 64);
    reserved.start--; CHECK(0); reserved.start++;
    fixture(b); w32(b + 84 + 8, 0x100020); w32(b + 84 + 12, 0x100020); CHECK(0);
    fixture(b); w32(b + 52 + 16, 65); CHECK(0);
    fixture(b); w32(b + 52 + 4, 252); CHECK(0);
    fixture(b); w32(b + 28, 250); CHECK(0);
    fixture(b); w32(b + 24, 0x100020); CHECK(0);
    fixture(b); w32(b + 24, 0x100001); CHECK(0);
    fixture(b); w32(b + 52 + 16, 1); CHECK(0);
    fixture(b); w32(b + 52 + 12, 0x80000000); CHECK(0);
    fixture(b); w32(b + 52 + 28, 3); CHECK(0);
    fixture(b); b[5] = 2; CHECK(0);
    fixture(b); w32(b + 52 + 20, 0xffffffffu); CHECK(0);
    fixture(b); w16(b + 44, 17); CHECK(0);
    assert(!devlink_ps2_elf_preflight(NULL, 0, allow, NULL, 0, &plan));
    puts("PS2 ELF preflight tests passed"); return 0;
}
