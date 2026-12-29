CC=gcc
CFLAGS=-O2 -std=c99 -g -Wall -W -MMD -MP $(shell pkg-config --cflags glib-2.0)
LDLIBS=$(shell pkg-config --libs glib-2.0)
BINDIR=/usr/local/bin/
BUILDDIR=build

# hash backend (see dduphash.h): first available package wins: xxhash > evp > glib
ifneq ($(shell pkg-config --exists libxxhash && echo y),)
CFLAGS += -DUSE_HASH_XXHASH $(shell pkg-config --cflags libxxhash)
LDLIBS += $(shell pkg-config --libs libxxhash)
else ifneq ($(shell pkg-config --exists libssl && echo y),)
CFLAGS += -DUSE_HASH_EVP $(shell pkg-config --cflags libssl)
LDLIBS += $(shell pkg-config --libs libssl) -lcrypto
else
CFLAGS += -DUSE_HASH_GLIB
endif

SRCS=main.c format.c
OBJS=$(addprefix $(BUILDDIR)/,$(SRCS:.c=.o))
DEPS=$(OBJS:.o=.d)

ddup: $(BUILDDIR)/ddup

$(BUILDDIR):
	mkdir -p $@

vpath %.c .
$(BUILDDIR)/%.o: %.c | $(BUILDDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILDDIR)/ddup: $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

check: ddup
	sh test.sh $(BUILDDIR)/ddup

clean:
	rm -rf $(BUILDDIR)

install: ddup
	cp $(BUILDDIR)/ddup $(BINDIR)
	cp rmlinked $(BINDIR)
	cp recrmdir $(BINDIR)

-include $(DEPS)
