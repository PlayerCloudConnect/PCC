# steamprobe - console-side check that the Steam Remote Play stack (ihslib)
# runs on the PS5 and that Steam answers a discovery broadcast.
#
# Run scripts/setup-steam.sh and scripts/build-steam.sh first. Send it with
# elfldr and read the output on the socat stream.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := steamprobe.elf

IHS_ROOT  := $(HOME)/pcc-steam
IHS_SRC   := $(IHS_ROOT)/ihslib
IHS_BUILD := $(IHS_ROOT)/build/ihslib
SDK_HB    := $(PS5_PAYLOAD_SDK)/target/user/homebrew

# -Wno-unknown-pragmas: ihslib's hid.h carries a CLion "#pragma ide" that clang
# does not know, and -Werror would otherwise reject its own public header.
CFLAGS := -Wall -Werror -Wno-unknown-pragmas -g \
          -I$(IHS_SRC)/include \
          -I$(SDK_HB)/include \
          -I$(SDK_HB)/include/SDL2 -D_REENTRANT

# ihslib is split across three archives and pulls in protobuf-c, mbedtls and
# SDL2 (its thread backend). Wrapped in a group so cross-archive references
# resolve whatever order they come in.
LDLIBS := -Wl,--start-group \
          $(IHS_BUILD)/libihslib.a \
          $(IHS_BUILD)/src/platforms/libihs-platforms.a \
          $(IHS_BUILD)/src/protobuf/libihs-protobuf.a \
          -lprotobuf-c -lmbedcrypto \
          $(SDK_HB)/lib/libSDL2.a \
          -lm -lSceSystemService -lSceUserService -lScePad -lSceAudioOut \
          -lSceVideoOut -lSceKeyboard -lSceImeDialog \
          -Wl,--end-group

LISTEN_ELF := steamlisten.elf

all: $(ELF) $(LISTEN_ELF)

$(ELF): main.c
	$(CC) $(CFLAGS) -o $@ $^ -L$(SDK_HB)/lib $(LDLIBS)

# The passive listener needs none of ihslib: it is plain sockets, so that a
# negative result cannot be blamed on the library.
$(LISTEN_ELF): listen.c
	$(CC) -Wall -Werror -g -o $@ $^

clean:
	rm -f $(ELF) $(LISTEN_ELF)

run: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)
