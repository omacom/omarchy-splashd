CC ?= gcc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib/omarchy-splash

DEPS := libdrm freetype2 libinput xkbcommon libudev
CFLAGS ?= -O2 -Wall -Wextra -std=gnu11
override CFLAGS += -D_GNU_SOURCE $(shell $(PKG_CONFIG) --cflags $(DEPS))
LDLIBS := $(shell $(PKG_CONFIG) --libs $(DEPS)) -lm

SRCS := main.c render.c drm.c input.c rotate.c
HDRS := splash.h
TARGET := omarchy-splashd

.PHONY: all clean install test

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $(SRCS) $(LDFLAGS) $(LDLIBS)

test: tests/rotate_test
	./tests/rotate_test

tests/rotate_test: tests/rotate_test.c rotate.c splash.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -I. -o $@ tests/rotate_test.c rotate.c

install: $(TARGET)
	install -Dm755 $(TARGET) "$(DESTDIR)$(LIBDIR)/$(TARGET)"

clean:
	rm -f $(TARGET) tests/rotate_test
