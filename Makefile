CC ?= cc
CXX ?= c++
CFLAGS += -O2 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0 webkit2gtk-4.1 gio-2.0 libsoup-3.0 json-glib-1.0 sdl2 libxmp libuade libavformat libavcodec libavutil libswresample fluidsynth)
CXXFLAGS += -O2 -Wall -Wextra -std=c++11 $(shell pkg-config --cflags libsidplayfp)
LDLIBS += $(shell pkg-config --libs gtk+-3.0 gio-2.0 sdl2 libxmp libuade libavformat libavcodec libavutil libswresample fluidsynth) $(shell pkg-config --libs libsidplayfp) -lm $(shell pkg-config --libs webkit2gtk-4.1 libsoup-3.0 json-glib-1.0)

all: modulez-player

# Native ZX Spectrum playback is the default for xmp-linux. The original
# zxtune123 -> temporary WAV implementation remains available as xmp-zx-wav.
# Native linking requires the static libraries built by ZXTune.
ZX_ROOT ?= $(HOME)/zxtune
ZX_INCLUDE = -I$(ZX_ROOT) -I$(ZX_ROOT)/include -I$(ZX_ROOT)/src
ZX_LIBRARIES = $(wildcard $(ZX_ROOT)/lib/linux/release/*.a)
VIS_OBJECTS = remote/qr/qrcodegen.o visualizer.o visualizer_pcm.o visualizer-resources.o
IRC_OBJECTS = xmp_irc_widget.o irc_client.o irc_protocol.o
ZX_NATIVE_OBJECTS = about_tribute.o player_config.o main_zx_native.o zx_audio.o xmp-resources.o adlib_audio.o ffmpeg_audio.o sid_audio.o midi_audio.o uade_audio.o equalizer.o hvsc_download.o tray_icon.o $(IRC_OBJECTS) $(VIS_OBJECTS)
ZX_ISOLATED_OBJECTS = $(filter-out zx_audio.o main_zx_native.o,$(ZX_NATIVE_OBJECTS)) zx_audio_proxy.o main_export.o export_encoder.o batch_export.o export_wav.o
EXPORT_TEST_OBJECTS = $(ZX_ISOLATED_OBJECTS)
ZX_SID_TEST_OBJECTS = $(filter-out sid_audio.o,$(ZX_NATIVE_OBJECTS)) sid_audio_zx.o
ZX_WAV_OBJECTS = about_tribute.o player_config.o main.o xmp-resources.o adlib_audio.o ffmpeg_audio.o sid_audio.o midi_audio.o uade_audio.o equalizer.o hvsc_download.o tray_icon.o $(IRC_OBJECTS) $(VIS_OBJECTS)

# The tested default isolates libsidplayfp and ZXTune in different processes.
# Both render PCM directly, without a temporary WAV or conflicting SID symbols.
modulez-player xmp-linux xmp-zx-native xmp-zx-isolated-test: $(ZX_ISOLATED_OBJECTS) xmp-zx-helper Makefile
	$(CXX) -o $@ $(ZX_ISOLATED_OBJECTS) $(LDLIBS) -ldl -lpthread -lz

# Keep the WAV-export regression-test executable available alongside the main build.
xmp-export-test: $(EXPORT_TEST_OBJECTS) xmp-zx-helper Makefile
	$(CXX) -o $@ $(EXPORT_TEST_OBJECTS) $(LDLIBS) -ldl -lpthread -lz

main_export.o: main.c about_tribute.h player_config.h uade_audio.h adlib_audio.h ffmpeg_audio.h sid_audio.h midi_audio.h equalizer.h zx_audio.h batch_export.h export_encoder.h export_wav.h xmp_irc_widget.h tray_icon.h visualizer.h visualizer_pcm.h
	$(CC) $(CFLAGS) -DENABLE_RMF -DENABLE_ZXTUNE_NATIVE -DENABLE_WAV_EXPORT -c -o $@ main.c

export_encoder.o: export_encoder.c export_encoder.h
	$(CC) $(CFLAGS) -c -o $@ export_encoder.c

batch_export.o: batch_export.c batch_export.h export_wav.h export_encoder.h uade_audio.h
	$(CC) $(CFLAGS) -c -o $@ batch_export.c

export_wav.o: export_wav.c export_wav.h export_encoder.h uade_audio.h adlib_audio.h ffmpeg_audio.h sid_audio.h midi_audio.h zx_audio.h
	$(CC) $(CFLAGS) -c -o $@ export_wav.c

xmp-zx-helper: zx_helper.o zx_audio.o Makefile
	@test -n "$(ZX_LIBRARIES)" || { echo "Build ~/zxtune/apps/zxtune123 first"; exit 1; }
	$(CXX) -o $@ zx_helper.o zx_audio.o -Wl,--start-group $(ZX_LIBRARIES) -Wl,--end-group \
	    $(LDLIBS) -lboost_program_options -ldl -lpthread -lz -fopenmp

zx_helper.o: zx_helper.cpp zx_helper_protocol.h zx_audio.h
	$(CXX) $(CXXFLAGS) -std=c++20 -c -o $@ zx_helper.cpp

zx_audio_proxy.o: zx_audio_proxy.c zx_helper_protocol.h zx_audio.h
	$(CC) $(CFLAGS) -c -o $@ zx_audio_proxy.c

# Side-by-side SID/ZX test using ZXTune's matching SID headers and static ABI.
xmp-zx-sid-test: $(ZX_SID_TEST_OBJECTS) Makefile
	@test -n "$(ZX_LIBRARIES)" || { echo "Missing ZXTune static libraries"; exit 1; }
	$(CXX) -o $@ $(ZX_SID_TEST_OBJECTS) \
	    -Wl,--start-group $(ZX_LIBRARIES) -Wl,--end-group \
	    $(LDLIBS) -lboost_program_options -ldl -lpthread -lz

sid_audio_zx.o: sid_audio.cpp sid_audio.h
	$(CXX) $(CXXFLAGS) -std=c++20 -DXMP_USE_ZXTUNE_SID_HEADERS \
	    -I$(ZX_ROOT)/3rdparty/sidplayfp/src -c -o $@ sid_audio.cpp

main_zx_native.o: main.c about_tribute.h player_config.h uade_audio.h adlib_audio.h ffmpeg_audio.h sid_audio.h midi_audio.h equalizer.h zx_audio.h xmp_irc_widget.h tray_icon.h visualizer.h visualizer_pcm.h
	$(CC) $(CFLAGS) -DENABLE_ZXTUNE_NATIVE -c -o $@ main.c

zx_audio.o: zx_audio.cpp zx_audio.h
	$(CXX) $(CXXFLAGS) -std=c++20 $(ZX_INCLUDE) -c -o $@ zx_audio.cpp

xmp-zx-wav: $(ZX_WAV_OBJECTS) Makefile
	$(CXX) -o $@ $(ZX_WAV_OBJECTS) $(LDLIBS)

main.o: main.c about_tribute.h player_config.h uade_audio.h adlib_audio.h ffmpeg_audio.h sid_audio.h midi_audio.h equalizer.h xmp_irc_widget.h tray_icon.h visualizer.h visualizer_pcm.h
	$(CC) $(CFLAGS) -c -o $@ main.c

tray_icon.o: tray_icon.c tray_icon.h
	$(CC) $(CFLAGS) -c -o $@ tray_icon.c

xmp_irc_widget.o: xmp_irc_widget.c xmp_irc_widget.h irc_client.h irc_protocol.h
	$(CC) $(CFLAGS) -c -o $@ xmp_irc_widget.c

irc_client.o: irc_client.c irc_client.h irc_protocol.h
	$(CC) $(CFLAGS) -c -o $@ irc_client.c

irc_protocol.o: irc_protocol.c irc_protocol.h
	$(CC) $(CFLAGS) -c -o $@ irc_protocol.c

adlib_audio.o: adlib_audio.cpp adlib_audio.h
	$(CXX) -std=c++11 -O2 -Wall -Wextra $(shell pkg-config --cflags adplug) -c -o $@ $<

ffmpeg_audio.o: ffmpeg_audio.c ffmpeg_audio.h
	$(CC) $(CFLAGS) -c -o $@ ffmpeg_audio.c

sid_audio.o: sid_audio.cpp sid_audio.h
	$(CXX) $(CXXFLAGS) -c -o $@ sid_audio.cpp

midi_audio.o: midi_audio.c midi_audio.h
	$(CC) $(CFLAGS) -c -o $@ midi_audio.c

equalizer.o: equalizer.c equalizer.h
	$(CC) $(CFLAGS) -c -o $@ equalizer.c

xmp-resources.o: xmp-resources.c
	$(CC) $(CFLAGS) -c -o $@ xmp-resources.c

xmp-resources.c: xmp.gresource.xml icons/modulez-player.png
	glib-compile-resources --generate-source --target=$@ $<

clean:
	rm -f rmf_audio.o rmf_bank.o modulez-rmf-helper about_tribute.o modulez-player xmp-uade-test xmp-linux xmp-zx-native xmp-zx-wav xmp-zx-sid-test xmp-zx-isolated-test xmp-zx-helper xmp-export-test main_export.o export_encoder.o batch_export.o export_wav.o main_zx_native.o zx_audio.o zx_audio_proxy.o zx_helper.o hvsc_download.o player_config.o main.o xmp-resources.o ffmpeg_audio.o midi_audio.o uade_audio.o equalizer.o sid_audio.o sid_audio_zx.o tray_icon.o xmp-resources.c $(IRC_OBJECTS) $(VIS_OBJECTS) visualizer-resources.c

.PHONY: all clean

# Checks the pure-C DSP without GTK, SDL or other desktop libraries.
check-eq:
	$(CC) -O2 -Wall -Wextra -Werror -std=c11 -o /tmp/xmp-check-eq \
		test_equalizer.c equalizer.c -lm
	/tmp/xmp-check-eq

.PHONY: check-eq

hvsc_download.o: hvsc_download.c hvsc_download.h
	$(CC) $(CFLAGS) -c -o $@ hvsc_download.c

# Check the IRC parser and GTK3/GIO integration without linking ZXTune.
check-irc:
	$(CC) -std=c11 -Wall -Wextra -Wpedantic \
		$(shell pkg-config --cflags gtk+-3.0 gio-2.0) \
		-fsyntax-only xmp_irc_widget.c irc_client.c irc_protocol.c
	$(CC) -std=c11 -Wall -Wextra -Wpedantic -o /tmp/xmp-check-irc \
		test_irc_protocol.c irc_protocol.c
	/tmp/xmp-check-irc

.PHONY: check-irc

uade_audio.o: uade_audio.c uade_audio.h
	$(CC) $(CFLAGS) -c -o $@ uade_audio.c

# Standalone real-runtime test, without GTK/SDL/ZXTune dependencies.
# Run ./xmp-uade-test /absolute/path/to/mdat.song
xmp-uade-test: test_uade_audio.c uade_audio.c uade_audio.h
	$(CC) -O2 -Wall -Wextra -o $@ test_uade_audio.c uade_audio.c \
	    $(shell pkg-config --cflags --libs libuade) -lbencodetools

.PHONY: check-uade-syntax
check-uade-syntax:
	$(CC) -Wall -Wextra -Werror -fsyntax-only uade_audio.c test_uade_audio.c \
	    $(shell pkg-config --cflags libuade)

LDLIBS += -lbencodetools $(shell pkg-config --libs adplug)


# Bundled, offline visualization assets. Fetch the pinned engine once at build time.
visualizer/projectm/projectm.wasm:
	python3 visualizer/fetch-engine.py

VIS_ASSETS = visualizer/index.html visualizer/viewer.js visualizer/wavescope.js \
             visualizer/presets.js visualizer/projectm-adapter.js \
             visualizer/projectm/projectm.js visualizer/projectm/projectm.wasm

visualizer-resources.c: visualizer/visualizer.gresource.xml $(VIS_ASSETS)
	glib-compile-resources --sourcedir=visualizer --generate-source --c-name=modulez_visualizer --target=$@ $<

visualizer-resources.o: visualizer-resources.c
	$(CC) $(CFLAGS) -c -o $@ $<

player_config.o: player_config.c player_config.h

visualizer.o: visualizer.c player_config.h visualizer.h visualizer_pcm.h
	$(CC) $(CFLAGS) $(shell pkg-config --cflags webkit2gtk-4.1 libsoup-3.0) -c -o $@ $<

visualizer_pcm.o: visualizer_pcm.c visualizer_pcm.h
	$(CC) $(CFLAGS) -std=c11 -c -o $@ $<

.PHONY: check-vis-pcm
check-vis-pcm:
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -pthread -o /tmp/modulez-check-vis-pcm test_visualizer_pcm.c visualizer_pcm.c
	/tmp/modulez-check-vis-pcm

about_tribute.o: about_tribute.c about_tribute.h about_tribute_logo.h
	$(CC) -O2 -Wall -Wextra $(shell pkg-config --cflags gtk+-3.0) -c -o $@ $<

# Isolated GTK check; does not require the player audio engines.
.PHONY: check-about-tribute
check-about-tribute:
	$(CC) -O2 -Wall -Wextra -Werror $(shell pkg-config --cflags gtk+-3.0) \
		-o /tmp/modulez-check-about-tribute test_about_tribute.c \
		$(shell pkg-config --libs gtk+-3.0) -lm
	/tmp/modulez-check-about-tribute

RMF_ENGINE = build/rmf/obj/libneobae.a
RMF_SRC = build/rmf/NeoBAE/neobae/src
$(RMF_ENGINE): packaging/rmf/build-engine.sh
	packaging/rmf/build-engine.sh
rmf_audio.o: rmf_audio.c zx_audio.h $(RMF_ENGINE)
	$(CC) -O2 -DX_PLATFORM=X_DUMMY -I$(RMF_SRC)/BAE_Source/Common -I$(RMF_SRC)/BAE_Source/Platform -c -o $@ $<
rmf_bank.o: rmf_bank.S $(RMF_ENGINE)
	$(CC) -Wa,-I$(RMF_SRC)/banks/patches111 -c -o $@ $<
modulez-rmf-helper: zx_helper.o rmf_audio.o rmf_bank.o $(RMF_ENGINE)
	$(CXX) -o $@ $^ -lm -lpthread
modulez-player xmp-linux xmp-zx-isolated-test xmp-export-test: modulez-rmf-helper

# Headspace album ZIP support
LDLIBS += -larchive
main_export.o main_zx_native.o main.o: headspace_browser.h
main_export.o main_zx_native.o main.o: remote/player.inc remote/network.inc remote/music.inc remote/folder-import.inc remote/qr/qrcodegen.h
remote/qr/qrcodegen.o: remote/qr/qrcodegen.c remote/qr/qrcodegen.h

# Remote audio streaming dependencies.
main_export.o main_zx_native.o main.o: remote/audio-buffer.inc remote/audio-stream.inc

# Modulez TV automatic pairing
main_export.o main_zx_native.o main.o: remote/tv-pairing.inc
