# devlink-loader.elf: PS2 DevLink loader (ps2link counterpart), loaded at 0x01E00000.
# Build ../iop (devlink.irx) and ../ee (libdevlink.a) first, or use ../Makefile.
DL_ROOT := ../../..
LOAD_ADDRESS ?= 0x01e00000

EE_BIN = devlink-loader.elf
EE_OBJS = obj/entry.o obj/main.o obj/elf_preflight.o obj/frame.o obj/sio2man_irx.o obj/devlink_irx.o
EE_INCS += -I$(DL_ROOT)/include -I../include -I$(DL_ROOT)/platform/ps2
EE_CFLAGS += -std=gnu99 -Wextra -Werror -Os -MMD -MP -DDL_DATA_BACKUP=0x10000
ifdef DEVLINK_VERSION
EE_CFLAGS += -DDL_LOADER_VERSION=\"$(DEVLINK_VERSION)\"
endif
EE_LDFLAGS += -L../ee/lib -s -Wl,-e,_dl_entry
EE_LIBS += -ldevlink -ldebug -lpatches
EE_LINKFILE = obj/linkfile

all: $(EE_BIN)

clean:
	rm -rf obj $(EE_BIN)

include $(PS2SDK)/Defs.make
include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal

$(EE_BIN): obj/linkfile ../ee/lib/libdevlink.a

# ps2sdk's linkfile, moved to LOAD_ADDRESS.
obj/linkfile: $(PS2SDK)/ee/startup/linkfile
	$(DIR_GUARD)
	sed 's/\.text 0x00100000:/.text $(LOAD_ADDRESS):/' $< > $@
	grep -q '$(LOAD_ADDRESS)' $@

obj/%.o: src/%.S
	$(DIR_GUARD)
	$(EE_CC) $(EE_CFLAGS) -c $< -o $@

obj/%.o: src/%.c
	$(DIR_GUARD)
	$(EE_C_COMPILE) -c $< -o $@

obj/%.o: $(DL_ROOT)/src/%.c
	$(DIR_GUARD)
	$(EE_C_COMPILE) -c $< -o $@

obj/elf_preflight.o: $(DL_ROOT)/platform/ps2/elf_preflight.c
	$(DIR_GUARD)
	$(EE_C_COMPILE) -c $< -o $@

obj/sio2man_irx.c: $(PS2SDK)/iop/irx/sio2man.irx
	$(DIR_GUARD)
	bin2c $< $@ sio2man_irx

obj/devlink_irx.c: ../iop/irx/devlink.irx
	$(DIR_GUARD)
	bin2c $< $@ devlink_irx

obj/%_irx.o: obj/%_irx.c
	$(EE_C_COMPILE) -c $< -o $@

-include $(wildcard obj/*.d)
