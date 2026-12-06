# pccstage - runs once on the console to register PCC's native tile.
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

ELF := pccstage.elf

CFLAGS := -Wall -Werror -g -DTITLE_ID=\"$(TITLEID)\"
LDADD  :=

all: $(ELF)

$(ELF): main.c .titleid
	$(CC) $(CFLAGS) -o $@ $< $(LDADD)

clean:
	rm -f $(ELF) .titleid

deploy: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean deploy

# The title id is a COMPILE-TIME value (-DTITLE_ID / -DPCC_PAYLOAD_PATH), so a
# changed TITLEID has to invalidate the objects. Without this, `make
# TITLEID=other` relinks nothing and the binary silently installs the title it
# was last built for - which is how a probe install wrote PCC's own tile.
.titleid: FORCE
	@printf '%s' '$(TITLEID)' | cmp -s - $@ || printf '%s' '$(TITLEID)' > $@

FORCE:

.PHONY: FORCE
