.SUFFIXES:

ifeq ($(strip $(PSL1GHT)),)
$(error "Please set PSL1GHT in your environment. export PSL1GHT=<path>")
endif

ICON0       ?= $(CURDIR)/ICON0.PNG
# sfo.xml: the stock template plus ITEM_PRIORITY (pins the app to the top of
# the Game column, as ManaGunZ does) and the APP_VER the XMB shows.
SFOXML      ?= $(CURDIR)/sfo.xml

include $(PSL1GHT)/ppu_rules

#---------------------------------------------------------------------------
# Project identity
#---------------------------------------------------------------------------
TARGET      := Magnolia-PS3
BUILD       := obj
SOURCES     := source source/audio source/audio/a52 source/audio/dca \
               source/gfx source/net source/api \
               source/player source/player/core source/player/hud source/player/gpu \
               source/player/threads source/player/stream \
               source/ui source/ui/input source/ui/osk source/ui/xmb source/ui/render \
               source/util source/cache source/video \
               source/local third_party/monocypher source/i18n
INCLUDES    := source/audio source/audio/dcahd \
               source/audio/mlp/ff source/audio/mlp/ff/libavcodec \
               source/gfx source/net source/api \
               source/player source/player/hud source/player/gpu source/player/stream \
               source/ui source/ui/render source/ui/fonts \
               source/util source/cache source/video \
               source/local third_party/monocypher source/i18n

TITLE       := Magnolia
APPID       := MGNL00001
CONTENTID   := UP0001-$(APPID)_00-0000000000000000

#---------------------------------------------------------------------------
# Compiler flags
#---------------------------------------------------------------------------
CFLAGS      := -O2 -Wall -mcpu=cell $(MACHDEP) $(INCLUDE)

# .S files: -mregnames so r0/r1/r2 assemble as REGISTERS rather than as
# undefined symbols.  PSL1GHT's own sprx Makefile passes this for the same
# reason; without it the stub trampolines in source/audio/audio_out_stub.S
# fail with "unsupported relocation against r1".
ASFLAGS     := -mregnames -mcpu=cell $(MACHDEP) $(INCLUDE) -D__ASSEMBLY__
CXXFLAGS    := $(CFLAGS)
LDFLAGS     := $(MACHDEP) -Wl,-Map,$(notdir $@).map

# Vendored liba52 (source/audio/a52): upstream imdct.c passes `roots128 - 32`
# as a deliberate table base and GCC's -Warray-bounds flags every use.  The
# file is untouched upstream source (see a52/PROVENANCE.md); silence that one
# warning for that one object instead of editing the vendored code.
imdct.o: CFLAGS += -Wno-array-bounds

# Vendored FFmpeg MLP/TrueHD decoder (source/audio/mlp): mlp_api.c compiles the
# whole upstream decoder as one translation unit (see mlp/PROVENANCE.md), and
# upstream mlpdec.c has an `if` without braces that GCC flags.  Untouched
# upstream source, so silence that one warning for that one object rather than
# editing the vendored code — same treatment as liba52's imdct.c above.
# The vendored directory is NOT in SOURCES; only its headers are on the
# include path, which is why it needs no -I of its own here.
mlp_api.o: CFLAGS += -Wno-dangling-else

# Vendored FFmpeg AC-3 / E-AC-3 decoder (source/audio/eac3, see eac3/PROVENANCE.md):
# eac3_api.c compiles it as one translation unit, and libavutil's transforms and
# float DSP are eac3_tx.c / eac3_txf.c / eac3_util.c.  Upstream eac3dec.c and
# md5.c draw parenthesis and signedness warnings; silenced for those objects only,
# as above.  The vendored directory is not in SOURCES.
eac3_api.o:    CFLAGS += -Wno-parentheses -Wno-dangling-else -O3
eac3_util.o:   CFLAGS += -Wno-pointer-sign -O3
eac3_tx.o:     CFLAGS += -O3
eac3_txf.o:    CFLAGS += -O3
adec_eac3.o:   CXXFLAGS += -O3

