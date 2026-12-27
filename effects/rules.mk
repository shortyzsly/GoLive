# The effects helper: webcam, overlay and microphone.
.PHONY: webcam-test test-uvc test-effects
PS5_CXX := $(SDK_DIR)/bin/prospero-clang++
SHELLUI := effects/shellui
WEBCAM := effects/webcam
SHELLUI_FLAGS := -std=c++20 -Wall -Wextra -Werror -O2 -march=znver2 -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti -I$(SHELLUI) -Ithird_party/shsrv -Ibuild/gen

build/gen/frames.h: effects/make_frames.py
	@mkdir -p build/gen
	python3 $< $@
# Loaded into the PS5's interface by the helper, so it can't use the payload start-up code.
RENDERER_SRC := $(SHELLUI)/renderer.cpp $(SHELLUI)/renderer_entry.cpp
RENDERER_DEP := $(RENDERER_SRC) $(wildcard $(SHELLUI)/*.hpp) effects/wire.h build/gen/frames.h
build/renderer.elf: $(RENDERER_DEP) effects/check_renderer.py build/sdk/.done
	$(PS5_CXX) $(SHELLUI_FLAGS) -fPIC -fno-zero-initialized-in-bss -fno-threadsafe-statics -fvisibility=hidden -shared -Wl,--shared -nostartfiles -o $@ $(RENDERER_SRC) \
	  -Wl,-z,undefs -Wl,--gc-sections -Wl,-Bsymbolic -Wl,-e,elf_main -Wl,-z,now -Wl,--hash-style=sysv $(PS5_LINK)
	@python3 effects/check_renderer.py $@
build/gen/renderer_elf.h: build/renderer.elf tools/embed.py
	$(EMBED) renderer_elf

HELPER_C := effects/helper.c effects/picture.c $(WEBCAM)/camera.c $(WEBCAM)/uvc.c
HELPER_PS5 := $(WEBCAM)/usbd.c third_party/shsrv/pt.c $(SHELLUI)/stable_elfldr_bridge.c
HELPER_CPP := effects/inject.cpp $(addprefix $(SHELLUI)/,stable_shellui_injector.cpp remote_call.cpp shellui_hook_controller.cpp firmware.cpp)
HELPER_DEP := $(HELPER_C) $(wildcard effects/*.h $(WEBCAM)/*.h $(SHELLUI)/*.hpp third_party/shsrv/* third_party/stb/*)
build/helper.elf: $(HELPER_DEP) $(HELPER_PS5) $(HELPER_CPP) build/gen/renderer_elf.h build/sdk/.done | privacy
	@mkdir -p build/helper
	for f in $(HELPER_C) $(WEBCAM)/usbd.c; do $(PS5_CC) $(PS5_CFLAGS) -fPIC -c $$f -o build/helper/$$(basename $$f .c).o || exit 1; done
	for f in third_party/shsrv/pt.c $(SHELLUI)/stable_elfldr_bridge.c; do $(PS5_CC) -std=gnu17 -O2 -fPIC -Wno-sign-compare -Wno-unused-function -Ithird_party/shsrv -c $$f -o build/helper/$$(basename $$f .c).o || exit 1; done
	$(PS5_CXX) $(SHELLUI_FLAGS) -pthread -o $@ $(HELPER_CPP) $(patsubst %.c,build/helper/%.o,$(notdir $(HELPER_C) $(HELPER_PS5))) $(PS5_LINK)
	$(CHECK_NEEDED)
build/gen/helper_elf.h: build/helper.elf tools/embed.py
	$(EMBED) helper_elf

# A separate page that shows a webcam, for finding out whether one works
WEBCAM_SRC := $(addprefix $(WEBCAM)/,main.c camera.c uvc.c) src/json.c
build/gen/webcam_page.h: $(WEBCAM)/page.html tools/embed.py
	$(EMBED) webcam_page
Go-Live-Webcam-Test.elf: $(WEBCAM_SRC) $(WEBCAM)/usbd.c $(wildcard $(WEBCAM)/*.h) src/json.h build/gen/webcam_page.h build/sdk/.done
	$(PS5_CC) $(PS5_CFLAGS) -Ibuild/gen -o $@ $(WEBCAM_SRC) $(WEBCAM)/usbd.c $(PS5_LINK)
	$(CHECK_NEEDED)
webcam-test: Go-Live-Webcam-Test.elf

build/host/webcam: $(WEBCAM_SRC) effects/tests/fake_usb.c $(wildcard $(WEBCAM)/*.h) build/gen/webcam_page.h
	@mkdir -p build/host
	@$(HOST_CC) -Ibuild/gen -I$(WEBCAM) -o $@ $(WEBCAM_SRC) effects/tests/fake_usb.c

# The real helper and renderer, on a pretend PS5
FX_TEST := -DFX_MAIN_PORT=19482 -DFX_RENDERER_PORT=19483 -DFX_MIC_PORT=19484
build/host/helper: $(HELPER_DEP) effects/tests/fake_usb.c effects/tests/fake_console.c
	@mkdir -p build/host
	@$(HOST_CC) $(FX_TEST) -DFX_SETTLE=1 -I$(WEBCAM) -o $@ $(HELPER_C) effects/tests/fake_usb.c effects/tests/fake_console.c
build/host/interface: $(RENDERER_DEP) effects/tests/fake_interface.cpp
	@mkdir -p build/host
	@clang++ -std=c++20 -Wall -Wextra -Wno-unused-function -Wno-unneeded-internal-declaration -Wno-unused-variable -g -O1 -fsanitize=address,undefined -pthread $(FX_TEST) -DGOLIVE_TEST \
	  -Dgolive_test_record -I$(SHELLUI) -Ibuild/gen -o $@ $(SHELLUI)/renderer.cpp effects/tests/fake_interface.cpp
test-uvc: build/host/webcam
	@python3 -W ignore::ResourceWarning -m unittest -q effects/tests/test_webcam.py > build/host/$@.log 2>&1 || { tail -40 build/host/$@.log; exit 1; }; echo "webcam: ok"
test-effects: build/host/helper build/host/interface
	@python3 -W ignore::ResourceWarning -m unittest -q effects/tests/test_effects.py > build/host/$@.log 2>&1 || { tail -60 build/host/$@.log; exit 1; }; echo "effects: ok"
