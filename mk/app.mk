# Shared rules for a capk app. An app Makefile sets APP, PKG, SRCS and includes this.
# ABIS (default: every ABI the toolchain builds) picks the lib/ABI/libmain.so the APK carries.
TOP      := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
API      ?= 29
ADB      ?= adb
OUT      ?= build
include $(TOP)/mk/toolchain.mk

RUNTIME  := $(TOP)/runtime/capk.c $(TOP)/runtime/gfx.c
ALLSRC   := $(SRCS) $(RUNTIME)
vpath %.c $(sort $(dir $(ALLSRC)))

KEY      ?= $(TOP)/keys/debug.key
CERT     ?= $(TOP)/keys/debug.crt

apk: $(OUT)/$(APP).apk

# per ABI: build/ABI/obj/*.o -> build/ABI/libmain.so -> lib/ABI/libmain.so in the APK
define abi_rules
OBJS_$(1) := $(patsubst %.c,$(OUT)/$(1)/obj/%.o,$(notdir $(ALLSRC)))
$(OUT)/$(1)/obj/%.o: %.c | $(OUT)/$(1)/obj
	$(ACC) $(call acflags,$(1)) -MMD -MP -c -o $$@ $$<
$(OUT)/$(1)/libmain.so: $$(OBJS_$(1)) $(call stubs,$(1))
	$(ACC) $(call acflags,$(1)) $(ALDFLAGS) -o $$@ $$(OBJS_$(1)) $(call libs,$(1))
$(OUT)/$(1)/obj:
	mkdir -p $$@
endef
$(foreach a,$(ABIS),$(eval $(call abi_rules,$(a))))

$(OUT)/AndroidManifest.bin: AndroidManifest.xml $(T)/axml | $(OUT)
	$(T)/axml $< $@

$(OUT)/$(APP).unsigned.apk: $(OUT)/AndroidManifest.bin $(ABIS:%=$(OUT)/%/libmain.so) $(T)/apkzip
	$(T)/apkzip -o $@ AndroidManifest.xml=$(OUT)/AndroidManifest.bin \
	    $(foreach a,$(ABIS),lib/$(a)/libmain.so=$(OUT)/$(a)/libmain.so)

$(OUT)/$(APP).apk: $(OUT)/$(APP).unsigned.apk $(T)/apksign $(KEY) $(CERT)
	rm -f $@
	$(T)/apksign -k $(KEY) -c $(CERT) -o $@ $<

$(T)/%:
	$(MAKE) -C $(TOP) tools
$(KEY) $(CERT):
	$(MAKE) -C $(TOP) keys

$(OUT):
	mkdir -p $@

install: $(OUT)/$(APP).apk
	$(ADB) install -r $<
run:
	$(ADB) shell am start -n $(PKG)/android.app.NativeActivity
# Waydroid: like run, but the app gets its own desktop window (scripts/waydroid.sh)
wrun:
	$(TOP)/scripts/waydroid.sh run $(PKG)
stop:
	$(ADB) shell am force-stop $(PKG)
log:
	$(ADB) logcat -v brief capk:V '*:S'
uninstall:
	$(ADB) uninstall $(PKG)
clean:
	rm -rf $(OUT)

.PHONY: apk install run wrun stop log uninstall clean
-include $(foreach a,$(ABIS),$(OBJS_$(a):.o=.d))
