
DEPS := lib/tinyradix.h lib/tinycli.h lib/tinymap.h lib/fatrack.h lib/pstrack.h lib/pm.h
DEPS += db.c

OBJS := lib/tinyradix.o lib/tinycli.o lib/tinymap.o lib/fatrack.o lib/pstrack.o lib/pm.o
OBJS += main.o

OUT ?= fam

CC ?= cc
CFLAGS += -std=c99
LIBS += -lsqlite3

all: $(OUT)

%.o: %.c $(DEPS) GNUmakefile
	$(CC) $(CFLAGS) -c -o $@ $<

$(OUT): $(OBJS) GNUmakefile
	$(CC) -o $@ $(OBJS) $(LDFLAGS) $(LIBS)

clean:
	@rm -f $(OBJS) $(OUT)

.PHONY: all clean

