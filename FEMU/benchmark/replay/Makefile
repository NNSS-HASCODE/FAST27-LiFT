ROOT := ../..
FTL := $(ROOT)/hw/femu
CPPFLAGS += -DFEMU_FTL_USERSPACE -I$(ROOT) -I$(ROOT)/include $(shell pkg-config --cflags glib-2.0)
CFLAGS += -O2 -std=gnu11 -Wall -Wextra
LDLIBS += $(shell pkg-config --libs glib-2.0) -lm
CORE := $(addprefix $(FTL)/,tracker/tracker.c cdf/cdf.c classifier/classifier.c lib/lru_cache.c)
HEADERS := $(wildcard $(FTL)/*/*.h)

.PHONY: all clean
all: ftl-replay

ftl-replay: replay.c $(FTL)/bbssd/ftl.c $(CORE) $(HEADERS) Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ replay.c $(FTL)/bbssd/ftl.c $(CORE) $(LDLIBS)

clean:
	$(RM) ftl-replay
