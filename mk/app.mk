# Shared rules for a capk app. An app Makefile sets APP, PKG, SRCS and includes this.
# ABIS (default: every ABI the toolchain builds) picks the lib/ABI/libmain.so the APK carries.
TOP      := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
API      ?= 31
ADB      ?= adb
OUT      ?= build
.DEFAULT_GOAL := apk
include $(TOP)/mk/toolchain.mk

# `make install run log` does those in the order given, not side by side
goals    := $(filter install run wrun stop log uninstall,$(MAKECMDGOALS))
$(foreach g,$(goals),$(if $(before),$(eval $(g): | $(before)))$(eval before := $(g)))

# Every APK has a classes.dex, with the two classes that tell a screen reader what is on the screen
# (runtime/access.c), so the manifest says android:hasCode="true". These add classes to it:
# WAKE := 1: an alarm can start the app again after Android killed it (capk_wake_at in capk.h), with one
# class, that loads libmain.so for the broadcast.
# PLAY := 1: it plays on in the background (capk_media in capk.h), with three classes of its own.
# WIDGET := 1: it has a home screen widget (capk_widget in capk.h), with a class and the three
# resources below. The manifest names @xml/widget_info: the app's widget.xml, or mk/widget.xml.
# LOCATION := 1: it asks where the phone is (capk_location_start in capk.h), with three classes; LOCATION := once:
# only now and then (capk_location_once), with two, and no service in the manifest.
# RECORD := 1: it records on in the background (capk_record_background in capk.h), with one class.
# STAY := 1: it goes on in the background (capk_background in capk.h), with one class.
# SHARE := 1: it gives other apps files (capk_share_file in capk.h), with one class.
# BLE := 1: it uses Bluetooth LE (capk_ble_scan in capk.h), with three classes.
# JOB := 1: Android runs it every so often, also when it is closed (capk_job in capk.h), with one class.
WAKE     ?=
PLAY     ?=
WIDGET   ?=
LOCATION ?=
SHARE    ?=
RECORD   ?=
STAY     ?=
BLE      ?=
JOB      ?=
CLASSES  := access $(if $(WAKE),wake) $(if $(PLAY),play) $(if $(WIDGET),widget) $(if $(LOCATION),place) \
            $(if $(filter-out once,$(LOCATION)),location) $(if $(SHARE),share) $(if $(RECORD),record) $(if $(STAY),stay) \
            $(if $(BLE),ble) $(if $(JOB),job)
DEX      := $(OUT)/classes.dex
RUNTIME  += $(CLASSES:%=%.c)
vpath %.c $(sort $(dir $(SRCS)))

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
# The themed icon of Android 13+ is drawn by app_icon_mono() in icon.c, or is icon_mono.png,
# white with an alpha channel. Without either, Android themes the colored icon its own way.
ICON     := $(firstword $(wildcard icon.c icon.png))
ICON_BG  ?= 000000
MONO     := $(strip $(if $(filter icon.c,$(ICON)),$(shell grep -l '^void app_icon_mono' icon.c),\
                 $(if $(ICON),$(wildcard icon_mono.png))))
ARSC     := $(if $(ICON),$(OUT)/resources.arsc)
RES      := $(if $(ICON),res/mipmap-anydpi-v26/icon.xml res/mipmap-xxxhdpi/icon_fg.png) \
            $(if $(MONO),res/mipmap-xxxhdpi/icon_mono.png)
ifneq ($(WIDGET),)
$(if $(ICON),,$(error WIDGET := 1 needs an icon.c or icon.png, which the launcher lists the widget with))
WIDGET_RES := xml/widget_info layout/widget layout/widget_tap
WIDGET_XML := $(firstword $(wildcard widget.xml) $(TOP)/mk/widget.xml)
RES      += $(WIDGET_RES:%=res/%.xml)
endif

KEY      ?= $(TOP)/keys/debug.key
CERT     ?= $(TOP)/keys/debug.crt

apk: $(OUT)/$(APP).apk

# per ABI: build/ABI/obj/*.o and the shared runtime (toolchain.mk) -> build/ABI/libmain.so
# -> lib/ABI/libmain.so in the APK
define abi_rules
OBJS_$(1) := $(patsubst %.c,$(OUT)/$(1)/obj/%.o,$(notdir $(SRCS)))
$(OUT)/$(1)/obj/%.o: %.c | $(OUT)/$(1)/obj
	$(ACC) $(call acflags,$(1)) -MMD -MP -c -o $$@ $$<
$(OUT)/$(1)/libmain.so: $$(OBJS_$(1)) $(call rtobjs,$(1)) $(call stubs,$(1))
	$(ACC) $(call acflags,$(1)) $(ALDFLAGS) -o $$@ $$(OBJS_$(1)) $(call rtobjs,$(1)) $(call libs,$(1))
$(OUT)/$(1)/obj:
	mkdir -p $$@
endef
$(foreach a,$(ABIS),$(eval $(call abi_rules,$(a))))

$(OUT)/AndroidManifest.bin: AndroidManifest.xml $(T)/axml $(ARSC) | $(OUT)
	$(T)/axml $(if $(ARSC),-r $(OUT)/res.ids) $< $@

