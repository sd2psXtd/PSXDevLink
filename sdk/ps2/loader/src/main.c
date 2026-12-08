/* PS2 DevLink loader: the DevLink counterpart of ps2link.
 *
 * Resets the IOP, loads sio2man and devlink.irx, and waits for the host:
 * UPLOAD_* an EE ELF or IOP IRX into EE RAM, EXECUTE it, RESET to stop the
 * program and start over. Like ps2link it stays resident in high memory
 * (0x01E00000) and runs the program as an EE thread, so the host can reset
 * it as long as the program leaves the loader and devlink.irx alone (no IOP
 * reset, no heap over the loader). printf output of the loader, the program
 * and IOP modules reaches the host as DevLink TTY.
 *
 * Memory: the upload buffer ends where the loader starts; an ELF must load
 * between 0x00100000 and the buffer. */
#include <debug.h>
#include <delaythread.h>
#include <iopcontrol.h>
#include <kernel.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <sifrpc.h>
#include <startup.h>
#include <stdio.h>
#include <string.h>

#include "devlink/ee.h"
#include "elf_preflight.h"

#ifndef DL_LOADER_VERSION
#define DL_LOADER_VERSION "dev"
#endif
#define IDENTITY "PS2 DevLink loader (EE " DL_LOADER_VERSION ")"

enum {
    APP_START = 0x00100000,
    LOADER_PRIORITY = 30, /* above the program (64), so RESET always runs */
    PROGRAM_PRIORITY = 64,
};

extern unsigned char sio2man_irx[], devlink_irx[];
extern unsigned int size_sio2man_irx, size_devlink_irx;
extern char __start[], _dl_entry[], _ftext[], _fdata[], _edata[], _end[];

/* 1 while restarting: entry.S then restores the saved .data (and with it
 * this flag). Must live in .data, not .bss. */
__attribute__((section(".data"))) volatile int dl_restart_flag = 0;
extern void *_gp;

enum state { IDLE, RECEIVING, READY, RUNNING };

static struct {
    enum state state;
    uint8_t target;
    bool failed;
    uint32_t size, received, crc, run_id, session;
    uint8_t *buffer;
} upload;

static struct sargs_start program_args;
static int program_thread = -1;
static char loader_stack[16 * 1024] __attribute__((aligned(16)));
static char program_stack[16 * 1024] __attribute__((aligned(16)));
static char self_path[64] = "devlink-loader";

/* Busy wait on the CPU cycle counter (294.912 MHz). DelayThread uses the
 * libkernel timer alarms, which a started program's crt0 takes over for its
 * own copy of the library, so the loader must not sleep on them once a
 * program has run. */
static void spin_us(uint32_t us)
{
    uint32_t start = get_mips_cop_reg(0, COP0_REG_Count);
    uint32_t ticks = us * 295u;
    while ((uint32_t)(get_mips_cop_reg(0, COP0_REG_Count) - start) < ticks) {
    }
}

static void say(const char *text)
{
    scr_printf("%s\n", text);
    printf("%s\n", text);
}

/* ---------------------------------------------------------------- helpers */

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) {
        p[i] = (uint8_t)(value >> (8 * i));
    }
}

/* Lowest address the loader needs: its .text minus the .data backup that
 * entry.S keeps below it. */
static uintptr_t loader_start(void)
{
    return ((uintptr_t)_ftext - DL_DATA_BACKUP) & ~(uintptr_t)63;
}

static void reset_upload(void)
{
    upload.state = program_thread >= 0 ? RUNNING : IDLE;
    upload.failed = false;
    upload.size = upload.received = 0;
}

/* ------------------------------------------------------------- execution */

static bool make_arguments(const uint8_t *body, size_t length)
{
    struct sargs *args = &program_args.args;
    memset(&program_args, 0, sizeof(program_args));
    static const char name[] = "devlink:program.elf";
    size_t used = sizeof(name);
    memcpy(args->payload, name, sizeof(name));
    args->argv[args->argc++] = args->payload;
    if (length && body[length - 1] != 0) {
        return false;
    }
    for (size_t i = 0; i < length;) {
        size_t n = strlen((const char *)body + i) + 1;
        if (args->argc == MAX_ARGS || used + n > MAX_ARGLEN) {
            return false;
        }
        memcpy(args->payload + used, body + i, n);
        args->argv[args->argc++] = args->payload + used;
        used += n;
        i += n;
    }
    return true;
}

