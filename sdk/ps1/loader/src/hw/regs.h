#ifndef DL_PS1_REGS_H
#define DL_PS1_REGS_H

/* PS1 I/O registers used by the loader (KSEG1, uncached). See PSX-SPX:
   https://psx-spx.consoledev.net/iomap/ */

#include <stdint.h>

#define DL_REG16(address) (*(volatile uint16_t *)UINT32_C(address))
#define DL_REG32(address) (*(volatile uint32_t *)UINT32_C(address))

#define SIO0_MODE DL_REG16(0xbf801048)
#define SIO0_CTRL DL_REG16(0xbf80104a)
#define SIO0_BAUD DL_REG16(0xbf80104e)
#define IRQ_STATUS DL_REG16(0xbf801070)
#define IRQ_MASK DL_REG16(0xbf801074)
#define TIMER0_COUNT DL_REG16(0xbf801100)
#define TIMER1_COUNT DL_REG16(0xbf801110)
#define TIMER2_MODE DL_REG16(0xbf801124)
#define TIMER2_TARGET DL_REG16(0xbf801128)
#define GPU_GP0 DL_REG32(0xbf801810)
#define GPU_GP1 DL_REG32(0xbf801814)

#define IRQ_SIO0 0x0080u
/* First word of the kernel's A0 function table: non-zero once the BIOS has
   installed its kernel (mid-boot), garbage/zero before it (pre-boot). */
#define BIOS_A0_TABLE DL_REG32(0xa0000200)
/* 'E' on European BIOSes: selects PAL video timing. */
#define BIOS_REGION (*(volatile const char *)UINT32_C(0xbfc7ff52))

#endif
