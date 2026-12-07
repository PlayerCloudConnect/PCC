# PCC - Player Cloud Connect : PS5 payload build
# Modeled on the ps5-payload-dev SDK sample Makefile.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

# Overridable so the native app can be linked alongside the payload
# without either overwriting the other's binary.
ELF ?= pcc.elf

# Distribution identity (also in sce_sys/param.json). TITLEID: 4 upper + 5 digits.
# PPSA99777, self-reserved: homebrew title IDs are first come, first served,
# and this one is unclaimed both in the catalogue and on any console here.
# KEEP00001 was made up before the store rules were known and matched nothing.
# Overridable, so the native app can be built and installed under a spare id
# without replacing the tile that works. The native build is not proven on
# this console until it is, and losing a working PCC to prove it is a bad
# trade: make TITLEID=PPSA99779
TITLEID ?= PPSA99777
# Read from src/main.c, which is the one place the version is written.
# It used to be a literal here and had drifted four minor versions behind.
VERSION := $(shell sed -n 's/^#define PCC_VERSION "\(.*\)"/\1/p' src/main.c)

# Homebrew tree where we installed SDL2 (from scripts/build-libs.sh).
HB := $(PS5_PAYLOAD_SDK)/target/user/homebrew

# --- Phase 3: chiaki streaming engine (libchiaki.a built by scripts/build-chiaki.sh) ---
CHIAKI_ROOT := $(HOME)/pcc-chiaki
CHIAKI_BUILD := $(CHIAKI_ROOT)/build/chiaki
# Engine + its bundled statics (order-independent: wrapped in a link group below).
CHIAKI_ARCHIVES := \
    $(CHIAKI_BUILD)/lib/libchiaki.a \
    $(CHIAKI_BUILD)/third-party/nanopb/libprotobuf-nanopb.a \
    $(CHIAKI_BUILD)/third-party/libjerasure.a \
    $(CHIAKI_BUILD)/third-party/libgf_complete.a \
    $(CHIAKI_BUILD)/_deps/miniupnpc-build/libminiupnpc.a
# chiaki public headers (source tree) + the build-generated chiaki/config.h.
CHIAKI_INC := -I$(CHIAKI_ROOT)/chiaki-ngc/lib/include -I$(CHIAKI_BUILD)/lib/include
# Transitive deps (curl/openssl/opus/json-c + nghttp2/zlib/zstd/...) via pkg-config.
CHIAKI_DEP_LIBS := $(shell $(PS5_PAYLOAD_SDK)/bin/prospero-pkg-config --static --libs libcurl openssl opus json-c libevent_core libevent_extra libevent_pthreads)

# --- Phase 4: FFmpeg software video decode (libavcodec) ---
# chiaki ships src/ffmpegdecoder.c (built OFF in the lib); we compile that one
# file into PCC and link ffmpeg. --static --libs pulls the transitive codec deps
# (x264/lzma/iconv/z). The decoder turns chiaki's encoded samples into AVFrames.
FFDEC_SRC := $(CHIAKI_ROOT)/chiaki-ngc/lib/src/ffmpegdecoder.c
FFMPEG_LIBS := $(shell $(PS5_PAYLOAD_SDK)/bin/prospero-pkg-config --static --libs libavcodec libswscale libavutil)

# --- Steam Remote Play (ihslib, built by scripts/build-steam.sh) ---
# The cnapolit fork; upstream discards Steam's current replies (docs/steam.md).
# Four archives: the library, its POSIX socket + SDL thread backend, its
# generated protobuf, and the SDL HID provider that carries the pad. Its
# protobuf runtime and crypto are protobuf-c and mbedcrypto, both installed
# into the sysroot by that script.
IHS_ROOT := $(HOME)/pcc-steam
IHS_SRC := $(IHS_ROOT)/ihslib
IHS_BUILD := $(IHS_ROOT)/build/ihslib
IHS_ARCHIVES := \
    $(IHS_BUILD)/libihslib.a \
    $(IHS_BUILD)/src/platforms/libihs-platforms.a \
    $(IHS_BUILD)/src/protobuf/libihs-protobuf.a \
    $(IHS_BUILD)/src/hid/sdl/libihslib-hid-sdl.a