static enum dl_app_status start_elf(void)
{
    devlink_ps2_range allowed = {APP_START, (uint32_t)(uintptr_t)upload.buffer};
    devlink_ps2_elf_plan plan;
    if (!devlink_ps2_elf_preflight(upload.buffer, upload.size, allowed, NULL, 0, &plan)) {
        return DL_APP_INVALID;
    }
    for (size_t i = 0; i < plan.segment_count; ++i) {
        const devlink_ps2_segment *s = &plan.segments[i];
        uint8_t *to = (uint8_t *)(uintptr_t)s->address;
        memcpy(to, upload.buffer + s->file_offset, s->file_size);
        memset(to + s->file_size, 0, s->memory_size - s->file_size);
    }
    FlushCache(0);
    FlushCache(2);

    /* crt0 sets up its own stack and gp; the thread stack only covers the
     * first instructions. */
    ee_thread_t thread = {0};
    thread.func = (void *)(uintptr_t)plan.entry;
    thread.stack = program_stack;
    thread.stack_size = sizeof(program_stack);
    thread.gp_reg = NULL;
    thread.initial_priority = PROGRAM_PRIORITY;
    int id = CreateThread(&thread);
    if (id < 0) {
        return DL_APP_BUSY;
    }
    /* Started by start_program() after the response has gone out: the
     * program's SifInitRpc moves the IOP's SIF command buffer to its own
     * copy, which would race with the response RPC. */
    program_thread = id;
    program_args.pid = id;
    upload.state = RUNNING;
    return DL_APP_OK;
}

static void start_program(void)
{
    if (StartThread(program_thread, &program_args) < 0) {
        DeleteThread(program_thread);
        program_thread = -1;
        reset_upload();
        say("Could not start the program");
    }
}

static enum dl_app_status start_irx(const uint8_t *body, size_t length, uint8_t *reply,
                                    size_t *reply_length)
{
    /* Arguments for an IRX: the NUL-separated list as given. */
    int result = 0;
    int id = SifExecModuleBuffer(upload.buffer, upload.size, (u32)length,
                                 length ? (const char *)body : NULL, &result);
    put32(reply, (uint32_t)id);
    put32(reply + 4, (uint32_t)result);
    *reply_length = 8;
    reset_upload();
    return id < 0 ? DL_APP_INVALID : DL_APP_OK;
}

/* ------------------------------------------------------- reset mailbox
 * devlink.irx answers the host's RESET itself and writes
 * DL_PS2_MAILBOX_RESET here by SIF DMA. Our own SIF0 DMA handler sees it
 * even while the program has replaced the SIF RPC state, and wakes the
 * reset thread (ps2link's model). */
static uint32_t mailbox[16] __attribute__((aligned(64)));
static int reset_thread = -1;
static int sif0_handler = -1;
static char reset_stack[8 * 1024] __attribute__((aligned(16)));

static int mailbox_handler(int channel)
{
    (void)channel;
    volatile uint32_t *box = (volatile uint32_t *)((uintptr_t)mailbox | 0x20000000u);
    if (box[0] == DL_PS2_MAILBOX_RESET) {
        box[0] = 0;
        iWakeupThread(reset_thread);
    }
    ExitHandler();
    return 0;
}

static void restart(void);

static void reset_thread_main(void *argument)
{
    (void)argument;
    for (;;) {
        SleepThread();
        restart();
    }
}

static bool start_reset_service(void)
{
    ee_thread_t thread = {0};
    thread.func = (void *)reset_thread_main;
    thread.stack = reset_stack;
    thread.stack_size = sizeof(reset_stack);
    thread.gp_reg = &_gp;
    thread.initial_priority = 0;
    reset_thread = CreateThread(&thread);
    if (reset_thread < 0 || StartThread(reset_thread, NULL) < 0) {
        return false;
    }
    ((volatile uint32_t *)((uintptr_t)mailbox | 0x20000000u))[0] = 0;
    sif0_handler = AddDmacHandler(DMAC_SIF0, mailbox_handler, 0);
    if (sif0_handler < 0) {
        return false;
    }
    EnableDmac(DMAC_SIF0);
    return dl_ee_set_mailbox(mailbox) >= 0;
}

/* Threads that existed before any program ran (kernel and loader); a
 * restart deletes every other thread, as ps2link does. */
