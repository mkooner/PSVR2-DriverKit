# PS VR2 USB probe for macOS. `make` builds build/psvr2_probe, `make test` runs every test (no headset needed).
CC = clang
PKGCONF ?= $(firstword $(wildcard /opt/homebrew/bin/pkgconf) pkgconf)
ROOT := ../../..
B := build

CFLAGS = -arch arm64 -std=c11 -O2 -g -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
USB_CFLAGS = $(patsubst -I%,-isystem %,$(shell $(PKGCONF) --cflags libusb-1.0))
USB_LIBS = $(shell $(PKGCONF) --libs libusb-1.0)
# The tests write their packets through the driver's own header.
DRIVER = -isystem $(ROOT)/monado/src/xrt/include -isystem $(ROOT)/monado/src/xrt/drivers/psvr2

HDR := $(wildcard *.h tests/*.h)
DECODE := probe_decode.c
RECORD := probe_record.c $(DECODE)
TESTS := test_decode test_record

all: $(B)/psvr2_probe

$(B):
	mkdir -p $@

$(B)/test_decode: tests/test_decode.c $(DECODE) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(DRIVER) $(filter %.c,$^) -o $@
$(B)/test_decode_san: tests/test_decode.c $(DECODE) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(DRIVER) $(filter %.c,$^) -o $@
$(B)/test_record: tests/test_record.c $(RECORD) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(DRIVER) $(filter %.c,$^) -o $@
$(B)/test_record_san: tests/test_record.c $(RECORD) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(DRIVER) $(filter %.c,$^) -o $@

test: $(TESTS:%=$(B)/%) $(TESTS:%=$(B)/%_san)
	@set -e; for t in $(TESTS); do \
		rm -rf $(B)/tmp; mkdir $(B)/tmp; \
		echo "== $$t"; $(B)/$$t $(B)/tmp; \
		echo "== $$t, address and undefined-behaviour sanitizers"; $(B)/$${t}_san $(B)/tmp; \
	done
	@echo "ALL TESTS PASSED (no headset was used)"

clean:
	rm -rf $(B)

.PHONY: all test clean
