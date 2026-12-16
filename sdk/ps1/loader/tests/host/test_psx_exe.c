#include "psx_exe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "devlink/frame.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

#define RAM_SIZE 0x8000u
#define LOAD_SIZE 0x800u
#define BSS_OFFSET 0x1000u
#define BSS_SIZE 0x100u

struct memory_fixture {
    uint8_t bytes[RAM_SIZE];
    size_t written;
    size_t cleared;
    bool fail_write;
    bool fail_zero;
};

static bool memory_write(void *context, uint32_t address, const uint8_t *data, size_t size)
{
    struct memory_fixture *memory = context;
    uint32_t offset = address - DL_PSX_APP_RAM_MIN;

    CHECK(offset <= RAM_SIZE && size <= RAM_SIZE - offset);
    if (memory->fail_write)
        return false;
    memcpy(memory->bytes + offset, data, size);
    memory->written += size;
    return true;
}

static bool memory_zero(void *context, uint32_t address, size_t size)
{
    struct memory_fixture *memory = context;
    uint32_t offset = address - DL_PSX_APP_RAM_MIN;

    CHECK(offset <= RAM_SIZE && size <= RAM_SIZE - offset);
    if (memory->fail_zero)
        return false;
    memset(memory->bytes + offset, 0, size);
    memory->cleared += size;
    return true;
}

static void put32(uint8_t *output, uint32_t value)
{
    output[0] = (uint8_t)value;
    output[1] = (uint8_t)(value >> 8);
    output[2] = (uint8_t)(value >> 16);
    output[3] = (uint8_t)(value >> 24);
}

static void make_exe(uint8_t exe[DL_PSX_EXE_HEADER_SIZE + LOAD_SIZE])
{
    memset(exe, 0, DL_PSX_EXE_HEADER_SIZE);
    memcpy(exe, "PS-X EXE", 8);
    put32(exe + 0x10, DL_PSX_APP_RAM_MIN + 4);
    put32(exe + 0x14, DL_PSX_APP_RAM_MIN + 0x2000);
    put32(exe + 0x18, DL_PSX_APP_RAM_MIN);
    put32(exe + 0x1c, LOAD_SIZE);
    put32(exe + 0x28, DL_PSX_APP_RAM_MIN + BSS_OFFSET);
    put32(exe + 0x2c, BSS_SIZE);
    for (size_t i = 0; i < LOAD_SIZE; ++i)
        exe[DL_PSX_EXE_HEADER_SIZE + i] = (uint8_t)i;
}

static void test_streaming(struct dl_psx_exe_memory *memory)
{
    uint8_t exe[DL_PSX_EXE_HEADER_SIZE + LOAD_SIZE];
    struct dl_psx_exe loader = {0};
    struct dl_psx_exe_plan plan;
    struct memory_fixture *fixture = memory->context;

    make_exe(exe);
    put32(exe + 0x30, memory->end);
    put32(exe + 0x34, UINT32_C(0xfffffff0));
    memset(fixture->bytes, 0xab, sizeof(fixture->bytes));
    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), dl_crc32(exe, sizeof(exe))) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, 23) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, 23) == DL_PSX_EXE_WRONG_OFFSET);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_INCOMPLETE);
    CHECK(plan.pc == 0 && fixture->written == 0 && fixture->cleared == 0);
    CHECK(dl_psx_exe_append(&loader, 23, exe + 23, DL_PSX_EXE_HEADER_SIZE - 27) == DL_PSX_EXE_OK);
    CHECK(fixture->written == 0);
    CHECK(dl_psx_exe_append(&loader, DL_PSX_EXE_HEADER_SIZE - 4,
        exe + DL_PSX_EXE_HEADER_SIZE - 4, 97) == DL_PSX_EXE_OK);
    CHECK(fixture->written == 93);
    CHECK(dl_psx_exe_append(&loader, DL_PSX_EXE_HEADER_SIZE + 93,
        exe + DL_PSX_EXE_HEADER_SIZE + 93, LOAD_SIZE - 93) == DL_PSX_EXE_OK);
    CHECK(fixture->written == LOAD_SIZE && fixture->cleared == 0);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_OK);
    CHECK(plan.pc == DL_PSX_APP_RAM_MIN + 4 && plan.gp == DL_PSX_APP_RAM_MIN + 0x2000);
    CHECK(plan.sp == memory->end - 16 && plan.load_address == DL_PSX_APP_RAM_MIN);
    CHECK(plan.load_size == LOAD_SIZE && plan.bss_address == DL_PSX_APP_RAM_MIN + BSS_OFFSET);
    CHECK(plan.bss_size == BSS_SIZE && fixture->cleared == BSS_SIZE);
    CHECK(memcmp(fixture->bytes, exe + DL_PSX_EXE_HEADER_SIZE, LOAD_SIZE) == 0);
    CHECK(fixture->bytes[LOAD_SIZE] == 0xab && fixture->bytes[BSS_OFFSET + BSS_SIZE] == 0xab);
    for (size_t i = 0; i < BSS_SIZE; ++i)
        CHECK(fixture->bytes[BSS_OFFSET + i] == 0);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_INACTIVE && plan.pc == 0);
}

