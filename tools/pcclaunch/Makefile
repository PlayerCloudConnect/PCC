# pcclaunch - the native half of PCC's home-screen tile.
#
# Produces a fake-signed eboot.bin and the folder the PS5 expects around it.
# See eboot.c for why a tile cannot point at pcc.elf directly.
#
# The layout is copied from a store app that works on this console
# (PPSA99350): the body lives in /data/homebrew/<TITLEID>/ and /user/app/
# holds only the tile plus a mount.lnk naming that folder. That keeps the
# 43 MB payload off /system_ex, which is where the SDK sample puts things.

TITLEID ?= PPSA99777

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF2SELF := ./make_fself.py
OUT      := $(TITLEID)

# Freestanding: no libc, own _start, raw syscalls. eboot.x is the SDK's.
CFLAGS := -Wall -Werror -g

# Straight from $(PS5_PAYLOAD_SDK)/samples/install_app - these are what make
# the binary acceptable to the loader, and they are not ours to invent.
PS4_SDK_VERSION ?= 0x07590001
AUTHID   := 0x3800000000000022
AUTHINFO := 00 00 00 00 00 00 00 00 00 00 00 00 00 1C 00 40 00 FF 00 00 00 00             00 80 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 80             00 40 00 40 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00 08 00 40             FF FF 00 00 00 F0 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00             00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00             00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00             00 00 00 00

.INTERMEDIATE: eboot.elf eboot.o

all: $(OUT)/eboot.bin $(OUT)/sce_sys/param.json $(OUT)/sce_sys/icon0.png

eboot.o: eboot.c
	$(CC) -c $(CFLAGS) -o $@ $<

eboot.elf: eboot.o
	$(LD) --static -T eboot.x -o $@ $^

$(OUT)/eboot.bin: eboot.elf
	mkdir -p $(OUT)
	$(ELF2SELF) --ptype fake --paid $(AUTHID) 		    --auth-info "$(AUTHINFO)" 		    --app-version $(PS4_SDK_VERSION) 		    --fw-version $(PS4_SDK_VERSION) $< $@

# Generated, not committed as a literal, so the version cannot drift from
# PCC_VERSION the way the Makefile's own VERSION once did.
$(OUT)/sce_sys/param.json: mkparam.py ../../src/main.c
	python3 mkparam.py $(TITLEID) $@

$(OUT)/sce_sys/icon0.png: ../../assets/icon0.png
	mkdir -p $(OUT)/sce_sys
	cp $< $@

clean:
	rm -rf *.o *.elf $(OUT)

.PHONY: all clean
