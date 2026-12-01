# a314pic: build (needs VBCC and NDK32 set, vc in PATH) and test.
#
#   make              the Amiga binaries and descriptors in bin/
#   make CPU=68020    for another processor
#   make test         host tests (python3 with numpy and Pillow, gcc)
#   make test-68k     also run the portable C code as a 68k program (vamos)

CPU ?= 68060
BIN ?= bin
A := amiga

# The warnings 53 come from the unnamed unions in the NDK's devices/timer.h.
VC = vc +aos68k -c99 -cpu=$(CPU) -O2 -I$(NDK32)/Include_H
CLASSFLAGS = -nostdlib
CLASSLIBS = -lamiga -lvc

CORE := $(A)/session.c $(A)/prefs.c $(A)/lz4dec.c
ENGINE := $(CORE) $(A)/engine.c $(A)/link.c $(A)/cgx.c
HEADERS := $(wildcard $(A)/*.h) a314/a314.h a314/proto_a314.h

CLASSES := $(BIN)/Classes/DataTypes
DEVS := $(BIN)/Devs/DataTypes
HOOK := $(BIN)/obj/animhook.bin

DESCRIPTORS := $(addprefix $(DEVS)/,A314-JPEG A314-PNG A314-GIF A314-WEBP \
	A314-GIFAnim A314-WEBPAnim)

.PHONY: all test test-68k clean

all: $(CLASSES)/a314pic.datatype $(CLASSES)/a314anim.datatype \
	$(BIN)/C/A314PicTest $(DESCRIPTORS)

# romtag.asm comes first: it holds the code the file starts with.
$(CLASSES)/a314pic.datatype: $(A)/romtag.asm $(A)/library.c \
		$(A)/picclass.c $(ENGINE) $(HEADERS)
	@mkdir -p $(@D)
	$(VC) $(CLASSFLAGS) $(A)/romtag.asm $(A)/library.c $(A)/picclass.c \
		$(ENGINE) -o $@ $(CLASSLIBS)

$(CLASSES)/a314anim.datatype: $(A)/romtag.asm $(A)/library.c \
		$(A)/animclass.c $(A)/timing.c $(ENGINE) $(HEADERS)
	@mkdir -p $(@D)
	$(VC) $(CLASSFLAGS) $(A)/romtag.asm $(A)/library.c $(A)/animclass.c \
		$(A)/timing.c $(ENGINE) -o $@ $(CLASSLIBS)

$(BIN)/C/A314PicTest: $(A)/a314pictest.c $(ENGINE) $(HEADERS)
	@mkdir -p $(@D)
	$(VC) $(A)/a314pictest.c $(ENGINE) -o $@ -lamiga

# animhook.c comes first: datatypes.library calls the start of the file.
$(HOOK): $(A)/animhook.c $(A)/animdetect.c $(HEADERS)
	@mkdir -p $(@D)
	$(VC) -nostdlib $(A)/animhook.c $(A)/animdetect.c -o $@ -lvc

$(DESCRIPTORS) &: descriptors/make_dtdesc.py $(HOOK)
	python3 descriptors/make_dtdesc.py $(DEVS) $(HOOK)

test:
	cd tests && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest

$(BIN)/obj/harness68k: tests/harness.c $(CORE) $(HEADERS)
	@mkdir -p $(@D)
	$(VC) -DHEX_IO -I$(A) tests/harness.c $(CORE) -o $@

$(BIN)/obj/hooktest68k: tests/hooktest.c $(HEADERS)
	@mkdir -p $(@D)
	$(VC) -I$(A) tests/hooktest.c -o $@

test-68k: $(BIN)/obj/harness68k $(BIN)/obj/hooktest68k $(HOOK)
	cd tests && PYTHONDONTWRITEBYTECODE=1 \
		A314PIC_M68K=$(abspath $(BIN)/obj/harness68k) \
		A314PIC_HOOKTEST=$(abspath $(BIN)/obj/hooktest68k) \
		A314PIC_HOOK=$(abspath $(HOOK)) python3 -m unittest

clean:
	rm -rf $(BIN)
