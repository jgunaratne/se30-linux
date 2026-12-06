# System 8: the window server, the Finder and the programs that come with it.
#
#   make -C system8 O=DIR [CROSS=m68k-mackerel-linux-musl-] [SAN=1]
#
# Everything is built into O. Without CROSS the host's compiler is used,
# which is how the tests in test/ run the whole system on this machine,
# against a frame buffer that is only memory. SAN=1 builds that with the
# compiler's checks for memory and arithmetic mistakes switched on.
# scripts/build-system8.sh runs this for the Macintosh.

O      ?= ../build/system8/host
CROSS  ?=
CC     := $(CROSS)gcc
AR     := $(CROSS)ar
PYTHON ?= python3

CFLAGS := -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
	  -Wno-missing-field-initializers -Wno-format-truncation \
	  -ffunction-sections -fdata-sections -Iinclude -I../boot -I$(O)/gen
LDFLAGS := -Wl,--gc-sections
ifneq ($(CROSS),)
# One file per program, with nothing to find at run time.
# Native Classic execution maps guest RAM at address 0 on m68k.
CFLAGS += -fno-delete-null-pointer-checks
LDFLAGS += -static
else
CFLAGS += -g
endif
ifeq ($(SAN),1)
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

FONTS := $(sort $(wildcard fonts/*.sfont))
ICONS := $(sort $(wildcard icons/*.sicon))

LIB_SRC     := $(sort $(wildcard lib/*.c))
MACOS_SRC   := $(sort $(wildcard macos/*.c))
CLASSIC_SRC := $(sort $(wildcard classic/*.c))
SERVER_SRC  := $(sort $(wildcard server/*.c))
FINDER_SRC  := $(sort $(wildcard finder/*.c))
# Each directory under apps/ is one program, named by its "name" file.
APP_DIRS    := $(sort $(wildcard apps/*))
TOOL_SRC    := $(sort $(wildcard tools/*.c))

LIB_OBJ     := $(LIB_SRC:%.c=$(O)/%.o) $(O)/gen/assets.o
MACOS_OBJ   := $(MACOS_SRC:%.c=$(O)/%.o)
CLASSIC_OBJ := $(CLASSIC_SRC:%.c=$(O)/%.o)
SERVER_OBJ  := $(SERVER_SRC:%.c=$(O)/%.o)
FINDER_OBJ  := $(FINDER_SRC:%.c=$(O)/%.o)
TOOLS       := $(TOOL_SRC:tools/%.c=$(O)/bin/%)

PROGRAMS := $(O)/bin/WindowServer $(O)/bin/Finder $(O)/bin/ClassicRunner $(O)/libmacos.a
APPS :=

all: programs

# $(1): the directory, $(2): the program's name.
define app_rule
APPS += $(O)/bin/$(2)
$(O)/bin/$(2): $$(patsubst %.c,$(O)/%.o,$$(sort $$(wildcard $(1)/*.c))) $(O)/libs8.a
	@mkdir -p $$(dir $$@)
	$(CC) $(LDFLAGS) -o $$@ $$^ -lm
endef
$(foreach d,$(APP_DIRS),$(eval $(call app_rule,$(d),$(shell cat $(d)/name))))

programs: $(PROGRAMS) $(APPS) $(TOOLS)

$(O)/gen/assets.c: $(FONTS) $(ICONS) tools/mkassets.py
	@mkdir -p $(O)/gen
	$(PYTHON) tools/mkassets.py c $(O)/gen/assets.c $(O)/gen/assets.h \
		$(FONTS) $(ICONS)
$(O)/gen/assets.h: $(O)/gen/assets.c ;

$(O)/gen/assets.o: $(O)/gen/assets.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(O)/%.o: %.c $(O)/gen/assets.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(O)/libs8.a: $(LIB_OBJ)
	@rm -f $@
	$(AR) rcs $@ $^

$(O)/libmacos.a: $(MACOS_OBJ)
	@rm -f $@
	$(AR) rcs $@ $^

$(O)/bin/WindowServer: $(SERVER_OBJ) $(O)/libs8.a
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^

$(O)/bin/Finder: $(FINDER_OBJ) $(O)/libs8.a
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^

$(O)/bin/ClassicRunner: $(CLASSIC_OBJ) $(O)/libmacos.a $(O)/libs8.a
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^

$(O)/bin/%: $(O)/tools/%.o $(O)/libs8.a
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^

clean:
	rm -rf $(O)

.PHONY: all programs clean
.SECONDARY:

-include $(shell find $(O) -name '*.d' 2>/dev/null)
