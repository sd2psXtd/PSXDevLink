# devlink-ttytest.elf: PS2 DevLink TTY test (libdevlink example).
DL_ROOT := ../../../..

EE_BIN = devlink-ttytest.elf
EE_OBJS = obj/main.o obj/sio2man_irx.o obj/devlink_irx.o
EE_INCS += -I$(DL_ROOT)/include -I../../include
EE_CFLAGS += -std=gnu99 -Wextra -Werror -MMD -MP
EE_LDFLAGS += -L../../ee/lib -s
EE_LIBS += -ldevlink

all: $(EE_BIN)

clean:
	rm -rf obj $(EE_BIN)

include $(PS2SDK)/Defs.make
include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal

$(EE_BIN): ../../ee/lib/libdevlink.a

obj/%.o: src/%.c
	$(DIR_GUARD)
	$(EE_C_COMPILE) -c $< -o $@

obj/sio2man_irx.c: $(PS2SDK)/iop/irx/sio2man.irx
	$(DIR_GUARD)
	bin2c $< $@ sio2man_irx

obj/devlink_irx.c: ../../iop/irx/devlink.irx
	$(DIR_GUARD)
	bin2c $< $@ devlink_irx

obj/%_irx.o: obj/%_irx.c
	$(EE_C_COMPILE) -c $< -o $@

-include $(wildcard obj/*.d)
