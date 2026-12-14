# Shared rules for a capk app. An app Makefile sets APP, PKG, SRCS and includes this.
# ABIS (default: every ABI the toolchain builds) picks the lib/ABI/libmain.so the APK carries.
TOP      := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
API      ?= 30
ADB      ?= adb
OUT      ?= build
include $(TOP)/mk/toolchain.mk

RUNTIME  := $(addprefix $(TOP)/runtime/,capk.c gfx.c ui.c files.c audio.c sensor.c jni.c net.c)
ALLSRC   := $(SRCS) $(RUNTIME)
vpath %.c $(sort $(dir $(ALLSRC)))

# Every file under the app's assets/ goes into the APK at the same path (no dotfiles; names
# with spaces are not supported). assets.list holds the list, so removing one rebuilds the APK.
rfind     = $(foreach f,$(wildcard $(1)/*),$(if $(wildcard $f/.),$(call rfind,$f),$f))
ASSETS   := $(sort $(call rfind,assets))
ifneq ($(if $(wildcard $(OUT)/assets.list),$(file <$(OUT)/assets.list),missing),$(ASSETS))
$(shell mkdir -p $(OUT))
$(file >$(OUT)/assets.list,$(ASSETS))
endif

# The launcher icon, named in the manifest as android:icon="@mipmap/icon": drawn by icon.c
# (app_icon(), see capk.h) at build time, or icon.png, a square image of the whole 108dp
# adaptive icon with the color ICON_BG (hex RRGGBB, no '#': it starts a make comment) behind
# it. Without either, Android shows its default icon.
ICON     := $(firstword $(wildcard icon.c icon.png))
ICON_BG  ?= 000000
HOSTCC   ?= cc
ARSC     := $(if $(ICON),$(OUT)/resources.arsc)
RES      := $(if $(ICON),res/mipmap-anydpi-v26/icon.xml res/mipmap-xxxhdpi/icon_fg.png)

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

$(OUT)/AndroidManifest.bin: AndroidManifest.xml $(T)/axml $(ARSC) | $(OUT)
	$(T)/axml $(if $(ARSC),-r $(OUT)/res.ids) $< $@

# icon: 432 px is 108dp at xxxhdpi, the largest density; Android scales it down
$(OUT)/mkicon: icon.c $(TOP)/tools/mkicon.c $(TOP)/tools/png.c $(TOP)/tools/png.h \
    $(TOP)/runtime/gfx.c $(TOP)/runtime/capk.h | $(OUT)
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -Wpedantic -I$(TOP)/runtime -I$(TOP)/tools \
	    -idirafter $(TOP)/platform/include -o $@ $(filter %.c,$^) -lm
ifeq ($(ICON),icon.c)
$(OUT)/res/mipmap-xxxhdpi/icon_fg.png: $(OUT)/mkicon
	mkdir -p $(@D)
	$< 432 $@ > $(OUT)/icon_bg.txt
else
$(OUT)/res/mipmap-xxxhdpi/icon_fg.png: icon.png
	mkdir -p $(@D)
	cp $< $@
	echo '#$(ICON_BG)' > $(OUT)/icon_bg.txt
endif
$(OUT)/resources.arsc: $(OUT)/res/mipmap-xxxhdpi/icon_fg.png $(T)/arsc
	$(T)/arsc -p $(PKG) -o $@ -i $(OUT)/res.ids \
	    mipmap/icon@anydpi-v26=res/mipmap-anydpi-v26/icon.xml \
	    mipmap/icon_fg@xxxhdpi=res/mipmap-xxxhdpi/icon_fg.png \
	    color/icon_bg=$$(cat $(OUT)/icon_bg.txt)
$(OUT)/res/mipmap-anydpi-v26/icon.xml: $(TOP)/mk/icon.xml $(OUT)/resources.arsc $(T)/axml
	mkdir -p $(@D)
	$(T)/axml -r $(OUT)/res.ids $< $@

$(OUT)/$(APP).unsigned.apk: $(OUT)/AndroidManifest.bin $(ABIS:%=$(OUT)/%/libmain.so) $(T)/apkzip \
    $(OUT)/assets.list $(ASSETS) $(ARSC) $(RES:%=$(OUT)/%)
	$(T)/apkzip -o $@ AndroidManifest.xml=$(OUT)/AndroidManifest.bin \
	    $(foreach a,$(ABIS),lib/$(a)/libmain.so=$(OUT)/$(a)/libmain.so) \
	    $(if $(ARSC),resources.arsc=$(ARSC)) $(foreach f,$(RES),$f=$(OUT)/$f) \
	    $(foreach f,$(ASSETS),$f=$f)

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
