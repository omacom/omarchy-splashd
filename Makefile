CC ?= gcc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr
LIBDIR ?= $(PREFIX)/lib/omarchy-splash

DEPS := libdrm freetype2 libinput xkbcommon libudev
CFLAGS ?= -O2 -Wall -Wextra -std=gnu11
override CFLAGS += -D_GNU_SOURCE $(shell $(PKG_CONFIG) --cflags $(DEPS))
LDLIBS := $(shell $(PKG_CONFIG) --libs $(DEPS)) -lm

SRCS := main.c render.c drm.c input.c idle.c
HDRS := splash.h
TARGET := omarchy-splashd
TEST_BIN := test_idle

.PHONY: all clean install test

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $(SRCS) $(LDFLAGS) $(LDLIBS)

install: $(TARGET)
	install -Dm755 $(TARGET) "$(DESTDIR)$(LIBDIR)/$(TARGET)"

$(TEST_BIN): test_idle.c idle.c $(HDRS)
	$(CC) -O2 -Wall -Wextra -Werror -std=gnu11 -D_GNU_SOURCE -o $@ test_idle.c idle.c

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(TARGET) $(TEST_BIN)
