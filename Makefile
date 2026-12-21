# capk - build Android APKs with plain C tools
CC      ?= cc
CFLAGS  ?= -O2 -std=c99 -Wall -Wextra -Wpedantic
TOP     := $(CURDIR)
BIN     := $(TOP)/bin
.DEFAULT_GOAL := all
include mk/toolchain.mk

TOOLS := $(BIN)/axml $(BIN)/arsc $(BIN)/apkzip $(BIN)/apksign $(BIN)/stubgen $(BIN)/mkkey $(BIN)/mkdex

all: tools

tools: $(TOOLS)

# each tool is tools/NAME.c; the two that sign also use the SHA-256 and RSA code
$(BIN)/%: tools/%.c tools/util.h | $(BIN)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^)
$(BIN)/apksign $(BIN)/mkkey: tools/sha256.c tools/rsa.c tools/sha256.h tools/rsa.h

$(BIN):
	mkdir -p $@

# debug signing key + self-signed cert; made once, never overwritten (mkkey refuses)
keys: keys/debug.crt
keys/debug.crt: keys/debug.key
keys/debug.key: | $(BIN)/mkkey
	mkdir -p keys
	$(BIN)/mkkey keys

# What the app builds share. It is made before any of them: each app makes what is missing, and
# two at once would write the same files.
shared: tools keys stubs objs
stubs: $(foreach a,$(ABIS),$(call stubs,$(a)))
objs: $(foreach a,$(ABIS),$(call rtobjs,$(a)) $(addprefix $(call objdir,$(a))/,wake.o play.o widget.o share.o record.o stay.o)) $(ICONOBJS)

# every app, side by side; `make apps/hello` builds one
APPS := $(patsubst %/Makefile,%,$(wildcard apps/*/Makefile))
apps: $(APPS)
$(APPS): | shared
	@$(MAKE) -s --no-print-directory -C $@ >/dev/null
	@echo "$@/build/$(@F).apk"

check: tools
	$(MAKE) -C tests

# one-time host setup for running apps under Waydroid (scripts/waydroid.sh)
waydroid-setup:
	scripts/waydroid-setup.sh

clean:
	rm -rf $(BIN)

.PHONY: all tools keys shared stubs objs apps $(APPS) check waydroid-setup clean
