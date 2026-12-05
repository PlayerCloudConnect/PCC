# xcloudprobe - console-side check that a WebRTC stack (libdatachannel) runs on
# the PS5 and can gather ICE candidates.
#
# Run scripts/setup-xcloud.sh and scripts/build-xcloud.sh first. Send it with
# elfldr and read the output on the socat stream.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := xcloudprobe.elf

RTC_ROOT  := $(HOME)/pcc-xcloud
RTC_SRC   := $(RTC_ROOT)/libdatachannel
RTC_BUILD := $(RTC_ROOT)/build/libdatachannel

# Every archive the probes link. Listed as prerequisites, not just on the link
# line: a patched libjuice that is not relinked into the probe produces a run
# that looks like a measurement and is not one.
RTC_ARCHIVES := $(RTC_BUILD)/libdatachannel-static.a \
                $(RTC_BUILD)/deps/usrsctp/usrsctplib/libusrsctp.a \
                $(RTC_BUILD)/deps/libjuice/libjuice-static.a \
                $(RTC_BUILD)/deps/libsrtp/libsrtp2.a
SDK_HB    := $(PS5_PAYLOAD_SDK)/target/user/homebrew

# The sign-in chain lives with PCC now, not here: one implementation, used by
# PCC's sign-in screen and by both probes.
PCC_SRC   := ../../src

CXXFLAGS := -Wall -Werror -g -std=c++17 \
            -I$(RTC_SRC)/include \
            -I$(SDK_HB)/include

# libdatachannel plus the three it bundles: usrsctp carries the data channels,
# libjuice does ICE, libsrtp the media. Crypto is the OpenSSL already in the
# sysroot. Wrapped in a group so cross-archive references resolve.
LDLIBS := -Wl,--start-group \
          $(RTC_BUILD)/libdatachannel-static.a \
          $(RTC_BUILD)/deps/usrsctp/usrsctplib/libusrsctp.a \
          $(RTC_BUILD)/deps/libjuice/libjuice-static.a \
          $(RTC_BUILD)/deps/libsrtp/libsrtp2.a \
          -lssl -lcrypto -pthread -lm \
          -lSceSystemService -lSceUserService -lSceNet -lSceNetCtl \
          -Wl,--end-group

HTTPS_ELF := httpsprobe.elf
AUTH_ELF  := authprobe.elf
SESS_ELF  := sessionprobe.elf
SCTP_ELF  := sctpprobe.elf
CAT_ELF   := catalogprobe.elf

# The auth chain's own dependencies: libcurl and the TLS stack, with the
# transitive set pulled from pkg-config exactly as PCC's own Makefile does.
CURL_LIBS := $(shell $(PS5_PAYLOAD_SDK)/bin/prospero-pkg-config --static --libs libcurl openssl)

all: $(ELF) $(HTTPS_ELF) $(AUTH_ELF) $(SESS_ELF) $(SCTP_ELF) $(CAT_ELF)

$(ELF): main.cpp $(RTC_ARCHIVES)
	$(CXX) $(CXXFLAGS) -o $@ $^ -L$(SDK_HB)/lib $(LDLIBS)

# Plain C and no WebRTC: this one only asks whether the console can resolve a
# name and verify a certificate.
$(HTTPS_ELF): https.c
	$(CC) -Wall -Werror -g -I$(SDK_HB)/include -o $@ $^ \
	    -L$(SDK_HB)/lib -Wl,--start-group $(CURL_LIBS) \
	    -lSceSystemService -lSceUserService -lSceNet -lSceNetCtl \
	    -Wl,--end-group

# The sign-in chain: curl for the four services, json-c for their bodies.
$(AUTH_ELF): auth.c $(PCC_SRC)/pcc_xbox.c $(PCC_SRC)/pcc_xbox.h
	$(CC) -Wall -Werror -g -I$(SDK_HB)/include -I$(PCC_SRC) -o $@ \
	    auth.c $(PCC_SRC)/pcc_xbox.c \
	    -L$(SDK_HB)/lib -Wl,--start-group $(CURL_LIBS) -ljson-c \
	    -lSceSystemService -lSceUserService -lSceNet -lSceNetCtl \
	    -lSceRandom -Wl,--end-group

# The session probe needs both halves: the auth chain's HTTP and JSON, and the
# whole WebRTC stack. C++ because libdatachannel is, with the one C file
# compiled separately and linked in.
build/pcc_xbox.o: $(PCC_SRC)/pcc_xbox.c $(PCC_SRC)/pcc_xbox.h
	mkdir -p build
	$(CC) -Wall -Werror -g -I$(SDK_HB)/include -c -o $@ $(PCC_SRC)/pcc_xbox.c

$(SESS_ELF): session.cpp build/pcc_xbox.o $(PCC_SRC)/pcc_xbox.h $(RTC_ARCHIVES)
	$(CXX) $(CXXFLAGS) -I$(PCC_SRC) -o $@ session.cpp build/pcc_xbox.o \
	    -L$(SDK_HB)/lib -Wl,--start-group $(CURL_LIBS) -ljson-c \
	    $(RTC_BUILD)/libdatachannel-static.a \
	    $(RTC_BUILD)/deps/usrsctp/usrsctplib/libusrsctp.a \
	    $(RTC_BUILD)/deps/libjuice/libjuice-static.a \
	    $(RTC_BUILD)/deps/libsrtp/libsrtp2.a \
	    -lssl -lcrypto -pthread -lm \
	    -lSceSystemService -lSceUserService -lSceNet -lSceNetCtl \
	    -lSceRandom -Wl,--end-group

# usrsctp on its own. Over WebRTC it uses AF_CONN and never touches a socket,
# so this needs no network, no sign-in and no cloud session: it isolates the
# crash the session probe hits as SCTP starts, and runs in seconds.
$(SCTP_ELF): sctp.cpp $(RTC_ARCHIVES)
	$(CXX) -Wall -Werror -g -std=c++17 \
	    -I$(RTC_SRC)/deps/usrsctp/usrsctplib \
	    -I$(SDK_HB)/include -o $@ sctp.cpp \
	    $(RTC_BUILD)/deps/usrsctp/usrsctplib/libusrsctp.a \
	    -pthread -lm -lSceSystemService -lSceUserService -lSceNet -lSceNetCtl

# The store catalogue: names and box art for the account's titles. No WebRTC,
# no cloud session, so it runs in seconds - which is what PCC's game grid needs
# to be built against.
$(CAT_ELF): catalog.c $(PCC_SRC)/pcc_xbox.c $(PCC_SRC)/pcc_xbox.h
	$(CC) -Wall -Werror -g -I$(SDK_HB)/include -I$(PCC_SRC) -o $@ \
	    catalog.c $(PCC_SRC)/pcc_xbox.c \
	    -L$(SDK_HB)/lib -Wl,--start-group $(CURL_LIBS) -ljson-c \
	    -lSceSystemService -lSceUserService -lSceNet -lSceNetCtl \
	    -lSceRandom -Wl,--end-group

clean:
	rm -f $(ELF) $(HTTPS_ELF) $(AUTH_ELF) $(SESS_ELF) $(SCTP_ELF) $(CAT_ELF)
	rm -rf build

run: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)
