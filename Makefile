CC ?= gcc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib/omarchy-splash

DEPS := libdrm freetype2 libinput xkbcommon libudev
CFLAGS ?= -O2 -Wall -Wextra -std=gnu11
override CFLAGS += -D_GNU_SOURCE $(shell $(PKG_CONFIG) --cflags $(DEPS))
LDLIBS := $(shell $(PKG_CONFIG) --libs $(DEPS)) -lm

SRCS := main.c render.c drm.c input.c keyboard.c
HDRS := splash.h
TARGET := omarchy-splashd
TEST_TARGET := test_keyboard
TEST_SRCS := test_keyboard.c keyboard.c render.c

.PHONY: all clean install test

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $(SRCS) $(LDFLAGS) $(LDLIBS)

$(TEST_TARGET): $(TEST_SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $(TEST_SRCS) $(LDFLAGS) $(LDLIBS)

test: $(TEST_TARGET)
	./$(TEST_TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) "$(DESTDIR)$(LIBDIR)/$(TARGET)"

clean:
	rm -f $(TARGET) $(TEST_TARGET)
