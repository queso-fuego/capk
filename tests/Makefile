# capk tests: `make check` (top level) or `make -C tests`. No phone needed.
#
#   kat       known-answer tests for the SHA-256 / RSA code (checkapk -k)
#   gfx       runtime/gfx.c on the host under ASan + UBSan (needs clang)
#   app-NAME  for each apps/NAME: clean build, verify with checkapk, clean rebuild must be
#             byte-identical, and (if both are installed) the other toolchain builds a valid APK
#   tamper    corrupted copies of hello.apk must each be rejected, for the right reason
#
# An app's directory name must equal its APP (apps/NAME/build/NAME.apk).
TOP   := $(abspath ..)
B     := $(TOP)/tests/build
HOSTCC ?= cc
APPS  := $(notdir $(patsubst %/Makefile,%,$(wildcard $(TOP)/apps/*/Makefile)))
CHECK := $(B)/checkapk
HAVE_CLANG := $(shell command -v clang)
HAVE_GCC   := $(shell command -v gcc)

check: kat gfx $(APPS:%=app-%) tamper
	@echo "all tests passed"

$(B):
	mkdir -p $@

$(CHECK): checkapk.c $(TOP)/tools/sha256.c $(TOP)/tools/rsa.c | $(B)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -o $@ $(filter %.c,$^)

kat: $(CHECK)
	@$(CHECK) -k

ifneq ($(HAVE_CLANG),)
# clang, not gcc: the NDK headers pulled in by capk.h use clang nullability qualifiers
$(B)/gfx_test: gfx_test.c $(TOP)/runtime/gfx.c $(TOP)/runtime/capk.h | $(B)
	clang -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -I$(TOP)/runtime -idirafter $(TOP)/sysroot/usr/include \
	    -o $@ $(filter %.c,$^)
gfx: $(B)/gfx_test
	@$<
else
gfx:
	@echo "skip gfx: clang not installed"
endif

# the toolchain app.mk picks by default, and the other one if it is installed too
DEFAULT_TC := $(if $(HAVE_CLANG),clang,gcc)
OTHER_TC   := $(if $(and $(HAVE_CLANG),$(HAVE_GCC)),gcc)

app-%: $(CHECK) | $(B)
	@$(MAKE) -s -C $(TOP)/apps/$* clean
	@$(MAKE) -s -C $(TOP)/apps/$* >$(B)/$*.log 2>&1 || { cat $(B)/$*.log; exit 1; }
	@$(CHECK) -q $(TOP)/apps/$*/build/$*.apk
	@cp $(TOP)/apps/$*/build/$*.apk $(B)/$*.first.apk
	@$(MAKE) -s -C $(TOP)/apps/$* clean
	@$(MAKE) -s -C $(TOP)/apps/$* >$(B)/$*.log 2>&1
	@cmp $(TOP)/apps/$*/build/$*.apk $(B)/$*.first.apk && echo "ok   $*: rebuild is byte-identical ($(DEFAULT_TC))"
ifneq ($(OTHER_TC),)
	@rm -rf $(B)/$*-$(OTHER_TC)
	@$(MAKE) -s -C $(TOP)/apps/$* TOOLCHAIN=$(OTHER_TC) OUT=$(B)/$*-$(OTHER_TC) >$(B)/$*.log 2>&1 \
	    || { cat $(B)/$*.log; exit 1; }
	@$(CHECK) -q $(B)/$*-$(OTHER_TC)/$*.apk
endif

tamper: app-hello
	@$(CHECK) -t $(TOP)/apps/hello/build/hello.apk
	@! $(CHECK) -q $(TOP)/apps/hello/build/hello.unsigned.apk >$(B)/unsigned.log \
	    && grep -q "BAD v2-sig" $(B)/unsigned.log && echo "ok   unsigned apk rejected"

clean:
	rm -rf $(B)

.PHONY: check kat gfx tamper clean
