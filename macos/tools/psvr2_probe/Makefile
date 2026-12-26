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
USB := probe_usb.c $(RECORD)
TESTS := test_decode test_record test_usb

all: $(B)/psvr2_probe

$(B):
	mkdir -p $@

$(B)/test_decode: tests/test_decode.c $(DECODE) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(DRIVER) $(filter %.c,$^) -o $@
$(B)/test_decode_san: tests/test_decode.c $(DECODE) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(DRIVER) $(filter %.c,$^) -o $@
$(B)/psvr2_probe: probe_main.c $(USB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(USB_CFLAGS) $(filter %.c,$^) $(USB_LIBS) -o $@
$(B)/psvr2_probe_san: probe_main.c $(USB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(USB_CFLAGS) $(filter %.c,$^) $(USB_LIBS) -o $@

# Linked with the stand-in for libusb, not with libusb.
$(B)/test_usb: tests/test_usb.c tests/fake_libusb.c $(USB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(DRIVER) $(USB_CFLAGS) $(filter %.c,$^) -o $@
$(B)/test_usb_san: tests/test_usb.c tests/fake_libusb.c $(USB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(DRIVER) $(USB_CFLAGS) $(filter %.c,$^) -o $@

# The whole program with the stand-in: for Ctrl-C and broken pipes.
$(B)/psvr2_probe_fake: probe_main.c tests/fake_libusb.c $(USB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(DRIVER) $(USB_CFLAGS) $(filter %.c,$^) -o $@

$(B)/test_record: tests/test_record.c $(RECORD) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(DRIVER) $(filter %.c,$^) -o $@
$(B)/test_record_san: tests/test_record.c $(RECORD) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(SAN) $(DRIVER) $(filter %.c,$^) -o $@

test: $(TESTS:%=$(B)/%) $(TESTS:%=$(B)/%_san) $(B)/psvr2_probe $(B)/psvr2_probe_san $(B)/psvr2_probe_fake
	@set -e; for t in $(TESTS); do \
		echo "== $$t"; $(B)/$$t "$$(mktemp -d $(B)/run.XXXXXX)"; \
		echo "== $$t, address and undefined-behaviour sanitizers"; $(B)/$${t}_san "$$(mktemp -d $(B)/run.XXXXXX)"; \
	done
	@set -e; for p in psvr2_probe psvr2_probe_san; do \
		echo "== command line, $$p"; \
		sh tests/test_cli.sh $(B)/$$p $(B)/psvr2_probe_fake "$$(mktemp -d $(B)/run.XXXXXX)"; \
	done
	@echo "ALL TESTS PASSED (no headset was used)"

clean:
	rm -rf $(B)

.PHONY: all test clean
