# Shared rules for a capk app. An app Makefile sets APP, PKG, SRCS and includes this.
TOP      := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
API      ?= 29
SYSROOT  ?= $(TOP)/sysroot
LIBDIR   := $(SYSROOT)/usr/lib/aarch64-linux-android/$(API)
BUILTINS := $(wildcard $(SYSROOT)/clang-rt/libclang_rt.builtins-aarch64-android.a)
ADB      ?= adb
OUT      ?= build

# Toolchain: clang if installed, otherwise the host GCC (native aarch64, same ABI).
TOOLCHAIN ?= $(if $(shell command -v clang),clang,gcc)
COMMON   := -std=c11 -O2 -fPIC -Wall -Wextra -fvisibility=hidden -ffunction-sections \
            -fdata-sections -I$(TOP)/runtime
LDCOMMON := -shared -nostdlib -Wl,-z,max-page-size=16384 -Wl,--gc-sections -Wl,--no-undefined \
            -Wl,--build-id=sha1 -Wl,-soname,libmain.so -s
ifeq ($(TOOLCHAIN),clang)
ACC      := clang
ACFLAGS  := --target=aarch64-linux-android$(API) --sysroot=$(SYSROOT) $(COMMON)
ALDFLAGS := -fuse-ld=lld $(LDCOMMON)
else
ACC      := gcc
ACFLAGS  := -nostdinc -isystem $(shell gcc -print-file-name=include) \
            -isystem $(SYSROOT)/usr/include/aarch64-linux-android -isystem $(SYSROOT)/usr/include \
            -D__ANDROID__ -D__ANDROID_API__=$(API) -include $(TOP)/runtime/gcc-bionic.h $(COMMON)
ALDFLAGS := -Wl,--hash-style=gnu $(LDCOMMON)
endif
LIBS     += -landroid -llog -lm -lc -ldl

RUNTIME  := $(TOP)/runtime/capk.c $(TOP)/runtime/gfx.c
ALLSRC   := $(SRCS) $(RUNTIME)
OBJS     := $(patsubst %.c,$(OUT)/obj/%.o,$(notdir $(ALLSRC)))
vpath %.c $(sort $(dir $(ALLSRC)))

KEY      ?= $(TOP)/keys/debug.key
CERT     ?= $(TOP)/keys/debug.crt
T        := $(TOP)/bin

apk: $(OUT)/$(APP).apk

$(OUT)/obj/%.o: %.c | $(OUT)/obj
	$(ACC) $(ACFLAGS) -MMD -MP -c -o $@ $<

$(OUT)/libmain.so: $(OBJS)
	$(ACC) $(ACFLAGS) $(ALDFLAGS) -o $@ $(LIBDIR)/crtbegin_so.o $(OBJS) \
	    -L$(LIBDIR) $(LIBS) $(BUILTINS) $(LIBDIR)/crtend_so.o

$(OUT)/AndroidManifest.bin: AndroidManifest.xml $(T)/axml | $(OUT)
	$(T)/axml $< $@

$(OUT)/$(APP).unsigned.apk: $(OUT)/AndroidManifest.bin $(OUT)/libmain.so $(T)/apkzip
	$(T)/apkzip -o $@ AndroidManifest.xml=$(OUT)/AndroidManifest.bin \
	    lib/arm64-v8a/libmain.so=$(OUT)/libmain.so

$(OUT)/$(APP).apk: $(OUT)/$(APP).unsigned.apk $(T)/apksign $(KEY) $(CERT)
	rm -f $@
	$(T)/apksign -k $(KEY) -c $(CERT) -o $@ $<

$(T)/%:
	$(MAKE) -C $(TOP) tools
$(KEY) $(CERT):
	$(MAKE) -C $(TOP) keys

$(OUT) $(OUT)/obj:
	mkdir -p $@

install: $(OUT)/$(APP).apk
	$(ADB) install -r $<
run:
	$(ADB) shell am start -n $(PKG)/android.app.NativeActivity
stop:
	$(ADB) shell am force-stop $(PKG)
log:
	$(ADB) logcat -v brief capk:V '*:S'
uninstall:
	$(ADB) uninstall $(PKG)
clean:
	rm -rf $(OUT)

.PHONY: apk install run stop log uninstall clean
-include $(OBJS:.o=.d)