# The audio decoders get -O3 where the rest of the app stays at -O2.
#
# Measured reason, not a hunch: the heartbeat showed playback collapsing
# exactly when the decoded-PCM buffer emptied, while the network was still
# delivering 20+ Mbps -- lossless TrueHD/DTS-HD MA decode is what runs out of
# PPU, not delivery.  -O2 does NOT enable -ftree-vectorize, so with -mcpu=cell
# the PPU's AltiVec unit was sitting idle through the hottest code in the app.
#
# Safe because it is verified, not assumed: tests/test_dts_xll_dump.c decodes a
# real DTS-HD MA fixture and compares byte-for-byte against ffmpeg, and the
# result is bit-exact at -O3 on BOTH x86-64 and big-endian PPC64 (the PPU's
# byte order) -- 806 of 806 frames.  Lossless output is a property that fails
# loudly under that test, so it is the right thing to gate an optimisation on.
mlp_api.o:     CFLAGS += -O3
dcahd_api.o:   CFLAGS += -O3
dcahd_xll.o:   CFLAGS += -O3
dcahd_compat.o:CFLAGS += -O3
adec.o:        CFLAGS += -O3
adec_truehd.o: CFLAGS += -O3
adec_dts.o:    CFLAGS += -O3
adec_aac.o:    CXXFLAGS += -I$(PORTLIBS)/include
plex_https.o: CFLAGS += -I$(PORTLIBS)/include
PLEX_RANGE_WINDOWS ?= 12
plex_range_cache.o plex_pms_probe.o: CFLAGS += -DPLEX_RANGE_WINDOWS=$(PLEX_RANGE_WINDOWS)
plex_pms_probe.o: CFLAGS += -I$(PORTLIBS)/include

# -lsysfs: free-space checks for the Plex artwork cache.
# -lfaad: AAC decoding (source/audio/adec_aac.cpp).
LIBS        := -L$(PORTLIBS)/lib -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lfaad -lvdec -laudio -lrsx -lgcm_sys -lio -lsysutil -lrt -llv2 -lm \
               -lnet -lnetctl -lsysmodule -lssl -lhttp -lhttputil -lsysfs

LIBDIRS     :=

#---------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT   := $(CURDIR)/$(TARGET)
export ICON0 SFOXML
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)
export BUILDDIR := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
sFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.S)))

ifeq ($(strip $(CPPFILES)),)
	export LD := $(CC)
else
	export LD := $(CXX)
endif

export OFILES := \
                 $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) \
                 $(sFILES:.s=.o) $(SFILES:.S=.o)

export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                  $(LIBPSL1GHT_INC) \
                  -I$(CURDIR)/$(BUILD)

export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib) \
                   $(LIBPSL1GHT_LIB)

.PHONY: $(BUILD) clean pkg fontheaders

.DEFAULT_GOAL := $(BUILD)

fontheaders:
	@python3 tools/generate_opensans_headers.py source/gfx

$(BUILD): fontheaders
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) *.elf *.self *.map

# Compile first, then package inside obj so parallel builds cannot link early.
pkg: $(BUILD)
	@name=$$(python3 tools/package_metadata.py) && \
		{ test ! -e "outputs/$$name" && test ! -L "outputs/$$name" || \
			{ printf 'Delivery already exists: outputs/%s\n' "$$name" >&2; exit 1; }; }
	@rm -rf $(CURDIR)/$(BUILD)/pkgfiles
	@python3 tools/package_payload.py stage "$(CURDIR)/$(BUILD)/pkgfiles"
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile \
		"$(CURDIR)/$(BUILD)/$(TARGET).pkg" PKGFILES="$(CURDIR)/$(BUILD)/pkgfiles"
	@set -e; \
		name=$$(python3 tools/package_metadata.py); \
		mkdir -p outputs; \
		tmp=$$(mktemp outputs/.magnolia.XXXXXX); \
		trap 'rm -f -- "$$tmp"' EXIT; \
		install -m 0644 "$(BUILD)/$(TARGET).gnpdrm.pkg" "$$tmp"; \
		ln -T -- "$$tmp" "outputs/$$name"; \
		printf 'Delivery package: outputs/%s\n' "$$name"

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).self: $(OUTPUT).elf
$(OUTPUT).elf:  $(OFILES)
# The SDK uses the SELF stem to locate the stripped ELF in BUILDDIR.
# Keep both of its package files in the build directory.
$(BUILDDIR)/$(TARGET).self: $(OUTPUT).self
	@cp -- "$<" "$@"

.PHONY: sdk-package-refresh
sdk-package-refresh:
	@python3 "$(CURDIR)/../tools/package_payload.py" check "$(PKGFILES)"
	@rm -rf "$(BUILDDIR)/pkg"
$(BUILDDIR)/$(TARGET).pkg: $(BUILDDIR)/$(TARGET).self $(SFOXML) $(ICON0) sdk-package-refresh \
                $(CURDIR)/../assets/branding/magnolia-ui.png \
                $(wildcard $(CURDIR)/../subtitle-fonts/JFSub-*)

-include $(DEPENDS)

endif