#define MAX_THREADS 256
static unsigned char base_thread[MAX_THREADS];
static int main_thread = -1;

static void remember_base_threads(void)
{
    ee_thread_status_t status;
    for (int id = 1; id < MAX_THREADS; ++id) {
        base_thread[id] = ReferThreadStatus(id, &status) >= 0;
    }
}

static void delete_other_threads(void)
{
    ee_thread_status_t status;
    int self = GetThreadId();
    for (int id = 1; id < MAX_THREADS; ++id) {
        if (id == self || (base_thread[id] && id != main_thread) ||
            ReferThreadStatus(id, &status) < 0) {
            continue;
        }
        if (status.status != THS_DORMANT) {
            TerminateThread(id);
        }
        DeleteThread(id);
    }
}

/* Stop everything and start the loader again (ps2link's reset). The
 * program owns stdio and the timer by now: screen output and busy waits
 * only. */
static void restart(void)
{
    scr_printf("Reset requested\n");
    spin_us(100000); /* let devlink.irx send the response */
    delete_other_threads();
    program_thread = -1;
    SifInitRpc(0);
    SifExitRpc();
    while (!SifIopReset(NULL, 0)) {
    }
    while (!SifIopSync()) {
    }
    SifInitRpc(0);
    SifExitRpc();
    SifLoadFileExit();
    if (sif0_handler >= 0) {
        RemoveDmacHandler(DMAC_SIF0, sif0_handler);
        sif0_handler = -1;
    }
    char *argv[1] = {self_path};
    dl_restart_flag = 1;
    FlushCache(0);
    ExecPS2(_dl_entry, 0, 1, argv);
}

/* -------------------------------------------------------------- requests */

static enum dl_app_status handle(const dl_packet *p, uint8_t *reply, size_t *reply_length,
                                 bool *restart_after, bool *start_after)
{
    switch (p->command) {
    case DL_CMD_GET_STATUS:
        reply[0] = upload.state == RECEIVING ? 1 : upload.state == READY ? 2 : 0;
        reply[1] = upload.target;
        put32(reply + 2, upload.size);
        put32(reply + 6, upload.received);
        *reply_length = 10;
        return DL_APP_OK;
    case DL_CMD_UPLOAD_BEGIN: {
        if (p->length != 9) {
            return DL_APP_INVALID;
        }
        if (program_thread >= 0) {
            return DL_APP_WRONG_STATE; /* RESET first */
        }
        uint8_t target = p->body[0];
        uint32_t size = get32(p->body + 1);
        uintptr_t end = loader_start();
        if ((target != DL_TARGET_EE_ELF && target != DL_TARGET_IOP_IRX) || !size ||
            size > end - APP_START - 0x10000u) {
            return DL_APP_INVALID;
        }
        upload.buffer = (uint8_t *)((end - size) & ~(uintptr_t)63);
        upload.target = target;
        upload.size = size;
        upload.crc = get32(p->body + 5);
        upload.received = 0;
        upload.failed = false;
        upload.run_id = p->run_id;
        upload.state = RECEIVING;
        return DL_APP_OK;
    }
    case DL_CMD_UPLOAD_DATA: {
        bool ok = upload.state == RECEIVING && p->run_id == upload.run_id && p->length > 4 &&
                  get32(p->body) == upload.received &&
                  p->length - 4u <= upload.size - upload.received;
        if (ok) {
            memcpy(upload.buffer + upload.received, p->body + 4, p->length - 4u);
            upload.received += p->length - 4u;
        } else {
            upload.failed = true;
        }
        if (reply) {
            put32(reply, upload.received);
            *reply_length = 4;
        }
        return ok ? DL_APP_OK : DL_APP_INVALID;
    }
    case DL_CMD_UPLOAD_END:
        if (upload.state != RECEIVING || p->run_id != upload.run_id) {
            return DL_APP_WRONG_STATE;
        }
        if (upload.failed || upload.received != upload.size) {
            reset_upload();
            return DL_APP_INVALID;
        }
        if (dl_crc32(upload.buffer, upload.size) != upload.crc) {
            reset_upload();
            return DL_APP_CHECKSUM;
        }
        upload.state = READY;
        return DL_APP_OK;
    case DL_CMD_UPLOAD_ABORT:
        reset_upload();
        return DL_APP_OK;
    case DL_CMD_EXECUTE: {
        if (upload.state != READY || p->run_id != upload.run_id) {
            return DL_APP_WRONG_STATE;
        }
        if (upload.target == DL_TARGET_IOP_IRX) {
            return start_irx(p->body, p->length, reply, reply_length);
        }
        if (!make_arguments(p->body, p->length)) {
            return DL_APP_INVALID;
        }
        enum dl_app_status status = start_elf();
        if (status == DL_APP_OK) {
            say("Program started");
            *start_after = true;
        }
        return status;
    }
    case DL_CMD_RESET:
        *restart_after = true;
        return DL_APP_OK;
    default:
        return DL_APP_NOT_SUPPORTED;
    }
}

