# Shared rules for a capk app. An app Makefile sets APP, PKG, SRCS and includes this.
TOP      := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
API      ?= 29
ADB      ?= adb
OUT      ?= build
include $(TOP)/mk/toolchain.mk

RUNTIME  := $(TOP)/runtime/capk.c $(TOP)/runtime/gfx.c
ALLSRC   := $(SRCS) $(RUNTIME)
OBJS     := $(patsubst %.c,$(OUT)/obj/%.o,$(notdir $(ALLSRC)))
vpath %.c $(sort $(dir $(ALLSRC)))

KEY      ?= $(TOP)/keys/debug.key
CERT     ?= $(TOP)/keys/debug.crt

apk: $(OUT)/$(APP).apk

$(OUT)/obj/%.o: %.c | $(OUT)/obj
	$(ACC) $(ACFLAGS) -MMD -MP -c -o $@ $<

$(OUT)/libmain.so: $(OBJS) $(STUBS)
	$(ACC) $(ACFLAGS) $(ALDFLAGS) -o $@ $(OBJS) $(LIBS)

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
