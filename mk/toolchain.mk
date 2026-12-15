# capk target toolchain: compiler/linker flags and link-time stub libraries, per Android ABI.
# Included by app.mk and tests/Makefile; the includer sets TOP.
API      ?= 31
PLATFORM := $(TOP)/platform
T        := $(TOP)/bin
STUBROOT := $(T)/lib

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
            -fdata-sections -nostdinc -isystem $(PLATFORM)/include -I$(TOP)/runtime
LDCOMMON := -shared -nostdlib -Wl,-z,max-page-size=16384 -Wl,--gc-sections -Wl,--no-undefined \
            -Wl,--build-id=sha1 -Wl,-soname,libmain.so -s -Wl,--as-needed
# arm64: atomic read-modify-writes inline, not calls to the __aarch64_* helpers in
# compiler-rt or libgcc, which capk does not link
ATOMICS   = $(if $(filter arm64-v8a,$(1)),-mno-outline-atomics)
ifeq ($(TOOLCHAIN),clang)
ACC      := clang
ABIS     ?= $(ALL_ABIS)
CLANG_INC := $(shell clang -print-resource-dir)/include
acflags   = --target=$(TRIPLE_$(1))$(API) $(COMMON) $(call ATOMICS,$(1)) -isystem $(CLANG_INC)
ALDFLAGS := -fuse-ld=lld $(LDCOMMON)
else
ACC      := gcc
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

STUBLIBS := libandroid liblog libc libm libdl libaaudio libjnigraphics libz libcamera2ndk libmediandk \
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
