# Eagle -> KiCad conversion for the Printrboard Rev F5.
#
#   make eagle        re-extract the Rev F5 Eagle files from the upstream git tag
#   make pcb          convert the board to kicad-revF5/Printrboard.kicad_pcb (CLI)
#   make gui-import   stage files for KiCad's GUI importer (schematic + board)
#   make drc          run KiCad DRC on the converted board
#   make render       README images (docs/images/pcb-3d.png, pcb-top.png) from
#                     the KiCad project in kicad-revF5-project/
#
# `make pcb` overwrites kicad-revF5/Printrboard.kicad_pcb. If you've edited the
# board in KiCad since, it will refuse; delete the file yourself to regenerate.

KICAD_CLI ?= kicad-cli
PYTHON    ?= python3 -I
UPSTREAM  := printrboard-upstream
TAG       := revF5
EAGLE     := eagle-revF5
OUT       := kicad-revF5
BUILD     := $(OUT)/build

# Non-standard Eagle layers that kicad-cli cannot map on its own:
#   121 _tsilk  -> 21 tPlace     (extra top silkscreen)
#   122 122bmp  -> 21 tPlace     (logo bitmap, ~7000 pixel rectangles)
#   46  Milling -> 49 Reference  (USB micro-B slot outlines + a note; see README)
LAYER_MAP := --map 121=21 --map 122=21 --map 46=49

.PHONY: eagle pcb gui-import drc render
eagle:
	@test -d $(UPSTREAM) || git clone https://github.com/Printrbot/printrboard.git $(UPSTREAM)
	mkdir -p $(EAGLE)
	for f in Printrboard.sch Printrboard.brd printrbot.lbr SparkFun.lbr eagle.epf; do \
	  git -C $(UPSTREAM) show $(TAG):$$f > $(EAGLE)/$$f; done

$(BUILD)/Printrboard.brd: $(EAGLE)/Printrboard.brd ../tools/eagle_remap_layers.py
	mkdir -p $(BUILD)
	$(PYTHON) ../tools/eagle_remap_layers.py $< $@ $(LAYER_MAP)

pcb: $(BUILD)/Printrboard.brd
	@if [ -f $(OUT)/Printrboard.kicad_pcb ] && [ $(OUT)/Printrboard.kicad_pcb -nt $(BUILD)/.imported ]; then \
	  echo "$(OUT)/Printrboard.kicad_pcb was modified after import; not overwriting."; exit 1; fi
	cd $(OUT) && $(KICAD_CLI) pcb import --format eagle -o Printrboard.kicad_pcb build/Printrboard.brd
	cd $(OUT) && $(KICAD_CLI) pcb drc --refill-zones --save-board --format json \
	  -o build/drc.json Printrboard.kicad_pcb
	touch $(BUILD)/.imported

# KiCad's project importer (File > Import Non-KiCad Project > EAGLE Project)
# converts schematic and board together. Stage a complete Eagle project folder:
# the .sch and the layer-remapped .brd under the same name, plus the project
# file and libraries.
gui-import: $(BUILD)/Printrboard.brd
	rm -rf $(BUILD)/gui-import
	mkdir -p $(BUILD)/gui-import
	cp $(EAGLE)/Printrboard.sch $(EAGLE)/eagle.epf $(EAGLE)/*.lbr $(BUILD)/gui-import/
	cp $(BUILD)/Printrboard.brd $(BUILD)/gui-import/
	@echo "In the KiCad project manager: File > Import Non-KiCad Project > EAGLE Project..."
	@echo "Source:      $(CURDIR)/$(BUILD)/gui-import  (select Printrboard.sch if asked for a file)"
	@echo "Destination: an empty folder, e.g. $(CURDIR)/kicad-revF5-project"

drc:
	cd $(OUT) && $(KICAD_CLI) pcb drc --format report -o build/drc.rpt Printrboard.kicad_pcb
	@tail -n +1 $(OUT)/build/drc.rpt | grep -E '^\*\*' || true

PROJECT := kicad-revF5-project
IMAGES  := $(CURDIR)/../docs/images
# Rendered at full size, then cropped to the board (needs python3-pil).
render:
	mkdir -p $(IMAGES)
	cd $(PROJECT) && $(KICAD_CLI) pcb render --side top --quality high --perspective \
	  --rotate "-40,0,-20" --zoom 0.9 -w 1600 --height 1100 \
	  -o $(IMAGES)/pcb-3d.png Printrboard.kicad_pcb
	cd $(PROJECT) && $(KICAD_CLI) pcb render --side top --quality high -w 1600 --height 1000 \
	  -o $(IMAGES)/pcb-top.png Printrboard.kicad_pcb
	$(PYTHON) -c "from PIL import Image; import sys; \
	  [Image.open(f).crop(b).save(f, optimize=True) for f, b in \
	   (('$(IMAGES)/pcb-3d.png', (190, 215, 1330, 960)), ('$(IMAGES)/pcb-top.png', (280, 180, 1290, 805)))]"
