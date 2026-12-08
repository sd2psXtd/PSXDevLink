/* "tty" driver (as udptty does): IOP printf and EE stdout/stderr go to the
 * DevLink TTY, EE stdin reads host input. */
#include "irx_imports.h"
#include "devlink_iop.h"

#define DEVNAME "tty"

IOMAN_RETURN_VALUE_IMPL(EIO);

static int tty_nop(void)
{
    return 0;
}

static int tty_open(iop_file_t *file, const char *name, int flags)
{
    (void)file;
    (void)name;
    (void)flags;
    return 0;
}

static int tty_write(iop_file_t *file, void *data, int size)
{
    (void)file;
    return size > 0 ? (int)dl_tty_write_blocking(data, (size_t)size) : 0;
}

/* Blocks until at least one byte of host input is available. */
static int tty_read(iop_file_t *file, void *data, int size)
{
    (void)file;
    if (size <= 0) {
        return 0;
    }
    for (;;) {
        dl_lock();
        size_t n = dl_device_tty_read(&dl_dev, data, (size_t)size);
        dl_unlock();
        if (n) {
            return (int)n;
        }
        DelayThread(10000);
    }
}

static iop_device_ops_t tty_ops = {
    (void *)&tty_nop,         // init
    (void *)&tty_nop,         // deinit
    IOMAN_RETURN_VALUE(EIO),  // format
    &tty_open,                // open
    (void *)&tty_nop,         // close
    &tty_read,                // read
    &tty_write,               // write
    IOMAN_RETURN_VALUE(EIO),  // lseek
    IOMAN_RETURN_VALUE(EIO),  // ioctl
    IOMAN_RETURN_VALUE(EIO),  // remove
    IOMAN_RETURN_VALUE(EIO),  // mkdir
    IOMAN_RETURN_VALUE(EIO),  // rmdir
    IOMAN_RETURN_VALUE(EIO),  // dopen
    IOMAN_RETURN_VALUE(EIO),  // dclose
    IOMAN_RETURN_VALUE(EIO),  // dread
    IOMAN_RETURN_VALUE(EIO),  // getstat
    IOMAN_RETURN_VALUE(EIO),  // chstat
};

static iop_device_t tty_device = {DEVNAME, IOP_DT_CHAR | IOP_DT_CONS, 1, "TTY via DevLink",
                                  &tty_ops};

int dl_tty_install(void)
{
    DelDrv(DEVNAME);
    if (AddDrv(&tty_device) < 0) {
        return -1;
    }
    close(0);
    open(DEVNAME "00:", 0x1000 | O_RDWR);
    close(1);
    open(DEVNAME "00:", O_WRONLY);
    return 0;
}
