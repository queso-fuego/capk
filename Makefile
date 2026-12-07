# capk - build Android APKs with plain C tools
CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11 -D_GNU_SOURCE
BIN     := bin

TOOLS := $(BIN)/axml $(BIN)/apkzip $(BIN)/apksign $(BIN)/stubgen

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

$(BIN):
	mkdir -p $@

keys: keys/debug.key keys/debug.crt
keys/debug.key keys/debug.crt:
	scripts/mkkey.sh keys

check: tools
	$(MAKE) -C tests

clean:
	rm -rf $(BIN)

.PHONY: all tools keys check clean
