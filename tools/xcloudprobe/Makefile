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
SDK_HB    := $(PS5_PAYLOAD_SDK)/target/user/homebrew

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

all: $(ELF)

$(ELF): main.cpp
	$(CXX) $(CXXFLAGS) -o $@ $^ -L$(SDK_HB)/lib $(LDLIBS)

clean:
	rm -f $(ELF)

run: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)
