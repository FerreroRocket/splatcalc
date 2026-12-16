# SplatCalc: NumWorks N0120 Gaussian splat viewer.
#
#   make           device app -> target/splatcalc.nwa
#   make check     link against EADK with the scene as external data (nwa-bin)
#   make desktop   native build -> out/frame.ppm
#   make test      hello frame + C renderer vs goldens (full and half resolution)
#   make run       install on a connected calculator (with $(DEVICE_SCENE), assets/plant.bin)
#   make scene     generate the test .ply and convert it to assets/scene.bin
#   make goldens   render tests/cameras.json poses into tests/golden/*.png (numpy)
#   make capture   synthetic capture -> convert -> out/capture_preview.png
#   make plant     assets/Plant.ply (not in git) -> assets/plant.bin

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

APP        = splatcalc
DEV_DIR    = build/device
DESK_DIR   = build/desktop
GEN_DIR    = build/gen
NWA        = $(DEV_DIR)/$(APP).nwa
TARGET_NWA = target/$(APP).nwa
DESK_BIN   = $(DESK_DIR)/$(APP)_desktop
SCENE_BIN  = assets/scene.bin
# The scene the device app is linked and installed with (external data).
# The tests keep using SCENE_BIN, the synthetic test scene.
DEVICE_SCENE ?= assets/plant.bin
PLANT_PLY  = assets/Plant.ply
# Chosen from the stage 9a sweep (docs/PLAN.md, make sweep-plant): merge, black background.
PLANT_ARGS ?= --up -y --reduce merge --max-splats 4900 --opacity-merge 1.0
SCENE_PLY  = assets/test_scene.ply
# Converter options for the test scene (the goldens are made with the same).
# It is synthetic, with no floaters: the isolation filter would only take
# real splats off the ground disc's rim (-8 dB on the front pose).
SCENE_ARGS ?= --min-neighbours 0
CAMERAS    = tests/cameras.json
CAMERAS_H  = $(GEN_DIR)/cameras.h
FRAME      = out/frame.ppm
GOLDEN     = tests/golden/hello.ppm

DEVICE_SRC  = src/viewer.c src/render.c src/raster.c src/microbench.c src/strip.c src/platform_eadk.c
# raster_ref.c (the base reference raster) is desktop-only: never on the device.
DESKTOP_SRC = src/app.c src/font.c src/viewer.c src/render.c src/raster.c src/raster_ref.c src/microbench.c src/strip.c src/platform_desktop.c

WARN = -Wall -Wextra -Werror

# Ask nwlink once per make run, and only when a device target needs it.
EADK_CFLAGS  = $(eval EADK_CFLAGS  := $$(shell $(NWLINK) eadk-cflags-device))$(EADK_CFLAGS)
EADK_LDFLAGS = $(eval EADK_LDFLAGS := $$(shell $(NWLINK) eadk-ldflags-device))$(EADK_LDFLAGS)

# Evaluates a budget.h expression.
budget = $$(( $$(echo $(1) | $(CC_DEVICE) -E -P -include src/budget.h - | tail -n 1) ))

# ---- Device -------------------------------------------------------------------
DEV_CFLAGS  = -std=c11 $(EADK_CFLAGS) -I$(GEN_DIR) -O2 -ggdb $(WARN) -MMD -MP
DEV_CFLAGS += -fno-math-errno -fdata-sections -ffunction-sections
# Background colour behind the splats, RRGGBB hex (make BG=000000 for black).
BG ?= 000000
DEV_CFLAGS += -DSPLATCALC_BG=0x$(BG)
# Scene reads go through memcpy; never let the compiler turn them into
# unaligned word loads (the OS might trap them).
DEV_CFLAGS += -mno-unaligned-access
DEV_CFLAGS += -flto -fno-fat-lto-objects -fwhole-program -fvisibility=internal
DEV_LDFLAGS  = $(EADK_LDFLAGS) --specs=nano.specs
DEV_LDFLAGS += -Wl,-e,main -Wl,-u,eadk_app_name -Wl,-u,eadk_app_icon -Wl,-u,eadk_api_level
DEV_LDFLAGS += -Wl,--gc-sections -flinker-output=nolto-rel

DEV_OBJ = $(patsubst src/%.c,$(DEV_DIR)/%.o,$(DEVICE_SRC))

.PHONY: all
all: $(TARGET_NWA)

