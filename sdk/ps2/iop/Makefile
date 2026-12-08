# devlink.irx: DevLink device on the IOP (needs PS2SDK, e.g. the ps2dev/ps2dev image).
#   make            -> irx/devlink.irx
DL_ROOT := ../../..

IOP_BIN = irx/devlink.irx
IOP_SRC_DIR = src/
IOP_INC_DIR = src/
IOP_OBJS = main.o sio2.o rpc.o tty.o frame.o link.o app.o device.o imports.o
IOP_INCS += -I$(DL_ROOT)/include -I../include
# The sd2psx firmware keeps 4 frames in flight; 8 on the console side is fine.
IOP_CFLAGS += -std=gnu99 -Wextra -Werror -DDL_TTY_OUT_SIZE=4096 -MMD -MP

all: $(IOP_BIN)

clean:
	rm -rf obj irx

include $(PS2SDK)/Defs.make
include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.iopglobal

# Shared protocol sources (frame, link, app, device).
$(IOP_OBJS_DIR)%.o: $(DL_ROOT)/src/%.c
	$(DIR_GUARD)
	$(IOP_C_COMPILE) -c $< -o $@

-include $(wildcard obj/*.d)
