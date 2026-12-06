# pccinstall - runs once on the console to register PCC's native tile.
# Modeled on tools/pccput/Makefile. Injected with elfldr, not websrv: it
# draws nothing, so it needs no display memory.

PS5_HOST ?= ps5
PS5_PORT ?= 9021
TITLEID  ?= PPSA99777

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := pccinstall.elf

CFLAGS := -Wall -Werror -g -DTITLE_ID=\"$(TITLEID)\"
# Exactly the sample's list, in the sample's order. SceIpmi was left out
# of the first version and the payload then died before main() - no
# output at all through elfldr, which does relay stdout (pccput proves
# it). SceAppInstUtil talks to the installer service over IPMI, so
# without it the dynamic link fails at load and nothing runs.
LDADD  := -lSceIpmi -lSceAppInstUtil -lSceUserService -lSceSystemService

all: $(ELF)

$(ELF): main.c
	$(CC) $(CFLAGS) -o $@ $< $(LDADD)

clean:
	rm -f $(ELF)

deploy: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean deploy