static void test_invalid_headers(struct dl_psx_exe_memory *memory)
{
    const struct {
        size_t field;
        uint32_t value;
        enum dl_psx_exe_status status;
    } cases[] = {
        {0, 0, DL_PSX_EXE_BAD_HEADER},
        {0x10, DL_PSX_APP_RAM_MIN + 1, DL_PSX_EXE_BAD_RANGE},
        {0x10, DL_PSX_APP_RAM_MIN + LOAD_SIZE, DL_PSX_EXE_BAD_RANGE},
        {0x14, DL_PSX_MONITOR_START, DL_PSX_EXE_BAD_RANGE},
        {0x18, UINT32_C(0xa0010000), DL_PSX_EXE_BAD_RANGE},
        {0x18, DL_PSX_APP_RAM_MIN - 4, DL_PSX_EXE_BAD_RANGE},
        {0x18, DL_PSX_APP_RAM_MIN + RAM_SIZE - 4, DL_PSX_EXE_BAD_RANGE},
        {0x1c, 0, DL_PSX_EXE_BAD_SIZE},
        {0x20, DL_PSX_APP_RAM_MIN, DL_PSX_EXE_BAD_HEADER},
        {0x28, DL_PSX_APP_RAM_MIN, DL_PSX_EXE_BAD_RANGE},
        {0x28, DL_PSX_APP_RAM_MIN + RAM_SIZE, DL_PSX_EXE_BAD_RANGE},
        {0x2c, UINT32_C(0xfffffffc), DL_PSX_EXE_BAD_RANGE},
        {0x30, DL_PSX_APP_RAM_MIN + LOAD_SIZE, DL_PSX_EXE_BAD_RANGE},
        {0x30, DL_PSX_RAM_END, DL_PSX_EXE_BAD_RANGE},
        {0x34, 8, DL_PSX_EXE_BAD_HEADER}
    };
    uint8_t exe[DL_PSX_EXE_HEADER_SIZE + LOAD_SIZE];
    struct dl_psx_exe loader = {0};
    struct memory_fixture *fixture = memory->context;
    size_t written = fixture->written;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        make_exe(exe);
        put32(exe + cases[i].field, cases[i].value);
        CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), dl_crc32(exe, sizeof(exe))) == DL_PSX_EXE_OK);
        CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == cases[i].status);
        CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_INACTIVE);
        CHECK(fixture->written == written);
    }
}

static void test_failures_and_reuse(struct dl_psx_exe_memory *memory)
{
    uint8_t exe[DL_PSX_EXE_HEADER_SIZE + LOAD_SIZE];
    struct dl_psx_exe loader = {0};
    struct dl_psx_exe_plan plan;
    struct memory_fixture *fixture = memory->context;
    size_t cleared = fixture->cleared;
    uint32_t crc;

    make_exe(exe);
    crc = dl_crc32(exe, sizeof(exe));
    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe) - 1, crc) == DL_PSX_EXE_BAD_SIZE);
    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), crc) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe) + 1) == DL_PSX_EXE_BAD_SIZE);
    exe[DL_PSX_EXE_HEADER_SIZE - 1] = 1;
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_BAD_CRC);
    CHECK(plan.pc == 0 && fixture->cleared == cleared);
    exe[DL_PSX_EXE_HEADER_SIZE - 1] = 0;

    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), crc) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_OK);
    dl_psx_exe_abort(&loader);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_INACTIVE);

    fixture->fail_write = true;
    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), crc) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_MEMORY_ERROR);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_INACTIVE);
    fixture->fail_write = false;

    fixture->fail_zero = true;
    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), crc) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_MEMORY_ERROR);
    CHECK(plan.pc == 0 && fixture->cleared == cleared);
    fixture->fail_zero = false;

    CHECK(dl_psx_exe_begin(&loader, memory, sizeof(exe), crc) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_OK);
    CHECK(plan.sp == memory->default_sp);
}

static void test_reclaimed_stack(struct dl_psx_exe_memory memory)
{
    uint8_t exe[DL_PSX_EXE_HEADER_SIZE + LOAD_SIZE];
    struct dl_psx_exe loader = {0};
    struct dl_psx_exe_plan plan;

    memory.reclaimable_stack_start = DL_PSX_MONITOR_START + 0x4000;
    const uint32_t rejected[] = {
        memory.end + 8, memory.reclaimable_stack_start + memory.stack_reserve - 8,
        DL_PSX_RAM_END + 8,
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
        make_exe(exe);
        put32(exe + 0x30, rejected[i]);
        CHECK(dl_psx_exe_begin(&loader, &memory, sizeof(exe), dl_crc32(exe, sizeof(exe))) == DL_PSX_EXE_OK);
        CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_BAD_RANGE);
    }

    make_exe(exe);
    put32(exe + 0x30, UINT32_C(0x801fff00));
    CHECK(dl_psx_exe_begin(&loader, &memory, sizeof(exe), dl_crc32(exe, sizeof(exe))) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_finish(&loader, &plan) == DL_PSX_EXE_OK);
    CHECK(plan.sp == UINT32_C(0x801fff00));

    put32(exe + 0x18, memory.reclaimable_stack_start);
    put32(exe + 0x10, memory.reclaimable_stack_start);
    CHECK(dl_psx_exe_begin(&loader, &memory, sizeof(exe), dl_crc32(exe, sizeof(exe))) == DL_PSX_EXE_OK);
    CHECK(dl_psx_exe_append(&loader, 0, exe, sizeof(exe)) == DL_PSX_EXE_BAD_RANGE);
}

int main(void)
{
    struct memory_fixture fixture = {0};
    struct dl_psx_exe_memory memory = {
        .start = DL_PSX_APP_RAM_MIN,
        .end = DL_PSX_APP_RAM_MIN + RAM_SIZE,
        .default_sp = DL_PSX_APP_RAM_MIN + RAM_SIZE - 16,
        .stack_reserve = 0x400,
        .context = &fixture,
        .write = memory_write,
        .zero = memory_zero
    };

    test_streaming(&memory);
    test_invalid_headers(&memory);
    test_failures_and_reuse(&memory);
    test_reclaimed_stack(memory);
    return EXIT_SUCCESS;
}