$(OUT)/classes.dex: $(T)/mkdex Makefile | $(OUT)
	$< $@ $(CLASSES)

# icon: 432 px is 108dp at xxxhdpi, the largest density; Android scales it down
$(OUT)/mkicon: icon.c $(TOP)/tools/mkicon.c $(ICONOBJS) $(TOP)/tools/png.h $(TOP)/runtime/capk.h | $(OUT)
	$(HOSTCC) $(ICONFLAGS) $(if $(MONO),-DICON_MONO) -o $@ $(filter %.c %.o,$^) -lm
ifeq ($(ICON),icon.c)
$(OUT)/res/mipmap-xxxhdpi/icon_fg.png: $(OUT)/mkicon
	mkdir -p $(@D)
	$< 432 $@ $(if $(MONO),$(@D)/icon_mono.png) > $(OUT)/icon_bg.txt
$(OUT)/res/mipmap-xxxhdpi/icon_mono.png: $(OUT)/res/mipmap-xxxhdpi/icon_fg.png ;
else
$(OUT)/res/mipmap-xxxhdpi/icon_fg.png: icon.png
	mkdir -p $(@D)
	cp $< $@
	echo '#$(ICON_BG)' > $(OUT)/icon_bg.txt
$(OUT)/res/mipmap-xxxhdpi/icon_mono.png: icon_mono.png
	mkdir -p $(@D)
	cp $< $@
endif
$(OUT)/resources.arsc: $(OUT)/res/mipmap-xxxhdpi/icon_fg.png $(MONO:%=$(OUT)/res/mipmap-xxxhdpi/icon_mono.png) \
    $(T)/arsc
	$(T)/arsc -p $(PKG) -o $@ -i $(OUT)/res.ids \
	    mipmap/icon@anydpi-v26=res/mipmap-anydpi-v26/icon.xml \
	    mipmap/icon_fg@xxxhdpi=res/mipmap-xxxhdpi/icon_fg.png \
	    $(if $(MONO),mipmap/icon_mono@xxxhdpi=res/mipmap-xxxhdpi/icon_mono.png) \
	    color/icon_bg=$$(cat $(OUT)/icon_bg.txt) $(foreach r,$(WIDGET_RES),$r=res/$r.xml)
ICON_XML := $(TOP)/mk/$(if $(MONO),icon_mono.xml,icon.xml)
$(OUT)/res/mipmap-anydpi-v26/icon.xml: $(ICON_XML) $(OUT)/resources.arsc $(T)/axml
	mkdir -p $(@D)
	$(T)/axml -r $(OUT)/res.ids $< $@
$(OUT)/res/xml/widget_info.xml: $(WIDGET_XML)
$(OUT)/res/layout/widget.xml: $(TOP)/mk/widget_layout.xml
$(OUT)/res/layout/widget_tap.xml: $(TOP)/mk/widget_tap_layout.xml
$(WIDGET_RES:%=$(OUT)/res/%.xml): $(OUT)/resources.arsc $(T)/axml
	mkdir -p $(@D)
	$(T)/axml -r $(OUT)/res.ids $(filter %.xml,$^) $@

$(OUT)/$(APP).unsigned.apk: $(OUT)/AndroidManifest.bin $(ABIS:%=$(OUT)/%/libmain.so) $(T)/apkzip \
    $(OUT)/assets.list $(ASSETS) $(ARSC) $(RES:%=$(OUT)/%) $(DEX)
	$(T)/apkzip -o $@ AndroidManifest.xml=$(OUT)/AndroidManifest.bin \
	    $(foreach a,$(ABIS),lib/$(a)/libmain.so=$(OUT)/$(a)/libmain.so) \
	    classes.dex=$(DEX) \
	    $(if $(ARSC),resources.arsc=$(ARSC)) $(foreach f,$(RES),$f=$(OUT)/$f) \
	    $(foreach f,$(ASSETS),$f=$f)

$(OUT)/$(APP).apk: $(OUT)/$(APP).unsigned.apk $(T)/apksign $(KEY) $(CERT)
	rm -f $@
	$(T)/apksign -k $(KEY) -c $(CERT) -o $@ $<

# each rule makes only its own file: they run in parallel, and two must not write the same one
$(addprefix $(T)/,axml arsc apkzip apksign stubgen mkdex): $(T)/%:
	$(MAKE) -C $(TOP) $@
$(KEY):
	$(MAKE) -C $(TOP) keys
$(CERT): | $(KEY)

$(OUT):
	mkdir -p $@
# written above, when make starts; here again for `make clean apk`
$(OUT)/assets.list: | $(OUT)
	echo '$(ASSETS)' > $@

install: $(OUT)/$(APP).apk
	$(ADB) install -r $<
# as the launcher starts it: started any other way, the launcher's icon would later open a
# second activity on top of this one, without its saved state
run:
	$(ADB) shell am start -a android.intent.action.MAIN -c android.intent.category.LAUNCHER \
	    -n $(PKG)/android.app.NativeActivity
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