static void loader_thread(void *argument)
{
    (void)argument;
    static dl_ee_batch batch;
    static uint8_t reply[DL_APP_MAX_BODY];
    for (;;) {
        if (dl_ee_receive(&batch, 0) <= 0) {
            spin_us(10000);
            continue;
        }
        if (batch.session != upload.session) {
            upload.session = batch.session;
            if (upload.state == RECEIVING) {
                reset_upload();
            }
        }
        dl_packet packet;
        while (dl_ee_next(&batch, &packet)) {
            size_t reply_length = 0;
            bool restart_after = false, start_after = false;
            bool request = packet.kind == DL_APP_REQUEST;
            if (!request && packet.kind != DL_APP_EVENT) {
                continue;
            }
            enum dl_app_status status =
                handle(&packet, request ? reply : NULL, &reply_length, &restart_after, &start_after);
            if (request) {
                (void)dl_ee_respond(status, reply, reply_length);
            }
            if (start_after) {
                /* From here on the program owns the EE's SIF RPC state:
                 * no more RPC from the loader (RESET comes by mailbox). */
                (void)dl_ee_detach();
                spin_us(50000); /* let devlink.irx send the response */
                start_program();
                if (program_thread >= 0) {
                    for (;;) {
                        SleepThread();
                    }
                }
            }
            if (restart_after) {
                restart();
            }
        }
    }
}

/* ------------------------------------------------------------------ main */

static void reset_iop(void)
{
    SifInitRpc(0);
    while (!SifIopReset(NULL, 0)) {
    }
    while (!SifIopSync()) {
    }
    SifInitRpc(0);
    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();
}

static bool load(const char *name, unsigned char *irx, unsigned int size, const char *args)
{
    int result = 0;
    int id = SifExecModuleBuffer(irx, size, args ? strlen(args) + 1 : 0, args, &result);
    if (id < 0 || result == 1) {
        scr_printf("Could not load %s: %d/%d\n", name, id, result);
        return false;
    }
    return true;
}

int main(int argc, char *argv[])
{
    if (argc > 0 && argv[0] && strlen(argv[0]) < sizeof(self_path)) {
        strcpy(self_path, argv[0]);
    }
    init_scr();
    scr_printf("\n\n\n%s\n", IDENTITY);
    scr_printf("Loaded at 0x%08x-0x%08x\n", (unsigned)(uintptr_t)_ftext,
               (unsigned)(uintptr_t)_end);
    reset_iop();
    if (!load("sio2man", sio2man_irx, size_sio2man_irx, NULL) ||
        !load("devlink", devlink_irx, size_devlink_irx, NULL) || dl_ee_init() < 0 ||
        dl_ee_attach(IDENTITY) < 0) {
        SleepThread();
    }
    reset_upload();
    if ((size_t)(_edata - _fdata) > DL_DATA_BACKUP) {
        scr_printf(".data too large for its backup\n");
        SleepThread();
    }
    if (!start_reset_service()) {
        scr_printf("Could not set up the reset mailbox\n");
        SleepThread();
    }
    main_thread = GetThreadId();
    remember_base_threads();
    say(IDENTITY);
    say("Waiting for the host (memory card slot 2)");

    ee_thread_t thread = {0};
    thread.func = (void *)loader_thread;
    thread.stack = loader_stack;
    thread.stack_size = sizeof(loader_stack);
    thread.gp_reg = &_gp;
    thread.initial_priority = LOADER_PRIORITY;
    int id = CreateThread(&thread);
    if (id < 0 || StartThread(id, NULL) < 0) {
        say("Could not start the loader thread");
        SleepThread();
    }
    /* The loader and reset threads do the work. */
    ExitDeleteThread();
    return 0;
}
