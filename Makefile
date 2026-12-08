# capk - build Android APKs with plain C tools
CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11 -D_GNU_SOURCE
BIN     := bin

TOOLS := $(BIN)/axml $(BIN)/apkzip $(BIN)/apksign $(BIN)/stubgen $(BIN)/mkkey

all: tools

tools: $(TOOLS)

$(BIN)/axml: tools/axml.c | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^
$(BIN)/apkzip: tools/apkzip.c | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^
$(BIN)/apksign: tools/apksign.c tools/sha256.c tools/rsa.c tools/sha256.h tools/rsa.h | $(BIN)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^)

$(BIN)/stubgen: tools/stubgen.c | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^
$(BIN)/mkkey: tools/mkkey.c tools/sha256.c tools/rsa.c tools/sha256.h tools/rsa.h | $(BIN)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^)

$(BIN):
	mkdir -p $@

# debug signing key + self-signed cert; made once, never overwritten (mkkey refuses)
keys: keys/debug.crt
keys/debug.crt: keys/debug.key
keys/debug.key: | $(BIN)/mkkey
	mkdir -p keys
	$(BIN)/mkkey keys

check: tools
	$(MAKE) -C tests

# one-time host setup for running apps under Waydroid (scripts/waydroid.sh)
waydroid-setup:
	scripts/waydroid-setup.sh

clean:
	rm -rf $(BIN)

.PHONY: all tools keys check waydroid-setup clean
