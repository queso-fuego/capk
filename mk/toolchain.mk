# capk target toolchain: compiler/linker flags, and what the apps share, per Android ABI:
# link-time stub libraries and the compiled runtime.
# Included by app.mk and the top and tests/ Makefiles; the includer sets TOP.
API      ?= 31
PLATFORM := $(TOP)/platform
T        := $(TOP)/bin
STUBROOT := $(T)/lib
OBJROOT  ?= $(T)/obj

# Build in parallel unless -j says otherwise (-j1: one step at a time), but not with `clean`
# among several targets: it would delete files as the others make them.
ifeq ($(filter -j% --jobserver%,$(MAKEFLAGS))$(filter clean,$(MAKECMDGOALS)),)
MAKEFLAGS += -j$(shell nproc 2>/dev/null || echo 4)
endif

# Headers: capk's own (platform/include) first, then the compiler's freestanding ones
# (stddef.h, stdarg.h, stdbool.h, float.h). Libraries: link-time stubs that stubgen
# builds from platform/lib/*.syms into bin/lib/ABI/; the device's real libraries are used
# at run time.
#
# Toolchain: clang if installed, otherwise the host GCC. clang builds every ABI in ABIS;
# GCC builds only its host's (aarch64 -> arm64-v8a, x86_64 -> x86_64: same ABI as Android).
TOOLCHAIN ?= $(if $(shell command -v clang),clang,gcc)
ALL_ABIS := arm64-v8a x86_64
TRIPLE_arm64-v8a := aarch64-linux-android
TRIPLE_x86_64    := x86_64-linux-android

COMMON   := -std=c99 -O2 -fPIC -Wall -Wextra -Wpedantic -fvisibility=hidden -ffunction-sections \
            -fdata-sections $(NOLIBC) -isystem $(PLATFORM)/include -I$(TOP)/runtime
LDCOMMON := -shared -nostdlib -Wl,-z,max-page-size=16384 -Wl,--gc-sections -Wl,--no-undefined \
            -Wl,--build-id=sha1 -Wl,-soname,libmain.so -s -Wl,--as-needed
# arm64: atomic read-modify-writes inline, not calls to the __aarch64_* helpers in
# compiler-rt or libgcc, which capk does not link
ATOMICS   = $(if $(filter arm64-v8a,$(1)),-mno-outline-atomics)
ifeq ($(TOOLCHAIN),clang)
ACC      := clang
ABIS     ?= $(ALL_ABIS)
NOLIBC   := -nostdlibinc
acflags   = --target=$(TRIPLE_$(1))$(API) $(COMMON) $(call ATOMICS,$(1))
ALDFLAGS := -fuse-ld=lld $(LDCOMMON)
else
ACC      := gcc
NOLIBC   := -nostdinc
GCC_INC  := $(shell gcc -print-file-name=include)
GCC_ABI  := $(patsubst aarch64,arm64-v8a,$(firstword $(subst -, ,$(shell gcc -dumpmachine))))
ABIS     ?= $(GCC_ABI)
# Android's x86_64 long double is IEEE quad, not x87 extended
acflags   = -D__ANDROID__ $(if $(filter x86_64,$(1)),-mlong-double-128) $(COMMON) $(call ATOMICS,$(1)) \
            -isystem $(GCC_INC)
ALDFLAGS := -Wl,--hash-style=gnu $(LDCOMMON)
ifneq ($(filter-out $(GCC_ABI),$(ABIS)),)
$(error GCC on this host builds only $(GCC_ABI), not $(filter-out $(GCC_ABI),$(ABIS)); use clang or set ABIS)
endif
endif
ifneq ($(filter-out $(ALL_ABIS),$(ABIS)),)
$(error unknown ABI $(filter-out $(ALL_ABIS),$(ABIS)); known: $(ALL_ABIS))
endif

STUBLIBS := libandroid liblog libc libm libdl libnativewindow libaaudio libjnigraphics libz libcamera2ndk libmediandk \
            libEGL libGLESv3
stubs     = $(STUBLIBS:%=$(STUBROOT)/$(1)/%.so)
libs      = $(LIBS) -L$(STUBROOT)/$(1) $(STUBLIBS:lib%=-l%)

# one ABI's flags as plain variables, for single-ABI users (tests/Makefile)
ABI      ?= $(firstword $(ABIS))
ACFLAGS   = $(call acflags,$(ABI))
STUBS     = $(call stubs,$(ABI))

define stub_rule
$(STUBROOT)/$(1)/%.so: $(PLATFORM)/lib/%.syms $(T)/stubgen
	@mkdir -p $$(@D)
	$(T)/stubgen -a $(1) -o $$@ $$<
endef
$(foreach a,$(ALL_ABIS),$(eval $(call stub_rule,$(a))))

# The runtime, compiled once for all apps: runtime/*.c -> bin/obj/TOOLCHAIN-ABI-API/*.o. Flags
# are not tracked, but a change to this file compiles it again.
RUNTIME  := capk.c loop.c gfx.c ui.c edit.c font.c cff.c emoji.c gl.c files.c audio.c sensor.c jni.c net.c \
            image.c camera.c pdf.c qr.c codec.c decode.c encode.c mp4.c film.c video.c walk.c scroll.c
objdir    = $(OBJROOT)/$(TOOLCHAIN)-$(1)-$(API)
rtobjs    = $(RUNTIME:%.c=$(objdir)/%.o)
define runtime_rule
$(objdir)/%.o: $(TOP)/runtime/%.c $(TOP)/mk/toolchain.mk
	@mkdir -p $$(@D)
	$(ACC) $(call acflags,$(1)) -MMD -MP -c -o $$@ $$<
-include $(wildcard $(objdir)/*.d)
endef
$(foreach a,$(ABIS),$(eval $(call runtime_rule,$(a))))

# capk's renderer and PNG writer for the host, shared by the programs that draw the icons
HOSTCC   ?= cc
ICONFLAGS := -std=c99 -O2 -Wall -Wextra -Wpedantic -I$(TOP)/runtime -I$(TOP)/tools \
             -idirafter $(PLATFORM)/include
ICONOBJS := $(OBJROOT)/host/gfx.o $(OBJROOT)/host/png.o
$(OBJROOT)/host/gfx.o: $(TOP)/runtime/gfx.c $(TOP)/runtime/capk.h
$(OBJROOT)/host/png.o: $(TOP)/tools/png.c $(TOP)/tools/png.h
$(ICONOBJS): $(TOP)/mk/toolchain.mk
	@mkdir -p $(@D)
	$(HOSTCC) $(ICONFLAGS) -c -o $@ $(filter %.c,$^)