# The HID provider's public header plus the SDL version header its build
# generates.
IHS_INC := -I$(IHS_SRC)/include -I$(IHS_SRC)/src/hid/sdl/include \
           -I$(IHS_BUILD)/src/hid/sdl/gen_include
IHS_DEP_LIBS := -lprotobuf-c -lmbedcrypto

CFLAGS := -Wall -Werror -g -Ithird_party/qrcodegen -Ithird_party/stb -DPCC_DIR=\"/data/homebrew/$(TITLEID)\"
# -Wno-unknown-pragmas: ihslib's own public hid.h carries a CLion "#pragma ide"
# that clang does not know, and -Werror would reject it. Everything else stays
# strict.
CFLAGS += -Wno-unknown-pragmas
# Header dependencies. Without these a header change recompiles nothing, and
# the build quietly keeps stale objects: editing PCC_DIR in pcc_xbox.h left
# the old /data/homebrew/PCC paths in pcc_xbox.o and shipped a binary that
# still looked for a folder that no longer exists. -MMD writes a .d per object
# naming every header it read; -MP adds phony targets so a DELETED header does
# not break the build with "no rule to make target".
# Set by scripts/build-native.sh to -DPCC_NATIVE_APP=1. The payload must
# never see it: see the exit path in src/main.c.
CFLAGS += $(PCC_EXTRA_CFLAGS)

CFLAGS += -MMD -MP
CFLAGS += -I$(HB)/include -I$(HB)/include/SDL2 -D_REENTRANT -D_THREAD_SAFE
CFLAGS += $(CHIAKI_INC) -DPCC_ENABLE_CHIAKI
CFLAGS += $(IHS_INC)

# SDL2_ttf + freetype (text) -> SDL2 core -> libm (openlibm) -> Sce system libs,
# plus the chiaki engine + its deps. The whole static set is wrapped in a single
# --start-group/--end-group so inter-archive symbol ordering can't break the link
# (chiaki <-> curl <-> ssl <-> crypto have cross-references).
# Which libkernel to link, and it differs by how PCC is launched.
#
# prospero-clang defaults to -lkernel_web: the BROWSER flavour, because
# payloads are injected into web process contexts. That is right for the
# websrv route and wrong for a home-screen app, which is not a web process
# - the first native build asked for libkernel_web.sprx, died before main()
# and showed CE-107750-0 with not one of PCC own notifications.
#
# Default stays the payload, which is the route that works today:
#   make                        -> libkernel_web.sprx, for websrv
#   make PS5_KERNEL=-lkernel    -> libkernel.sprx, for the native app
# The wrapper drops its own default as soon as one is named here.
PS5_KERNEL ?= -lkernel_web

# Which linker script, and it is the difference between a payload and an app.
# prospero-lld forces the SDK's four-segment payload script unless it sees a
# bare -T; toolchain/native.x is empty, so passing it hands the layout back to
# ld.lld, which emits the fourteen segments every native app on this console
# has - PT_SCE_PROCPARAM among them. See toolchain/native.x.
#
#   make                                     -> payload, for websrv
#   make ELF=pcc-native.elf PS5_KERNEL=-lkernel PS5_LDSCRIPT=toolchain/native.x
#                                            -> the home-screen app
PS5_LDSCRIPT ?=
ifneq ($(PS5_LDSCRIPT),)
PS5_LDFLAGS := -Wl,-T,$(PS5_LDSCRIPT)
endif
LIBS := -L$(HB)/lib \
        -Wl,--start-group \
        $(CHIAKI_ARCHIVES) $(CHIAKI_DEP_LIBS) $(FFMPEG_LIBS) \
        $(IHS_ARCHIVES) $(IHS_DEP_LIBS) \
        $(HB)/lib/libSDL2_ttf.a $(HB)/lib/libfreetype.a $(HB)/lib/libSDL2.a \
        -lm \
        -lSceSystemService -lSceUserService -lScePad -lSceAudioOut \
        -lSceVideoOut -lSceKeyboard -lSceImeDialog -lSceRandom $(PS5_KERNEL) \
        -Wl,--end-group

# websrv homebrew package layout: /data/homebrew/PCC/{eboot.elf,sce_sys/icon0.png}
DIST := dist/PCC

