# libwc24.a: what WiiConnect24 is set up for, for libogc programs (wc24.h).
#
#   make -C sdk/wc24
#   app: -I<hbc-reborn>/sdk/wc24 ... -L<hbc-reborn>/sdk/wc24 -lwc24 -logc
#
# Or copy wc24.c and wc24.h into your project; they need only libogc.

ifeq ($(strip $(DEVKITPPC)),)
$(error "Set DEVKITPPC in your environment.")
endif

PREFIX = $(DEVKITPPC)/bin/powerpc-eabi-
CC = $(PREFIX)gcc
AR = $(PREFIX)ar

CFLAGS = -DGEKKO -mrvl -mcpu=750 -meabi -mhard-float -O2 -Wall -Wextra $(EXTRA_CFLAGS) \
	-I$(DEVKITPRO)/libogc/include

libwc24.a: build/wc24.o
	rm -f $@
	$(AR) rcs $@ $^

build/wc24.o: wc24.c wc24.h
	mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf build libwc24.a

.PHONY: clean
