# SplatCalc: NumWorks N0120 Gaussian splat viewer.
#
#   make           device build   -> build/device/splatcalc.nwa
#   make check     link against EADK through nwlink (catches unresolved symbols)
#   make desktop   native build    -> out/frame.ppm
#   make test      desktop frame compared with tests/golden/
#   make run       install on a connected calculator

Q ?= @
NWLINK     = npx --yes -- nwlink@0.0.19
CC_DEVICE  = arm-none-eabi-gcc
SIZE       = arm-none-eabi-size
CC_DESKTOP ?= cc

APP        = splatcalc
DEV_DIR    = build/device
DESK_DIR   = build/desktop
NWA        = $(DEV_DIR)/$(APP).nwa
DESK_BIN   = $(DESK_DIR)/$(APP)_desktop
FRAME      = out/frame.ppm
GOLDEN     = tests/golden/hello.ppm

CORE_SRC    = src/app.c src/strip.c src/font.c
DEVICE_SRC  = $(CORE_SRC) src/platform_eadk.c
DESKTOP_SRC = $(CORE_SRC) src/platform_desktop.c

WARN = -Wall -Wextra -Werror

# Ask nwlink once per make run, and only when a device target needs it.
EADK_CFLAGS  = $(eval EADK_CFLAGS  := $$(shell $(NWLINK) eadk-cflags-device))$(EADK_CFLAGS)
EADK_LDFLAGS = $(eval EADK_LDFLAGS := $$(shell $(NWLINK) eadk-ldflags-device))$(EADK_LDFLAGS)

# ---- Device -----------------------------------------------------------------
DEV_CFLAGS  = -std=c11 $(EADK_CFLAGS) -O2 -ggdb $(WARN) -MMD -MP
DEV_CFLAGS += -fdata-sections -ffunction-sections
DEV_CFLAGS += -flto -fno-fat-lto-objects -fwhole-program -fvisibility=internal
DEV_LDFLAGS  = $(EADK_LDFLAGS) --specs=nano.specs
DEV_LDFLAGS += -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level
DEV_LDFLAGS += -Wl,--gc-sections -flinker-output=nolto-rel

DEV_OBJ = $(patsubst src/%.c,$(DEV_DIR)/%.o,$(DEVICE_SRC))

.PHONY: all
all: $(NWA)

$(NWA): $(DEV_OBJ) $(DEV_DIR)/icon.o
	@echo "LD      $@"
	$(Q)$(CC_DEVICE) $(DEV_CFLAGS) $(DEV_LDFLAGS) $^ -o $@
	$(Q)limit=$$(( $$(echo BUDGET_STATIC_LIMIT | $(CC_DEVICE) -E -P -include src/budget.h - | tail -n 1) )); \
	used=$$($(SIZE) -A $@ | awk '$$1 ~ /^\.(data|bss)/ { s += $$2 } END { print s + 0 }'); \
	echo "RAM     static .data+.bss = $$used / $$limit bytes"; \
	if [ "$$used" -gt "$$limit" ]; then echo "error: static RAM over budget (src/budget.h)"; rm -f $@; exit 1; fi

$(DEV_DIR)/%.o: src/%.c | $(DEV_DIR)
	@echo "CC      $<"
	$(Q)$(CC_DEVICE) $(DEV_CFLAGS) -c $< -o $@

$(DEV_DIR)/icon.o: assets/icon.png | $(DEV_DIR)
	@echo "ICON    $<"
	$(Q)$(NWLINK) png-icon-o $< $@

$(DEV_DIR):
	$(Q)mkdir -p $@

.PHONY: check
check: $(DEV_DIR)/$(APP).bin

$(DEV_DIR)/$(APP).bin: $(NWA)
	@echo "BIN     $@"
	$(Q)$(NWLINK) nwa-bin $< $@

.PHONY: run
run: $(NWA)
	@echo "INSTALL $<"
	$(Q)$(NWLINK) install-nwa $<

-include $(DEV_OBJ:.o=.d)

# ---- Desktop ----------------------------------------------------------------
SANITIZE ?= -fsanitize=address,undefined -fno-omit-frame-pointer
DESK_CFLAGS = -std=c11 -O2 -g $(WARN) $(SANITIZE)

.PHONY: desktop
desktop: $(DESK_BIN)
	$(Q)mkdir -p $(dir $(FRAME))
	$(Q)./$(DESK_BIN) $(FRAME)

$(DESK_BIN): $(DESKTOP_SRC) $(wildcard src/*.h)
	@echo "CC      $@"
	$(Q)mkdir -p $(DESK_DIR)
	$(Q)$(CC_DESKTOP) $(DESK_CFLAGS) $(DESKTOP_SRC) -o $@

.PHONY: test
test: desktop
	$(Q)cmp $(FRAME) $(GOLDEN) && echo "PASS    $(FRAME) matches $(GOLDEN)"

# Overwrite the golden image with the current desktop output. Look at it first.
.PHONY: golden
golden: desktop
	$(Q)cp $(FRAME) $(GOLDEN) && echo "GOLDEN  $(GOLDEN) updated"

.PHONY: clean
clean:
	@echo "CLEAN"
	$(Q)rm -rf build out
