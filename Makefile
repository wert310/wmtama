TARGET = wmtama

PREFIX ?= /usr/local

CFLAGS ?= -O2
CFLAGS += -Wall -std=gnu99
LDLIBS += -lX11 -lXext

LIB_SRCS = lib/tamalib.c lib/cpu.c lib/hw.c
SRCS = wmtama.c state.c $(LIB_SRCS)
OBJECTS = $(SRCS:.c=.o)

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

wmtama.o: icons.h state.h
$(OBJECTS): hal_types.h lib/tamalib.h lib/cpu.h lib/hw.h lib/hal.h

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/$(TARGET)

clean:
	rm -f $(TARGET) $(OBJECTS)

.PHONY: all install clean
