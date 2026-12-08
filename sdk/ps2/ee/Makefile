# libdevlink.a: EE client of devlink.irx (needs PS2SDK).
DL_ROOT := ../../..

EE_LIB = lib/libdevlink.a
EE_OBJS = obj/devlink_ee.o obj/app.o
EE_INCS += -I$(DL_ROOT)/include -I../include
EE_CFLAGS += -std=gnu99 -Wextra -Werror -MMD -MP

all: $(EE_LIB)

clean:
	rm -rf obj lib

include $(PS2SDK)/Defs.make
include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal

obj/%.o: src/%.c
	$(DIR_GUARD)
	$(EE_C_COMPILE) -c $< -o $@

obj/%.o: $(DL_ROOT)/src/%.c
	$(DIR_GUARD)
	$(EE_C_COMPILE) -c $< -o $@

-include $(wildcard obj/*.d)
