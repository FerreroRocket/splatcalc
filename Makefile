# SplatCalc: NumWorks N0120 Gaussian splat viewer.
#
#   make           both device variants -> target/splatcalc_{insertion,radix}.nwa
#   make nwa SORT=insertion|radix        one device variant
#   make check     link against EADK with the scene as external data (nwa-bin)
#   make desktop   native build (SORT=...) -> out/frame.ppm
#   make test      hello frame + C renderer vs goldens, for BOTH sort variants
#   make run       install on a connected calculator (SORT=..., with assets/scene.bin)
#   make scene     generate the test .ply and convert it to assets/scene.bin
#   make goldens   render tests/cameras.json poses into tests/golden/*.png (numpy)

Q ?= @
NWLINK     = npx --yes -- nwlink@0.0.19
CC_DEVICE  = arm-none-eabi-gcc
SIZE       = arm-none-eabi-size
NM         = arm-none-eabi-nm
CC_DESKTOP ?= cc
PYTHON ?= python3
# numpy unpacked locally (no pip on this machine) is used when present.
ifneq ($(wildcard .pydeps/numpy),)
export PYTHONPATH := $(CURDIR)/.pydeps
endif

# ---- Sort variant -------------------------------------------------------------
SORT ?= insertion
ifeq ($(SORT),insertion)
SORT_DEF = -DSORT_RADIX=0
else ifeq ($(SORT),radix)
SORT_DEF = -DSORT_RADIX=1
else
$(error SORT must be insertion or radix)
endif

APP        = splatcalc
DEV_DIR    = build/device-$(SORT)
DESK_DIR   = build/desktop-$(SORT)
GEN_DIR    = build/gen
NWA        = $(DEV_DIR)/$(APP).nwa
TARGET_NWA = target/$(APP)_$(SORT).nwa
DESK_BIN   = $(DESK_DIR)/$(APP)_desktop
SCENE_BIN  = assets/scene.bin
SCENE_PLY  = assets/test_scene.ply
CAMERAS    = tests/cameras.json
CAMERAS_H  = $(GEN_DIR)/cameras.h
FRAME      = out/frame.ppm
GOLDEN     = tests/golden/hello.ppm

DEVICE_SRC  = src/viewer.c src/render.c src/strip.c src/platform_eadk.c
DESKTOP_SRC = src/app.c src/font.c src/viewer.c src/render.c src/strip.c src/platform_desktop.c

WARN = -Wall -Wextra -Werror

# Ask nwlink once per make run, and only when a device target needs it.
EADK_CFLAGS  = $(eval EADK_CFLAGS  := $$(shell $(NWLINK) eadk-cflags-device))$(EADK_CFLAGS)
EADK_LDFLAGS = $(eval EADK_LDFLAGS := $$(shell $(NWLINK) eadk-ldflags-device))$(EADK_LDFLAGS)

# Evaluates a budget.h expression for the current variant.
budget = $$(( $$(echo $(1) | $(CC_DEVICE) -E -P $(SORT_DEF) -include src/budget.h - | tail -n 1) ))

# ---- Device -------------------------------------------------------------------
DEV_CFLAGS  = -std=c11 $(EADK_CFLAGS) $(SORT_DEF) -I$(GEN_DIR) -O2 -ggdb $(WARN) -MMD -MP
DEV_CFLAGS += -fno-math-errno -fdata-sections -ffunction-sections
DEV_CFLAGS += -flto -fno-fat-lto-objects -fwhole-program -fvisibility=internal
DEV_LDFLAGS  = $(EADK_LDFLAGS) --specs=nano.specs
DEV_LDFLAGS += -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level
DEV_LDFLAGS += -Wl,--gc-sections -flinker-output=nolto-rel

DEV_OBJ = $(patsubst src/%.c,$(DEV_DIR)/%.o,$(DEVICE_SRC))

.PHONY: all
all:
	$(Q)$(MAKE) --no-print-directory nwa SORT=insertion
	$(Q)$(MAKE) --no-print-directory nwa SORT=radix

.PHONY: nwa
nwa: $(TARGET_NWA)

# Linked .data + .bss plus the stack reserve must fit the RAM limit. Since the
# viewer calls the renderer, this counts every static buffer actually linked.
$(NWA): $(DEV_OBJ) $(DEV_DIR)/icon.o
	@echo "LD      $@"
	$(Q)$(CC_DEVICE) $(DEV_CFLAGS) $(DEV_LDFLAGS) $^ -lm -o $@
	$(Q)limit=$(call budget,BUDGET_LIMIT); stack=$(call budget,BUDGET_STACK); \
	used=$$($(SIZE) -A $@ | awk '$$1 ~ /^\.(data|bss)/ { s += $$2 } END { print s + 0 }'); \
	echo "RAM     .data+.bss $$used + stack $$stack = $$((used + stack)) / $$limit bytes ($(SORT))"; \
	if [ $$((used + stack)) -gt "$$limit" ]; then echo "error: RAM over budget (src/budget.h)"; rm -f $@; exit 1; fi

