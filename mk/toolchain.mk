# capk target toolchain: compiler/linker flags and link-time stub libraries.
# Included by app.mk and tests/Makefile; the includer sets TOP.
API      ?= 29
PLATFORM := $(TOP)/platform
T        := $(TOP)/bin
STUBDIR  := $(T)/lib

# Headers: capk's own (platform/include) first, then the compiler's freestanding ones
# (stddef.h, stdarg.h, stdbool.h, float.h). Libraries: link-time stubs that stubgen
# builds from platform/lib/*.syms; the phone's real libraries are used at run time.
# Toolchain: clang if installed, otherwise the host GCC (native aarch64, same ABI).
TOOLCHAIN ?= $(if $(shell command -v clang),clang,gcc)
COMMON   := -std=c11 -O2 -fPIC -Wall -Wextra -fvisibility=hidden -ffunction-sections \
            -fdata-sections -nostdinc -isystem $(PLATFORM)/include -I$(TOP)/runtime
LDCOMMON := -shared -nostdlib -Wl,-z,max-page-size=16384 -Wl,--gc-sections -Wl,--no-undefined \
            -Wl,--build-id=sha1 -Wl,-soname,libmain.so -s -Wl,--as-needed
ifeq ($(TOOLCHAIN),clang)
ACC      := clang
ACFLAGS  := --target=aarch64-linux-android$(API) $(COMMON) \
            -isystem $(shell clang -print-resource-dir)/include
ALDFLAGS := -fuse-ld=lld $(LDCOMMON)
else
ACC      := gcc
ACFLAGS  := -D__ANDROID__ $(COMMON) -isystem $(shell gcc -print-file-name=include)
ALDFLAGS := -Wl,--hash-style=gnu $(LDCOMMON)
endif
STUBLIBS := libandroid liblog libc libm libdl
STUBS    := $(STUBLIBS:%=$(STUBDIR)/%.so)
LIBS     += -L$(STUBDIR) $(STUBLIBS:lib%=-l%)

$(STUBDIR)/%.so: $(PLATFORM)/lib/%.syms $(T)/stubgen
	@mkdir -p $(STUBDIR)
	$(T)/stubgen -o $@ $<
