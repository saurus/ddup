CC=gcc
CFLAGS=-std=c99 -g -Wall -W -MMD -MP $(shell pkg-config --cflags glib-2.0) $(shell pkg-config --libs libssl)
LDLIBS=-lssl -lcrypto $(shell pkg-config --libs glib-2.0) $(shell pkg-config --libs libssl)
BINDIR=/usr/local/bin/
BUILDDIR=build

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
