#ifndef DL_PS1_CARTRIDGE_LAYOUT_H
#define DL_PS1_CARTRIDGE_LAYOUT_H

/* Mid-boot state shared by the ROM entry and the RAM monitor. Plain integer
   macros are also used by assembly; CMakeLists.txt mirrors the stack value.

   At the shell entry the BIOS frames occupy roughly [0x801ffdc0, 0x80200000)
   (measured in Redux with v1.0, v3.0E and v4.1 BIOSes). The cartridge monitor
   keeps its stack below the save area so that the shell can be resumed. */
#define DL_CART_SAVE_AREA 0x801ff000
/* Word offsets: r1..r31 at index r; then SR, EPC, HI, LO. */
#define DL_CART_SAVE_SR 128
#define DL_CART_SAVE_EPC 132
#define DL_CART_SAVE_HI 136
#define DL_CART_SAVE_LO 140
#define DL_CART_SAVE_SIZE 144
#define DL_CART_MONITOR_STACK 0x801fef00

#endif