# Linked .data + .bss plus the stack reserve must fit the RAM limit. Since the
# viewer calls the renderer, this counts every static buffer actually linked.
$(NWA): $(DEV_OBJ) $(DEV_DIR)/icon.o
	@echo "LD      $@"
	$(Q)$(CC_DEVICE) $(DEV_CFLAGS) $(DEV_LDFLAGS) $^ -lm -o $@
	$(Q)limit=$(call budget,BUDGET_LIMIT); stack=$(call budget,BUDGET_STACK); \
	used=$$($(SIZE) -A $@ | awk '$$1 ~ /^\.(data|bss)/ { s += $$2 } END { print s + 0 }'); \
	echo "RAM     .data+.bss $$used + stack $$stack = $$((used + stack)) / $$limit bytes"; \
	if [ $$((used + stack)) -gt "$$limit" ]; then echo "error: RAM over budget (src/budget.h)"; rm -f $@; exit 1; fi

# Link once with the scene as external data (as the installer does) and
# report where it lands. The renderer reads it with memcpy, so any alignment
# works; misalignment only costs a little speed, hence a warning.
$(DEV_DIR)/$(APP).elf: $(NWA) $(DEVICE_SCENE) $(SCENE_STAMP)
	@echo "ELF     $@ (external data $(DEVICE_SCENE))"
	$(Q)$(NWLINK) nwa-elf -d $(DEVICE_SCENE) $< $@
	$(Q)addr=$$($(NM) $@ | awk '$$3 == "_eadk_external_data_start" { print $$1 }'); \
	if [ -z "$$addr" ]; then echo "error: no _eadk_external_data_start in $@"; exit 1; fi; \
	echo "DATA    external data at 0x$$addr"; \
	if [ $$((0x$$addr % 4)) -ne 0 ]; then echo "warning: external data not 4-byte aligned (reads stay safe)"; fi

$(TARGET_NWA): $(NWA) $(DEV_DIR)/$(APP).elf
	$(Q)mkdir -p $(dir $@)
	$(Q)cp $< $@
	@echo "NWA     $@"


# viewer.c bakes in BG: a stamp per value rebuilds it when BG changes.
BG_STAMP = $(GEN_DIR)/bg-$(BG).stamp
$(BG_STAMP):
	$(Q)mkdir -p $(GEN_DIR) && rm -f $(GEN_DIR)/bg-*.stamp && touch $@
$(DEV_DIR)/viewer.o: $(BG_STAMP)

# The linked app embeds DEVICE_SCENE: a stamp per scene path relinks it when that changes
# (the timestamps alone would keep an app linked with another scene).
SCENE_STAMP = $(GEN_DIR)/scene-$(subst /,_,$(DEVICE_SCENE)).stamp
$(SCENE_STAMP):
	$(Q)mkdir -p $(GEN_DIR) && rm -f $(GEN_DIR)/scene-*.stamp && touch $@

$(DEV_DIR)/%.o: src/%.c $(CAMERAS_H) | $(DEV_DIR)
	@echo "CC      $<"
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

$(DEV_DIR)/$(APP).bin: $(NWA) $(DEVICE_SCENE) $(SCENE_STAMP)
	@echo "BIN     $@ (external data $(DEVICE_SCENE))"
	$(Q)$(NWLINK) nwa-bin -d $(DEVICE_SCENE) $< $@

.PHONY: run
run: $(TARGET_NWA)
	@echo "INSTALL $< with $(DEVICE_SCENE)"
	$(Q)$(NWLINK) install-nwa -d $(DEVICE_SCENE) $<

-include $(DEV_OBJ:.o=.d)

# ---- Desktop ------------------------------------------------------------------
SANITIZE ?= -fsanitize=address,undefined -fno-omit-frame-pointer
DESK_CFLAGS = -std=c11 -O2 -g $(WARN) $(SANITIZE) -I$(GEN_DIR) -DSPLATCALC_REFERENCE

.PHONY: desktop
desktop: $(DESK_BIN)
	$(Q)mkdir -p $(dir $(FRAME))
	$(Q)./$(DESK_BIN) $(FRAME)