# Overridable so the native app build can keep its objects apart from the
# payload's. They are NOT interchangeable any more: the native build defines
# PCC_NATIVE_APP, and that changes how PCC exits.
BUILD ?= build
SRCS := $(wildcard src/*.c)
OBJS := $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS))

# The xCloud backend is C++, because libdatachannel is. It is the only C++ in
# PCC, and it is kept behind a C header so nothing else has to be. The link
# therefore goes through the C++ driver, which pulls in libc++.
CXXSRCS := $(wildcard src/*.cpp)
CXXOBJS := $(patsubst src/%.cpp,$(BUILD)/%.opp,$(CXXSRCS))

# WebRTC, as built by scripts/build-xcloud.sh and patched for this console by
# scripts/patch-libjuice.py and scripts/patch-libdatachannel.py. Without those
# patches ICE cannot connect and the SCTP receive path faults; see
# docs/xcloud.md.
RTC_BUILD := $(HOME)/pcc-xcloud/build/libdatachannel
RTC_SRC   := $(HOME)/pcc-xcloud/libdatachannel
RTC_ARCHIVES := $(RTC_BUILD)/libdatachannel-static.a \
                $(RTC_BUILD)/deps/usrsctp/usrsctplib/libusrsctp.a \
                $(RTC_BUILD)/deps/libjuice/libjuice-static.a \
                $(RTC_BUILD)/deps/libsrtp/libsrtp2.a
RTC_INC := -I$(RTC_SRC)/include
FFDEC_OBJ := $(BUILD)/ffmpegdecoder.o

# nayuki's QR encoder (MIT), vendored whole: one C file, no allocation of its
# own, no build system. PCC draws the sign-in URL as a QR so a phone's camera
# does the typing. Third-party, so -Werror comes off; its own warnings stay.
QR_SRC := third_party/qrcodegen/qrcodegen.c
QR_OBJ := $(BUILD)/qrcodegen.o

all: $(ELF)

# PCC sources: our strict flags (-Wall -Werror).
$(BUILD)/%.o: src/%.c $(BUILD)/.buildstamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

# .opp rather than .o so the two rules cannot collide on a name.
$(BUILD)/%.opp: src/%.cpp $(BUILD)/.buildstamp | $(BUILD)
	$(CXX) $(CFLAGS) -std=c++17 $(RTC_INC) -c -o $@ $<

# chiaki's ffmpegdecoder.c: third-party, so drop -Werror (keep warnings visible).
$(FFDEC_OBJ): $(FFDEC_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -Wno-error -c -o $@ $<

$(QR_OBJ): $(QR_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -Wno-error -c -o $@ $<

$(BUILD):
	mkdir -p $(BUILD)

# Anything that reaches the objects through the command line has to
# invalidate them, and that is more than TITLEID now: PCC_EXTRA_CFLAGS carries
# -DPCC_NATIVE_APP and the diagnostic switches, and -DPCC_DIR is built from
# TITLEID. Both go in one stamp.
#
# This started as TITLEID alone and the omission bit immediately: a build
# meant to turn SDL's HID provider back on reused objects compiled with it
# off, the log said so, and a console launch was spent on the wrong binary.
# The stamp lives inside $(BUILD) so the payload and native object trees each
# track their own flags instead of invalidating one another.
$(BUILD)/.buildstamp: FORCE | $(BUILD)
	@printf '%s|%s' '$(TITLEID)' '$(PCC_EXTRA_CFLAGS)' | cmp -s - $@ 	    || printf '%s|%s' '$(TITLEID)' '$(PCC_EXTRA_CFLAGS)' > $@

FORCE:

.PHONY: FORCE

# Linked with the C++ driver: pcc_xcloud.cpp needs libc++, and the WebRTC
# archives go inside the same group as everything else so cross-archive
# references resolve whatever the order.
$(ELF): $(OBJS) $(CXXOBJS) $(FFDEC_OBJ) $(QR_OBJ) $(RTC_ARCHIVES)
	$(CXX) $(CFLAGS) -o $@ $(OBJS) $(CXXOBJS) $(FFDEC_OBJ) $(QR_OBJ) \
	    -Wl,--start-group $(RTC_ARCHIVES) -Wl,--end-group $(PS5_LDFLAGS) $(LIBS)

# A distributable archive: the PCC folder at the top, so extracting it into
# /data/homebrew puts everything where websrv looks. websrv documents no
# package format and no manifest, and the Prospero/Padrino store formats are
# undocumented, so none is invented here. See scripts/release.py.
release: package
	python3 scripts/release.py

# Everything compiled from PCC's own sources, with no link step.
#
# scripts/build-native.sh links these itself rather than going through the
# SDK's compiler driver. A native title needs a different CRT, a different
# linker script and different symbol visibility from a payload, and the
# driver supplies the payload's - that is the whole difference between the
# two builds, so the objects are shared and only the link differs.
.PHONY: objs
objs: $(OBJS) $(CXXOBJS) $(FFDEC_OBJ) $(QR_OBJ)

# Ask this Makefile what a variable holds, so a script does not have to keep
# its own copy of the library lists and drift from them:
#
#     make print-LIBS
#
# Everything about which archives PCC links stays defined in one place.
print-%:
	@echo '$($*)'

clean:
	rm -f $(ELF)
	rm -rf dist $(BUILD)

# The generated .d files, pulled in if they exist. Wildcard rather than a
# computed list so a half-built tree cannot stop make from running.
-include $(wildcard $(BUILD)/*.d)

# Assemble the websrv homebrew folder (this is what graphical PCC launches from).
# We keep the ELF named pcc.elf; homebrew.js points websrv at it (no eboot.elf).
package: $(ELF)
	mkdir -p $(DIST)/sce_sys
	cp $(ELF) $(DIST)/$(ELF)
	cp homebrew/homebrew.js $(DIST)/homebrew.js
	cp sce_sys/icon0.png $(DIST)/sce_sys/icon0.png
	cp sce_sys/param.json $(DIST)/sce_sys/param.json
	cp assets/font.ttf $(DIST)/font.ttf
# Trust anchors for every HTTPS call PCC makes - the PS Plus cloud
# catalogue and provisioning, and the Xbox sign-in chain. A console has no
# certificate store of its own, and the curl in the sysroot was built
# expecting one at a path that does not exist there, so verification fails
# outright without this.
	cp assets/ca-bundle.crt $(DIST)/ca-bundle.crt
# The licence travels with the binary. PCC is AGPL-3.0 because
# libchiaki is, and a binary handed to someone without its terms and
# without a pointer to the source is not a distribution they can do
# anything with - or one that complies.
# The home screen's room and its rail icons. Without them PCC falls back
# to the plain menu rather than drawing a blank screen, but they are
# part of the app and belong in the package.
	cp assets/home-bg.jpg $(DIST)/home-bg.jpg
# The game library's room is optional: without it the library opens over
# the arcade, so a missing file is not a broken install.
	-cp assets/games-bg.jpg $(DIST)/games-bg.jpg 2>/dev/null || true
# The launch intro, as a numbered JPEG sequence: PCC links libavcodec for
# the stream decoders but not libavformat, so there is nothing in the
# binary that could open a video file. Optional, like the second room.
	-mkdir -p $(DIST)/intro && cp assets/intro/*.jpg $(DIST)/intro/ 2>/dev/null || true
	mkdir -p $(DIST)/icons
	cp assets/icons/*.png $(DIST)/icons/
	cp LICENSE $(DIST)/LICENSE
	cp THIRD-PARTY.md $(DIST)/THIRD-PARTY.md
	@echo "packaged -> $(DIST)/ (copy to PS5 /data/homebrew/PCC/)"

# Distributable zip for manual install / a homebrew-store release asset. Contains
# the PCC/ folder; the user extracts it into /data/homebrew/ (websrv then shows
# the tile). sha256 is printed for the store catalog record.
BUNDLE := dist/PCC-$(VERSION).zip
bundle: package
	python3 scripts/bundle.py $(DIST) $(BUNDLE)
	@echo "bundle  -> $(BUNDLE)"

# Non-graphical quick test: inject into elfldr host (SceRedisServer). Good for
# payloads that only log / notify. Graphical (VideoOut) payloads must instead be
# launched via websrv (see 'package') or they fail with EAGAIN on direct memory.
test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $^
