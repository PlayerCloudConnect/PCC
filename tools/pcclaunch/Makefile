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
# The payload the tile launches, derived from TITLEID so the stub and the
# folder it asks websrv for can never disagree again.
CFLAGS += -DPCC_PAYLOAD_PATH=\"/data/homebrew/$(TITLEID)/pcc.elf\"

# Straight from $(PS5_PAYLOAD_SDK)/samples/install_app - these are what make
# the binary acceptable to the loader, and they are not ours to invent.
PS4_SDK_VERSION ?= 0x07590001
AUTHID   := 0x3800000000000022
AUTHINFO := 00 00 00 00 00 00 00 00 00 00 00 00 00 1C 00 40 00 FF 00 00 00 00             00 80 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 80             00 40 00 40 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00 08 00 40             FF FF 00 00 00 F0 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00             00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00             00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00             00 00 00 00

.INTERMEDIATE: eboot.elf eboot.o

all: $(OUT)/eboot.bin $(OUT)/sce_sys/icon0.png

eboot.o: eboot.c .titleid
	$(CC) -c $(CFLAGS) -o $@ $<

eboot.elf: eboot.o
	$(LD) --static -T eboot.x -o $@ $^
# FreeBSD OS ABI 9, ABI version 2. The loader reads e_ident first and
# rejected this stub on those two bytes alone. See the script.
	python3 ../../scripts/set-sce-abi.py $@

$(OUT)/eboot.bin: eboot.elf
	mkdir -p $(OUT)
	$(ELF2SELF) --ptype fake --paid $(AUTHID) 		    --auth-info "$(AUTHINFO)" 		    --app-version $(PS4_SDK_VERSION) 		    --fw-version $(PS4_SDK_VERSION) $< $@


$(OUT)/sce_sys/icon0.png: ../../assets/icon0.png
	mkdir -p $(OUT)/sce_sys
	cp $< $@

clean:
	rm -rf *.o *.elf .titleid $(OUT)

.PHONY: all clean

# The title id is a COMPILE-TIME value (-DTITLE_ID / -DPCC_PAYLOAD_PATH), so a
# changed TITLEID has to invalidate the objects. Without this, `make
# TITLEID=other` relinks nothing and the binary silently installs the title it
# was last built for - which is how a probe install wrote PCC's own tile.
.titleid: FORCE
	@printf '%s' '$(TITLEID)' | cmp -s - $@ || printf '%s' '$(TITLEID)' > $@

FORCE:

.PHONY: FORCE