$(DESK_BIN): $(DESKTOP_SRC) $(wildcard src/*.h src/*.inc) $(CAMERAS_H)
	@echo "CC      $@"
	$(Q)mkdir -p $(DESK_DIR)
	$(Q)$(CC_DESKTOP) $(DESK_CFLAGS) $(DESKTOP_SRC) -lm -o $@

.PHONY: test
test: headers desktop
	$(Q)cmp $(FRAME) $(GOLDEN) && echo "PASS    $(FRAME) matches $(GOLDEN)"
	$(Q)$(PYTHON) tools/check_render.py --bin $(DESK_BIN) --out out
	$(Q)$(PYTHON) tools/check_render.py --bin $(DESK_BIN) --out out/plant --scene $(PLANT_GOLDEN_SCENE) \
		--cameras tests/plant_cameras.json --golden tests/golden/plant --gated-only
	$(Q)$(PYTHON) tools/test_convert.py --bin $(DESK_BIN) --out out/convert_test
	$(Q)$(PYTHON) tools/test_ply_inputs.py --out out/ply_inputs
	$(Q)$(PYTHON) tools/test_align.py

# Overwrite the golden image with the current desktop output. Look at it first.
.PHONY: golden
golden: desktop
	$(Q)cp $(FRAME) $(GOLDEN) && echo "GOLDEN  $(GOLDEN) updated"

# Headers must compile on their own, with their static_asserts holding, on
# both targets.
.PHONY: headers
headers:
	$(Q)for h in src/scene_format.h src/budget.h; do \
	  $(CC_DESKTOP) -std=c11 $(WARN) -fsyntax-only -x c $$h && \
	  $(CC_DEVICE) -std=c11 $(WARN) -fsyntax-only -x c $$h || exit 1; done
	@echo "HEADERS ok"

# ---- Python tools ---------------------------------------------------------------
.PHONY: scene
scene:
	$(Q)$(PYTHON) tools/make_test_scene.py $(SCENE_PLY)
	$(Q)$(PYTHON) tools/convert.py $(SCENE_PLY) $(SCENE_ARGS) -o $(SCENE_BIN)

# Synthetic capture-like .ply -> converter -> preview sheet (out/capture_preview.png).
.PHONY: capture
capture:
	$(Q)$(PYTHON) tools/make_capture_scene.py out/capture.ply
	$(Q)$(PYTHON) tools/preview.py out/capture.ply --auto-crop --up -y \
	  --scene-out out/capture.bin --sheet out/capture_preview.png

# The real scene: assets/Plant.ply (not in git) -> assets/plant.bin (in git).
.PHONY: plant
plant:
	$(Q)$(PYTHON) tools/convert.py $(PLANT_PLY) $(PLANT_ARGS) -o assets/plant.bin

# Retrained captures (not in git), registered onto Plant.ply (upright, same framing) and
# reduced to 4900; the 10k run merged (stage 9a sweep: merge 25.6 dB vs prune 24.9).
# Install one with: make run DEVICE_SCENE=assets/plant10k.bin
RETRAINED_ARGS ?= --align-to $(PLANT_PLY) --up -y --max-splats 4900 --min-neighbours 0 --max-scale 1
.PHONY: plant-retrained
plant-retrained:
	$(Q)$(PYTHON) tools/convert.py assets/plant4900.ply $(RETRAINED_ARGS) -o assets/plant4900.bin
	$(Q)$(PYTHON) tools/convert.py assets/plant10k.ply $(RETRAINED_ARGS) --reduce merge -o assets/plant10k.bin

# Stage 9a comparison: prune vs merge, black vs grey, retrained capped captures
# (assets/plant_cap*.ply, placeholders until present). About 10 minutes.
.PHONY: sweep-plant
sweep-plant:
	$(Q)$(PYTHON) tools/preview.py $(PLANT_PLY) --up -y --configs tools/sweeps/plant.txt \
	  --sheet out/plant9a/sheet.png --summary out/plant9a/summary.png

.PHONY: goldens
goldens:
	$(Q)$(PYTHON) tools/make_golden.py --scene $(SCENE_BIN) -- $(SCENE_PLY) $(SCENE_ARGS)

# Plant goldens (stage 10): the bench scene through the spec at tests/plant_cameras.json.
# Regenerate after changing the spec or assets/plant4900.bin.
PLANT_GOLDEN_SCENE = assets/plant4900.bin
.PHONY: plant-goldens
plant-goldens:
	$(Q)$(PYTHON) tools/make_golden.py --spec-only --scene $(PLANT_GOLDEN_SCENE) \
		--cameras tests/plant_cameras.json --out tests/golden/plant

.PHONY: clean
clean:
	@echo "CLEAN"
	$(Q)rm -rf build out target
