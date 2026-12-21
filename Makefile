# ultramini emulator

CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -pedantic -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -pthread
LDFLAGS += -pthread

# ---- Berkeley SoftFloat (IEEE floating point) ----------------------------------
#
# SoftFloat has a build directory per host platform. Its defines must match
# how the library was built:
#   SOFTFLOAT_FAST_INT64  the library is built with it; without it the
#                         by-value 80-bit functions are not declared
#   LITTLEENDIAN          host byte order; it sets the field order of
#                         extFloat80_t, so getting it wrong corrupts values
#   THREAD_LOCAL          SoftFloat keeps its rounding mode, exception flags
#                         and extF80 precision in global variables; making
#                         them thread-local gives every CPU thread its own
SOFTFLOAT_DIR       = third_party/berkeley-softfloat-3
SOFTFLOAT_PLATFORM ?= Linux-x86_64-GCC
SOFTFLOAT_BUILD_DIR = $(SOFTFLOAT_DIR)/build/$(SOFTFLOAT_PLATFORM)
SOFTFLOAT_LIBRARY   = $(SOFTFLOAT_BUILD_DIR)/softfloat.a
SOFTFLOAT_CFLAGS    = -I$(SOFTFLOAT_DIR)/source/include -DSOFTFLOAT_FAST_INT64 -DLITTLEENDIAN \
                      -DTHREAD_LOCAL=_Thread_local
# The options SoftFloat's own Linux-x86_64-GCC build uses, plus THREAD_LOCAL.
SOFTFLOAT_BUILD_OPTIONS = -DSOFTFLOAT_ROUND_ODD -DINLINE_LEVEL=5 -DSOFTFLOAT_FAST_DIV32TO16 \
                          -DSOFTFLOAT_FAST_DIV64TO32 -DTHREAD_LOCAL=_Thread_local

CFLAGS += $(SOFTFLOAT_CFLAGS)

# ---- ultramini -------------------------------------------------------------------

SOURCES = \
	src/main.c \
	src/console.c \
	src/machine.c \
	src/cpu.c \
	src/isa.c \
	src/mmu.c \
	src/memory.c \
	src/interrupt.c \
	src/device.c \
	src/util.c \
	src/tags.c \
	src/floats.c \
	src/activation.c \
	src/devices/tty.c \
	src/devices/rtc.c \
	src/devices/disk.c

OBJECTS = $(SOURCES:src/%.c=build/%.o)
DEPENDENCIES = $(OBJECTS:.o=.d)

ultramini: $(OBJECTS) $(SOFTFLOAT_LIBRARY)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(SOFTFLOAT_LIBRARY)

build/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(SOFTFLOAT_LIBRARY):
	$(MAKE) -C $(SOFTFLOAT_BUILD_DIR) SOFTFLOAT_OPTS="$(SOFTFLOAT_BUILD_OPTIONS)"

# "clean" removes ultramini's own build; "distclean" also removes SoftFloat's.
clean:
	rm -rf build ultramini

distclean: clean
	$(MAKE) -C $(SOFTFLOAT_BUILD_DIR) clean

.PHONY: clean distclean

-include $(DEPENDENCIES)
