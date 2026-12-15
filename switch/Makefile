# RetroCart LAN - Switch 用ビルド
#   ランチャー:      make launcher     → build/RetroCartLAN.nro
#   再生用 NRO:       make player CORE=mgba   (cores/mgba_libretro_libnx.a が必要。scripts/switch/build_cores.sh で作る)
#   すべて:           make all
# Docker から:  scripts/switch/build.sh

ifeq ($(strip $(DEVKITPRO)),)
$(error DEVKITPRO が設定されていません (devkitPro の環境か Docker イメージ devkitpro/devkita64 で実行してください))
endif

VERSION   := 0.1.0
PREFIX    := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC        := $(PREFIX)gcc
CXX       := $(PREFIX)g++
PORTLIBS  := $(DEVKITPRO)/portlibs/switch
LIBNX     := $(DEVKITPRO)/libnx
PKGCONFIG := $(PORTLIBS)/bin/aarch64-none-elf-pkg-config
ARCH      := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CFLAGS    := -g -O2 -Wall -Wno-format-truncation -ffunction-sections $(ARCH) -D__SWITCH__ \
             -I$(LIBNX)/include -I$(PORTLIBS)/include -I$(PORTLIBS)/include/SDL2
LDFLAGS   := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,--gc-sections
SDLLIBS   := $(shell $(PKGCONFIG) --libs --static SDL2_image SDL2_ttf sdl2 2>/dev/null)
LIBS      := $(SDLLIBS) -lz -L$(LIBNX)/lib -lnx -lm
ICON      := $(LIBNX)/default_icon.jpg

BUILD     := build
COMMON    := source/common/http.c source/common/rclan.c source/common/sha256.c source/common/fsutil.c \
             source/common/settings.c source/common/launch.c source/common/ui.c source/common/png.c \
             ../third_party/cjson/cJSON.c

.PHONY: all launcher player clean cores testcore

# 動作確認用の自作コア (switch/emulator/testcore)
testcore: cores/testcore_libretro_libnx.a
	$(MAKE) --no-print-directory player CORE=testcore
cores/testcore_libretro_libnx.a: emulator/testcore/testcore.c
	@mkdir -p cores $(BUILD)
	$(CC) $(CFLAGS) -c -o $(BUILD)/testcore.o $<
	$(PREFIX)ar rcs $@ $(BUILD)/testcore.o

all: launcher
	@for c in $(wildcard cores/*_libretro_libnx.a); do \
	  n=$$(basename $$c _libretro_libnx.a); $(MAKE) --no-print-directory player CORE=$$n || exit 1; done

launcher: $(BUILD)/RetroCartLAN.nro

LAUNCHER := source/launcher/main.c source/launcher/retrofreak_usb.c

$(BUILD)/RetroCartLAN.elf: $(LAUNCHER) $(COMMON) $(wildcard source/common/*.h) $(wildcard source/launcher/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(LAUNCHER) $(COMMON) $(LDFLAGS) $(LIBS)

$(BUILD)/RetroCartLAN.nro: $(BUILD)/RetroCartLAN.elf
	nacptool --create "RetroCart LAN" "RetroCart LAN (unofficial)" "$(VERSION)" $(BUILD)/RetroCartLAN.nacp
	elf2nro $< $@ --icon=$(ICON) --nacp=$(BUILD)/RetroCartLAN.nacp

# ---- 再生用 NRO (libretro コアを 1 つ静的リンクする)
# コアの名前 → 出力 NRO 名
NRO_testcore        := rcl_testcore
NRO_mgba            := rcl_mgba
NRO_gambatte        := rcl_gambatte
NRO_fceumm          := rcl_fceumm
NRO_nestopia        := rcl_nestopia
NRO_snes9x          := rcl_snes9x
NRO_genesis_plus_gx := rcl_gpgx
NRO_mednafen_pce_fast   := rcl_pce_fast
NRO_mednafen_supergrafx := rcl_supergrafx
NRO_melonds         := rcl_melonds
CORE_ID_testcore := testcore
CORE_ID_mgba := mgba
CORE_ID_gambatte := gambatte
CORE_ID_fceumm := fceumm
CORE_ID_nestopia := nestopia
CORE_ID_snes9x := snes9x
CORE_ID_genesis_plus_gx := genesis_plus_gx
CORE_ID_mednafen_pce_fast := pce_fast
CORE_ID_mednafen_supergrafx := supergrafx
CORE_ID_melonds := melonds

player:
ifeq ($(strip $(CORE)),)
	$(error CORE=mgba のように指定してください)
endif
	@mkdir -p $(BUILD)/cores $(BUILD)/obj
	$(CC) $(CFLAGS) -DRCLAN_CORE_ID=\"$(CORE_ID_$(CORE))\" -c -o $(BUILD)/obj/player_$(CORE).o emulator/player.c
	@for f in $(COMMON); do o=$(BUILD)/obj/$$(basename $$f .c).o; [ $$o -nt $$f ] || $(CC) $(CFLAGS) -c -o $$o $$f || exit 1; done
	$(CXX) -o $(BUILD)/$(NRO_$(CORE)).elf $(BUILD)/obj/player_$(CORE).o $(addprefix $(BUILD)/obj/,$(notdir $(COMMON:.c=.o))) \
	  cores/$(CORE)_libretro_libnx.a $(wildcard cores/libretro_common.a) $(LDFLAGS) $(LIBS)
	nacptool --create "RetroCart LAN $(CORE)" "RetroCart LAN (unofficial)" "$(VERSION)" $(BUILD)/$(NRO_$(CORE)).nacp
	elf2nro $(BUILD)/$(NRO_$(CORE)).elf $(BUILD)/cores/$(NRO_$(CORE)).nro --icon=$(ICON) --nacp=$(BUILD)/$(NRO_$(CORE)).nacp

clean:
	rm -rf $(BUILD)