# Link once with the scene as external data (as the installer does) and
# check that it lands 4-byte aligned. The renderer reads it in place.
$(DEV_DIR)/$(APP).elf: $(NWA) $(SCENE_BIN)
	@echo "ELF     $@ (external data $(SCENE_BIN))"
	$(Q)$(NWLINK) nwa-elf -d $(SCENE_BIN) $< $@
	$(Q)addr=$$($(NM) $@ | awk '$$3 == "_eadk_external_data_start" { print $$1 }'); \
	if [ -z "$$addr" ]; then echo "error: no _eadk_external_data_start in $@"; exit 1; fi; \
	echo "DATA    external data at 0x$$addr"; \
	if [ $$((0x$$addr % 4)) -ne 0 ]; then echo "error: external data not 4-byte aligned"; rm -f $@; exit 1; fi

$(TARGET_NWA): $(NWA) $(DEV_DIR)/$(APP).elf
	$(Q)mkdir -p $(dir $@)
	$(Q)cp $< $@
	@echo "NWA     $@"

$(DEV_DIR)/%.o: src/%.c $(CAMERAS_H) | $(DEV_DIR)
	@echo "CC      $< ($(SORT))"
	$(Q)$(CC_DEVICE) $(DEV_CFLAGS) -c $< -o $@

$(DEV_DIR)/icon.o: assets/icon.png | $(DEV_DIR)
	@echo "ICON    $<"
	$(Q)$(NWLINK) png-icon-o $< $@

$(DEV_DIR):
	$(Q)mkdir -p $@

$(CAMERAS_H): $(CAMERAS) tools/gen_cameras.py
	$(Q)$(PYTHON) tools/gen_cameras.py $(CAMERAS) $@ >/dev/null

.PHONY: check
check: $(DEV_DIR)/$(APP).bin

$(DEV_DIR)/$(APP).bin: $(NWA) $(SCENE_BIN)
	@echo "BIN     $@"
	$(Q)$(NWLINK) nwa-bin -d $(SCENE_BIN) $< $@

.PHONY: run
run: $(TARGET_NWA)
	@echo "INSTALL $< with $(SCENE_BIN)"
	$(Q)$(NWLINK) install-nwa -d $(SCENE_BIN) $<

-include $(DEV_OBJ:.o=.d)

# ---- Desktop ------------------------------------------------------------------
SANITIZE ?= -fsanitize=address,undefined -fno-omit-frame-pointer
DESK_CFLAGS = -std=c11 -O2 -g $(WARN) $(SANITIZE) $(SORT_DEF) -I$(GEN_DIR)

.PHONY: desktop
desktop: $(DESK_BIN)
	$(Q)mkdir -p $(dir $(FRAME))
	$(Q)./$(DESK_BIN) $(FRAME)

$(DESK_BIN): $(DESKTOP_SRC) $(wildcard src/*.h) $(CAMERAS_H)
	@echo "CC      $@"
	$(Q)mkdir -p $(DESK_DIR)
	$(Q)$(CC_DESKTOP) $(DESK_CFLAGS) $(DESKTOP_SRC) -lm -o $@

.PHONY: test
test: headers
	$(Q)$(MAKE) --no-print-directory test-variant SORT=insertion
	$(Q)$(MAKE) --no-print-directory test-variant SORT=radix

.PHONY: test-variant
test-variant: desktop
	$(Q)cmp $(FRAME) $(GOLDEN) && echo "PASS    $(FRAME) matches $(GOLDEN)"
	$(Q)$(PYTHON) tools/check_render.py --bin $(DESK_BIN) --out out/$(SORT)

# Overwrite the golden image with the current desktop output. Look at it first.
.PHONY: golden
golden: desktop
	$(Q)cp $(FRAME) $(GOLDEN) && echo "GOLDEN  $(GOLDEN) updated"

# Headers must compile on their own, with their static_asserts holding, on
# both targets and for both sort variants.
.PHONY: headers
headers:
	$(Q)for h in src/scene_format.h src/budget.h; do for v in 0 1; do \
	  $(CC_DESKTOP) -std=c11 $(WARN) -DSORT_RADIX=$$v -fsyntax-only -x c $$h && \
	  $(CC_DEVICE) -std=c11 $(WARN) -DSORT_RADIX=$$v -fsyntax-only -x c $$h || exit 1; done; done
	@echo "HEADERS ok"

# ---- Python tools ---------------------------------------------------------------
.PHONY: scene
scene:
	$(Q)$(PYTHON) tools/make_test_scene.py $(SCENE_PLY)
	$(Q)$(PYTHON) tools/convert.py $(SCENE_PLY) -o $(SCENE_BIN)

.PHONY: goldens
goldens:
	$(Q)$(PYTHON) tools/make_golden.py --scene $(SCENE_BIN) --ply $(SCENE_PLY)

.PHONY: clean
clean:
	@echo "CLEAN"
	$(Q)rm -rf build out target
