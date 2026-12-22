# capk tests: `make check` (top level) or `make -C tests`. No phone needed. They run side by
# side, as many as there are processors; -j1 runs them one by one.
#
#   kat       known-answer tests for the SHA-256 / RSA code (checkapk -k)
#   gfx       runtime/gfx.c on the host under ASan + UBSan
#   emoji     runtime/emoji.c under ASan + UBSan, on color fonts made here, whole and damaged; and where the
#             host has Noto Color Emoji, a page of it, left in tests/build/emoji/page.png
#   cff       runtime/cff.c under ASan + UBSan, on fonts made here, whole and damaged; a character drawn in
#             another font than the text's; where lines end in Chinese and Japanese
#   edit      runtime/edit.c on the host under ASan + UBSan: touches, keys and the menu
#   access    runtime/access.c under ASan + UBSan: what a screen reader finds of what was drawn
#   net       runtime/net.c on the host against a server on 127.0.0.1
#   share     apps/share's server on 127.0.0.1 under ASan + UBSan: the code, ranges, uploads,
#             many browsers at once, paths that try to leave the root, nonsense
#   decode    runtime/decode.c under ASan + UBSan, the phone's codec faked: what comes out, sample by sample
#   music     apps/music's tags, on whole and damaged files, its library, its spectrum, and its player
#             And its lists: finding, playlists, and what plays after a song picked there (music-app; its screens are left in
#             tests/build/music-app/*.png)
#             on a faked decoder and audio thread: ASan + UBSan, then TSan
#   video     runtime/video.c, the phone's codec, image reader and GPU faked: which picture is drawn when,
#             seeks, closing at any moment, stills; ASan + UBSan, then TSan
#   scan      runtime/qr.c's QR codes against another encoder's, and apps/scan reading them and
#             barcodes in pictures drawn here as a camera would take them: ASan + UBSan
#   term      apps/term's terminal: the text, colors and answers for what programs write, sizes that change,
#             noise; and all of the app with a real shell. Its screens are left in tests/build/term/*.png
#   compass   all of apps/compass with the sensors faked, ASan + UBSan: the phone held in every way on a
#             screen turned each way, the marks, the smooth shapes. Its screens are left in
#             tests/build/compass/*.png (without the DejaVu fonts: with the 5x7 font)
#   blue      apps/blue: what it makes of what devices send, noise; and all of the app with Bluetooth faked.
#             Its screens are left in tests/build/blue/*.png
#   notes     apps/notes: finding, with all of the app but its widget. Its screens are left in tests/build/notes/*.png
#   weather   apps/weather: JSON and forecasts, whole and damaged; and all of the app and its widget with the
#             network faked. Its screens are left in tests/build/weather/*.png
#   track     all of apps/track with the GPS faked, ASan + UBSan: walks of a known length with a GPS's
#             error, their files whole and damaged. Its screens are left in tests/build/track/*.png
#   noise     all of apps/noise under ASan + UBSan: its sounds' spectra and loudness, and the sleep timer
#             through whole nights on a faked clock. Its screens are left in tests/build/noise/*.png
#   maze      apps/maze without its GPU part, ASan + UBSan: all 99 levels got through by a careful player, the
#             marble shaken at random, its sounds, and the app with the sensor and the touches faked
#   files     runtime/files.c on the host under ASan + UBSan (assets faked from a directory)
#   epub      apps/read's zip, XHTML, EPUB and page layout under ASan + UBSan, on books made here
#             and on damaged copies of them (needs the DejaVu fonts, as read does)
#   read      all of apps/read on a screen in memory, Android faked: ASan + UBSan, then TSan.
#             Its screens are left in tests/build/read/*.png
#   platform  for both toolchains and each ABI they build: each platform/include header
#             compiles on its own (C99, -Wpedantic -Werror), its limits and types match the target
#             (platform_abi.c), and every function the headers declare links against the stubs;
#             EGL and GLES3 match Khronos's headers where the host has them (khronos.sh)
#   runtime   the compiled runtime that the apps share is byte-identical when compiled again
#   app-NAME  for each apps/NAME: clean build (every ABI), verify with checkapk, clean rebuild
#             must be byte-identical, and (if both are installed) the other toolchain builds a
#             valid APK for the ABIs it can
#   tamper    corrupted copies of hello.apk must each be rejected, for the right reason
#   keygen    a fresh key from bin/mkkey signs hello.apk, and checkapk verifies it
#
#   device-syms  (not part of check: needs adb and the phone) every symbol listed in
#                platform/lib/*.syms is exported by the phone's real library
#   device       (not part of check: needs adb and Waydroid, or an unlocked phone) installs
#                and uses each app: taps, swipes, typing, a restart after the process is
#                killed, a page fetched from a server here; checked with screenshots and logs.
#                An app whose button is missing, say, is left there, and the next one tested.
#                ONLY="pad fetch" runs just those. rotation turns every app, or with
#                apps named beside it only those: ONLY="fonts rotation"
#
# An app's directory name must equal its APP (apps/NAME/build/NAME.apk).
TOP   := $(abspath ..)
B     := $(TOP)/tests/build
HOSTCC ?= cc
ADB   ?= adb
APPS  := $(notdir $(patsubst %/Makefile,%,$(wildcard $(TOP)/apps/*/Makefile)))
CHECK := $(B)/checkapk
HAVE_CLANG := $(shell command -v clang)
HAVE_GCC   := $(shell command -v gcc)

check: kat gfx font emoji cff edit access files net share decode mp4 music video scan png tuner compass track noise recorder term blue weather notes maze epub read platform runtime $(APPS:%=app-%) tamper keygen
	@echo "all tests passed"

keygen: $(CHECK) | shared
	@rm -rf $(B)/key $(B)/keyed && mkdir -p $(B)/key
	@$(TOP)/bin/mkkey $(B)/key >/dev/null
	@$(MAKE) -s -C $(TOP)/apps/hello KEY=$(B)/key/debug.key CERT=$(B)/key/debug.crt OUT=$(B)/keyed \
	    >$(B)/keyed.log 2>&1 || { cat $(B)/keyed.log; exit 1; }
	@$(CHECK) -q $(B)/keyed/hello.apk >/dev/null || $(CHECK) $(B)/keyed/hello.apk
	@echo "ok   keygen: new mkkey key signs hello.apk, checkapk verifies it"

include $(TOP)/mk/toolchain.mk

# A test that runs on the host. The host's libc headers come first, capk's android/ ones after.
HOSTTEST := $(HOSTCC) -std=c99 -g -O1 -Wall -Wextra -Wpedantic -Werror -I$(TOP)/runtime \
            -idirafter $(PLATFORM)/include
ASAN     := -fsanitize=address,undefined -fno-sanitize-recover=all
FONT_C   := $(TOP)/runtime/font.c $(TOP)/runtime/cff.c $(TOP)/runtime/emoji.c picture.c     # which needs -lz -lm

# the toolchain app.mk picks by default, and the other one if it is installed too
DEFAULT_TC := $(if $(HAVE_CLANG),clang,gcc)
OTHER_TC   := $(if $(and $(HAVE_CLANG),$(HAVE_GCC)),gcc)

$(B):
	mkdir -p $@

# what the app builds share, for both toolchains
shared:
	@$(MAKE) -s -C $(TOP) shared
ifneq ($(OTHER_TC),)
	@$(MAKE) -s -C $(TOP) shared TOOLCHAIN=$(OTHER_TC)
endif

# the apps' own rebuilds (app-NAME) do not compile it again
runtime: | shared
	@rm -rf $(B)/obj
	@$(MAKE) -s -C $(TOP) objs OBJROOT=$(B)/obj
	@cd $(B)/obj && for f in */*.o; do cmp $$f $(OBJROOT)/$$f || exit 1; done
	@echo "ok   runtime: compiling it again is byte-identical ($(DEFAULT_TC))"

$(CHECK): checkapk.c $(TOP)/tools/sha256.c $(TOP)/tools/rsa.c | $(B)
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -Wpedantic -Werror -o $@ $(filter %.c,$^)

kat: $(CHECK)
	@$(CHECK) -k

$(B)/gfx_test: gfx_test.c check.h $(TOP)/runtime/gfx.c $(TOP)/runtime/ui.c $(TOP)/runtime/capk.h | $(B)
	$(HOSTTEST) $(ASAN) -o $@ $(filter %.c,$^)
gfx: $(B)/gfx_test
	@$<

$(B)/font_test: font_test.c check.h $(FONT_C) $(TOP)/runtime/gfx.c $(TOP)/runtime/capk.h | $(B)
	$(HOSTTEST) $(ASAN) -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -o $@ $(filter %.c,$^) -lz -lm
font: $(B)/font_test
	@$<

$(B)/emoji_test: emoji_test.c check.h $(FONT_C) $(TOP)/runtime/font.h $(TOP)/runtime/gfx.c $(TOP)/runtime/capk.h $(TOP)/tools/png.c | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -I$(TOP)/tools -o $@ $(filter-out %/emoji.c,$(filter %.c,$^)) -lz -lm
emoji: $(B)/emoji_test
	@rm -rf $(B)/emoji && mkdir -p $(B)/emoji && $< $(B)/emoji
	@$(if $(wildcard $(EMOJI)),$< $(B)/emoji $(EMOJI) >/dev/null,echo "skip a page of emoji: no $(EMOJI)")
EMOJI ?= /usr/share/fonts/noto/NotoColorEmoji.ttf

$(B)/cff_test: cff_test.c check.h $(FONT_C) $(TOP)/runtime/font.h $(TOP)/runtime/gfx.c $(TOP)/runtime/capk.h $(TOP)/tools/png.c | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -I$(TOP)/tools -o $@ $(filter %.c,$^) -lz -lm
cff: $(B)/cff_test
	@rm -rf $(B)/cff && mkdir -p $(B)/cff && $< $(B)/cff $(wildcard $(CJK))
CJK ?= /usr/share/fonts/noto/NotoSansCJK-Regular.ttc

$(B)/edit_test: edit_test.c check.h $(addprefix $(TOP)/runtime/,edit.c ui.c gfx.c capk.h) $(FONT_C) | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $(filter %.c,$^) -lz -lm
edit: $(B)/edit_test
	@$<

$(B)/access_test: access_test.c check.h $(addprefix $(TOP)/runtime/,access.c ui.c gfx.c capk.h) | $(B)
	$(HOSTTEST) $(ASAN) -o $@ $(filter-out %/access.c,$(filter %.c,$^))
access: $(B)/access_test
	@$<

# ---- apps/read. Fonts: serif, then sans (plain, bold, italic, both), then monospace
FONTS ?= /usr/share/fonts/dejavu
DEJAVU := DejaVuSerif DejaVuSerif-Bold DejaVuSerif-Italic DejaVuSerif-BoldItalic DejaVuSans DejaVuSans-Bold \
          DejaVuSans-Oblique DejaVuSans-BoldOblique DejaVuSansMono
FACES := $(DEJAVU:%=$(FONTS)/%.ttf)
HAVE_FACES := $(filter $(words $(FACES)),$(words $(wildcard $(FACES))))
READ  := $(TOP)/apps/read
READTEST := $(HOSTTEST) -D_GNU_SOURCE -I$(READ)
READ_DEPS  := books.h $(wildcard $(READ)/*.[ch]) $(wildcard $(TOP)/runtime/*.[ch]) $(TOP)/tools/png.c $(TOP)/tools/png.h
EPUB_SRCS  := $(addprefix $(READ)/,layout.c epub.c html.c zip.c) $(addprefix $(TOP)/runtime/,gfx.c) $(FONT_C) $(TOP)/tools/png.c
READ_SRCS  := $(filter-out picture.c,$(EPUB_SRCS)) $(addprefix $(READ)/,library.c pdfview.c paragraphs.c epubview.c) $(addprefix $(TOP)/runtime/,pdf.c access.c ui.c edit.c loop.c walk.c)

$(B)/epub_test: epub_test.c check.h $(READ_DEPS) | $(B)
	$(READTEST) $(ASAN) -o $@ $< $(EPUB_SRCS) -lz -lm -lpthread
$(B)/read_test: read_test.c check.h $(READ_DEPS) | $(B)
	$(READTEST) -DSTORAGE='"$(B)/read/storage"' $(ASAN) \
	    -o $@ $< $(READ_SRCS) -lz -lm -lpthread
$(B)/read_threads: read_test.c check.h $(READ_DEPS) | $(B)
	$(READTEST) -O2 -DSTORAGE='"$(B)/read-tsan/storage"' -fsanitize=thread -o $@ $< $(READ_SRCS) -lz -lm -lpthread
ifneq ($(HAVE_FACES),)
epub: $(B)/epub_test
	@mkdir -p $(B)/epub
	@$< $(B)/epub $(wordlist 1,4,$(FACES)) $(lastword $(FACES))
read: read-asan read-tsan
read-asan: $(B)/read_test
	@rm -rf $(B)/read && mkdir -p $(B)/read && $< $(B)/read $(FACES)
read-tsan: $(B)/read_threads
	@rm -rf $(B)/read-tsan && mkdir -p $(B)/read-tsan && $< $(B)/read-tsan $(FACES)
else
epub read:
	@echo "skip $@: no DejaVu fonts in $(FONTS) (FONTS=DIR names another place)"
endif

$(B)/files_test: files_test.c check.h $(TOP)/runtime/files.c $(TOP)/runtime/capk.h | $(B)
	$(HOSTTEST) $(ASAN) -D_POSIX_C_SOURCE=200809L -o $@ $(filter %.c,$^)
files: $(B)/files_test
	@rm -rf $(B)/files && mkdir -p $(B)/files
	@$< $(B)/files

$(B)/net_test: net_test.c check.h $(TOP)/runtime/net.c $(TOP)/runtime/loop.c $(TOP)/runtime/capk.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $(filter %.c,$^) -lpthread
net: $(B)/net_test
	@$<

$(B)/share_test: share_test.c check.h $(wildcard $(TOP)/apps/share/server.[ch]) | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -I$(TOP)/apps/share -o $@ $(filter %.c,$^) -lpthread
share: $(B)/share_test
	@rm -rf $(B)/share && mkdir -p $(B)/share && $< $(B)/share

$(B)/decode_test: decode_test.c check.h $(addprefix $(TOP)/runtime/,decode.c codec.c capk.h) | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -D_LARGEFILE64_SOURCE -o $@ $(filter %.c,$^) -lm
decode: $(B)/decode_test
	@$<

# the sound of the M4A files, decoded, is that of the streams, and a player finds its way in them
$(B)/mp4_test: mp4_test.c check.h $(TOP)/runtime/mp4.c $(TOP)/runtime/capk.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $(filter %.c,$^)
mp4: $(B)/mp4_test
	@rm -rf $(B)/mp4 && mkdir -p $(B)/mp4 && $< $(B)/mp4
	@if command -v ffmpeg >/dev/null; then sh ./mp4_test.sh $(B)/mp4; else echo "skip mp4: no ffmpeg"; fi

MUSIC := $(TOP)/apps/music
MUSIC_SRCS := $(addprefix $(MUSIC)/,tags.c library.c player.c spectrum.c) $(addprefix $(TOP)/runtime/,walk.c gfx.c)
MUSIC_DEPS := music_test.c check.h $(wildcard $(MUSIC)/*.[ch]) $(MUSIC_SRCS) $(TOP)/runtime/capk.h
$(B)/music_test: $(MUSIC_DEPS) | $(B)
	$(HOSTTEST) -D_GNU_SOURCE -I$(MUSIC) -DHURRY=8 -DSTORAGE='"$(B)/music/storage"' $(ASAN) -o $@ $< $(MUSIC_SRCS) -lm -lpthread
$(B)/music_threads: $(MUSIC_DEPS) | $(B)
	$(HOSTTEST) -O2 -D_GNU_SOURCE -I$(MUSIC) -DHURRY=8 -DSTORAGE='"$(B)/music-tsan/storage"' -fsanitize=thread -o $@ $< $(MUSIC_SRCS) -lm -lpthread
MUSIC_APP_C := $(MUSIC)/controls.c $(MUSIC)/playlists.c $(MUSIC)/spectrum.c $(addprefix $(TOP)/runtime/,edit.c gfx.c ui.c scroll.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/music_app_test: music_app_test.c check.h phone.h $(wildcard $(MUSIC)/*.[ch]) $(MUSIC_APP_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -I$(MUSIC) -o $@ $< $(MUSIC_APP_C) -lz -lm
music-app: $(B)/music_app_test
	@rm -rf $(B)/music-app && mkdir -p $(B)/music-app
	@$< $(B)/music-app $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf
music: music-asan music-tsan music-app
music-asan: $(B)/music_test
	@rm -rf $(B)/music && mkdir -p $(B)/music && $< $(B)/music
music-tsan: $(B)/music_threads
	@rm -rf $(B)/music-tsan && mkdir -p $(B)/music-tsan && $< $(B)/music-tsan

VIDEO_DEPS := video_test.c check.h $(addprefix $(TOP)/runtime/,video.c codec.c capk.h)
$(B)/video_test: $(VIDEO_DEPS) | $(B)
	$(HOSTTEST) -D_GNU_SOURCE -D_LARGEFILE64_SOURCE $(ASAN) -o $@ $(filter %.c,$^) -lm -lpthread
$(B)/video_threads: $(VIDEO_DEPS) | $(B)
	$(HOSTTEST) -O2 -D_GNU_SOURCE -D_LARGEFILE64_SOURCE -fsanitize=thread -o $@ $(filter %.c,$^) -lm -lpthread
video: $(B)/video_test $(B)/video_threads
	@$(B)/video_test
	@$(B)/video_threads

$(B)/scan_test: scan_test.c check.h $(wildcard $(TOP)/apps/scan/*.[ch]) $(addprefix $(TOP)/runtime/,qr.c gfx.c capk.h) \
                $(TOP)/tools/png.c $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -O2 -D_GNU_SOURCE -I$(TOP)/apps/scan -I$(TOP)/tools -o $@ $< \
	    $(addprefix $(TOP)/apps/scan/,find.c qrread.c bars.c) $(TOP)/runtime/qr.c $(TOP)/runtime/gfx.c $(TOP)/tools/png.c -lm
scan: $(B)/scan_test
	@rm -rf $(B)/scan && mkdir -p $(B)/scan && $< $(B)/scan

$(B)/png_test: png_test.c $(TOP)/tools/png.c $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -I$(TOP)/tools -o $@ $(filter %.c,$^)
png: $(B)/png_test
	@$< $(B)/png_test.png

# the tuner's pitch finding: its main.c, with the runtime's drawing, fed synthetic sound
$(B)/tuner_test: tuner_test.c check.h $(TOP)/apps/tuner/main.c $(TOP)/runtime/gfx.c $(TOP)/runtime/ui.c \
                 $(TOP)/runtime/capk.h | $(B)
	$(HOSTTEST) $(ASAN) -D_DEFAULT_SOURCE -o $@ tuner_test.c $(TOP)/runtime/gfx.c $(TOP)/runtime/ui.c -lm
tuner: $(B)/tuner_test
	@$<

# the compass: its main.c with the sensors faked, and its screens in build/compass/*.png
COMPASS := $(TOP)/apps/compass
$(B)/compass_test: compass_test.c check.h phone.h $(wildcard $(COMPASS)/*.[ch]) $(addprefix $(TOP)/runtime/,gfx.c ui.c capk.h) $(FONT_C) \
                   $(TOP)/tools/png.c $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $< $(addprefix $(COMPASS)/,sense.c shapes.c) \
	    $(addprefix $(TOP)/runtime/,gfx.c ui.c) $(FONT_C) $(TOP)/tools/png.c -lz -lm
compass: $(B)/compass_test
	@rm -rf $(B)/compass && mkdir -p $(B)/compass
	@$< $(B)/compass $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# the track recorder: its main.c with the GPS faked, and its screens in build/track/*.png
TRACK := $(TOP)/apps/track
TRACK_C := $(TRACK)/track.c $(COMPASS)/shapes.c $(addprefix $(TOP)/runtime/,gfx.c ui.c scroll.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/track_test: track_test.c check.h phone.h $(wildcard $(TRACK)/*.[ch]) $(TRACK_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $< $(TRACK_C) -lz -lm
track: $(B)/track_test
	@rm -rf $(B)/track && mkdir -p $(B)/track
	@$< $(B)/track $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# the recorder: its main.c, its threads and the M4A files, with the encoder faked, and its screens in build/recorder/*.png
RECORDER := $(TOP)/apps/recorder
RECORDER_C := $(RECORDER)/sound.c $(MUSIC)/controls.c $(addprefix $(TOP)/runtime/,mp4.c gfx.c ui.c scroll.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/recorder_test: recorder_test.c check.h phone.h $(wildcard $(RECORDER)/*.[ch]) $(RECORDER_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -D_LARGEFILE64_SOURCE -I$(TOP)/runtime -o $@ $< $(RECORDER_C) -lz -lm -lpthread
$(B)/recorder_tsan: $(B)/recorder_test
	$(HOSTTEST) -D_GNU_SOURCE -D_LARGEFILE64_SOURCE -I$(TOP)/runtime -fsanitize=thread -o $@ recorder_test.c $(RECORDER_C) -lz -lm -lpthread
recorder: $(B)/recorder_test $(B)/recorder_tsan
	@rm -rf $(B)/recorder $(B)/recorder-tsan && mkdir -p $(B)/recorder $(B)/recorder-tsan
	@$< $(B)/recorder $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf
	@$(B)/recorder_tsan $(B)/recorder-tsan $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# the noise machine: its sounds measured, its main.c through whole nights, and its screens in build/noise/*.png
NOISE := $(TOP)/apps/noise
NOISE_C := $(NOISE)/sounds.c $(TOP)/apps/music/controls.c $(addprefix $(TOP)/runtime/,gfx.c ui.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/noise_test: noise_test.c check.h phone.h $(wildcard $(NOISE)/*.[ch]) $(NOISE_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -O2 -D_GNU_SOURCE -o $@ $< $(NOISE_C) -lz -lm
noise: $(B)/noise_test
	@rm -rf $(B)/noise && mkdir -p $(B)/noise
	@$< $(B)/noise $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# the Bluetooth app: what it makes of advertisements and values, whole and damaged, and its main.c with
# Bluetooth faked, and its screens in build/blue/*.png
BLUE   := $(TOP)/apps/blue
BLUE_C := $(BLUE)/ble.c $(BLUE)/names.c $(addprefix $(TOP)/runtime/,gfx.c ui.c scroll.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/blue_test: blue_test.c check.h phone.h $(wildcard $(BLUE)/*.[ch]) $(BLUE_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $< $(BLUE_C) -lz -lm
blue: $(B)/blue_test
	@rm -rf $(B)/blue && mkdir -p $(B)/blue
	@$< $(B)/blue $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# apps/notes with the files, the keyboard and the clipboard faked, and its screens in build/notes/*.png
NOTES_C := $(addprefix $(TOP)/runtime/,edit.c gfx.c ui.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/notes_test: notes_test.c check.h phone.h $(TOP)/apps/notes/main.c $(NOTES_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $< $(NOTES_C) -lz -lm
notes: $(B)/notes_test
	@rm -rf $(B)/notes && mkdir -p $(B)/notes
	@$< $(B)/notes $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# the weather: its forecasts, whole and damaged, and its main.c with the network, the place and the clock
# faked, and its screens in build/weather/*.png
WEATHER   := $(TOP)/apps/weather
WEATHER_C := $(addprefix $(WEATHER)/,forecast.c json.c sky.c) $(COMPASS)/shapes.c \
             $(addprefix $(TOP)/runtime/,gfx.c ui.c scroll.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/weather_test: weather_test.c check.h phone.h $(wildcard $(WEATHER)/*.[ch]) $(WEATHER_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE -o $@ $< $(WEATHER_C) -lz -lm
weather: $(B)/weather_test
	@rm -rf $(B)/weather && mkdir -p $(B)/weather
	@$< $(B)/weather $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# the terminal: what it makes of bytes, whole and damaged, and its main.c with a real shell, and its screens in build/term/*.png
TERMINAL := $(TOP)/apps/term
TERMINAL_C := $(TERMINAL)/vt.c $(TERMINAL)/shell.c $(TERMINAL)/glyphs.c $(addprefix $(TOP)/runtime/,gfx.c ui.c scroll.c edit.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/term_test: term_test.c check.h phone.h $(wildcard $(TERMINAL)/*.[ch]) $(TERMINAL_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -D_GNU_SOURCE '-DSHELL="/bin/sh"' -o $@ $< $(TERMINAL_C) -lz -lm -lpthread
term: $(B)/term_test
	@rm -rf $(B)/term && mkdir -p $(B)/term
	@$< $(B)/term $(FONTS)/DejaVuSansMono.ttf $(FONTS)/DejaVuSansMono-Bold.ttf

# the marble maze: its levels, marble and sounds, its main.c, and what that lays over the scene in build/maze/*.png
MAZE := $(TOP)/apps/maze
MAZE_C := $(MAZE)/world.c $(MAZE)/sounds.c $(addprefix $(TOP)/runtime/,gfx.c ui.c) $(FONT_C) $(TOP)/tools/png.c
$(B)/maze_test: maze_test.c check.h phone.h $(wildcard $(MAZE)/*.[ch]) $(MAZE_C) $(TOP)/runtime/capk.h $(TOP)/tools/png.h | $(B)
	$(HOSTTEST) $(ASAN) -O2 -D_GNU_SOURCE -o $@ $< $(MAZE_C) -lz -lm
maze: $(B)/maze_test
	@rm -rf $(B)/maze && mkdir -p $(B)/maze
	@$< $(B)/maze $(FONTS)/DejaVuSans.ttf $(FONTS)/DejaVuSans-Bold.ttf

# ---- platform headers + stubs
HEADERS := $(sort $(patsubst $(PLATFORM)/include/%,%,$(wildcard $(PLATFORM)/include/*.h \
            $(PLATFORM)/include/*/*.h)))
P := $(B)/platform-$(TOOLCHAIN)-$(ABI)
# the target flags, but with platform/include as a plain -I directory: -isystem would hide
# the headers' own warnings, and these checks are about the headers
HDRFLAGS = $(subst -isystem $(PLATFORM)/include,-I$(PLATFORM)/include,$(ACFLAGS))

platform: platform-tc khronos
ifneq ($(OTHER_TC),)
	@$(MAKE) -s --no-print-directory platform-tc TOOLCHAIN=$(OTHER_TC)
endif

# EGL/egl.h and GLES3/gl3.h against Khronos's headers, where the host has them (mesa-dev has
# EGL and KHR; KHRONOS_INC="/usr/include /path/to/OpenGL-Registry/api" adds GLES3)
KHRONOS_INC ?= /usr/include
khronos:
	@./khronos.sh $(B)/khronos $(PLATFORM)/include "$(KHRONOS_INC)" $(ACC) \
	    $(filter-out -std=c99 -Wpedantic,$(HDRFLAGS))

platform-tc: | shared
	@for a in $(ABIS); do $(MAKE) -s --no-print-directory platform-abi ABI=$$a || exit 1; done

platform-abi: $(STUBS)
	@mkdir -p $(P)
	@for h in $(HEADERS); do \
	    printf '#include <%s>\nint capk_probe;\n' $$h > $(P)/one.c; \
	    $(ACC) $(HDRFLAGS) -Werror -c -o $(P)/one.o $(P)/one.c || { echo "FAIL $$h"; exit 1; }; \
	done
	@echo "ok   platform: $(words $(HEADERS)) headers compile standalone ($(TOOLCHAIN) $(ABI), C99 -Wpedantic -Werror)"
	@$(ACC) $(HDRFLAGS) -Werror -c -o $(P)/abi.o platform_abi.c
	@echo "ok   platform: limits and types match the target ($(TOOLCHAIN) $(ABI))"
ifneq ($(HAVE_GCC),)
# gcc -aux-info lists every function prototype the headers declare; take their addresses
# and link against the stubs with --no-undefined: a declaration with no stub symbol fails
	@for h in $(HEADERS); do printf '#include <%s>\n' $$h; done > $(P)/all.c
	@gcc -fsyntax-only -nostdinc -isystem $(PLATFORM)/include -isystem $$(gcc -print-file-name=include) \
	    -aux-info $(P)/aux.txt $(P)/all.c
	@grep -F '$(PLATFORM)/include' $(P)/aux.txt \
	    | sed -E 's/^[^(]*[ *]([A-Za-z_][A-Za-z_0-9]*) \(.*/\1/' | sort -u > $(P)/funcs.txt
	@{ cat $(P)/all.c; echo 'void (*capk_refs[])(void) = {'; sed 's/.*/    (void (*)(void))\&&,/' $(P)/funcs.txt; \
	   echo '};'; echo 'void *capk_data_refs[] = { &stdin, &stdout, &stderr };'; } > $(P)/refs.c
	@$(ACC) $(ACFLAGS) $(ALDFLAGS) -Wl,--no-gc-sections -Wl,--no-as-needed -o $(P)/refs.so \
	    $(P)/refs.c $(call libs,$(ABI))
	@echo "ok   platform: all $$(wc -l < $(P)/funcs.txt) declared functions link against the stubs ($(TOOLCHAIN) $(ABI))"
endif

# ---- needs the phone on adb
DEVLIBS := /apex/com.android.runtime/lib64/bionic/libc.so /apex/com.android.runtime/lib64/bionic/libm.so \
           /apex/com.android.runtime/lib64/bionic/libdl.so /system/lib64/liblog.so /system/lib64/libandroid.so \
           /system/lib64/libaaudio.so /system/lib64/libjnigraphics.so /system/lib64/libz.so /system/lib64/libcamera2ndk.so \
           /system/lib64/libmediandk.so /system/lib64/libnativewindow.so /system/lib64/libEGL.so /system/lib64/libGLESv3.so
device-syms: $(CHECK)
	@mkdir -p $(B)/device
	@for p in $(DEVLIBS); do $(ADB) pull $$p $(B)/device/ >/dev/null || exit 1; done
	@for l in $(STUBLIBS); do $(CHECK) -l $(B)/device/$$l.so $(PLATFORM)/lib/$$l.syms || exit 1; done

$(B)/device_test: device_test.c check.h books.h | $(B)
	$(HOSTTEST) -D_GNU_SOURCE -o $@ $< -lpthread -lm
device: $(B)/device_test
	@$(MAKE) -s -C $(TOP) apps >/dev/null
	@ADB=$(ADB) $< $(TOP) $(ONLY)

# ---- apps
app-%: $(CHECK) | $(B) shared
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

.PHONY: music-app notes check shared runtime kat gfx font emoji cff edit access files net share decode music music-asan music-tsan video scan png tuner track noise term blue weather notes maze epub read read-asan read-tsan platform platform-tc platform-abi khronos device-syms device tamper keygen clean
