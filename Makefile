# GoLive build. `make` builds golive.elf, `make -j6 test` runs the Mac tests.
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
.PHONY: all test clean deploy deps privacy
.PRECIOUS: build/host/%

export LLVM_CONFIG ?= /opt/homebrew/opt/llvm/bin/llvm-config
# Relative paths only: make cannot handle spaces in the project folder's path.
SDK_DIR := build/sdk/ps5-payload-sdk
PS5_CC  := $(SDK_DIR)/bin/prospero-clang
MBED    := build/mbedtls-3.6.8
CA      := build/dl/cacert.pem
QR      := third_party/qrcodegen

deps: build/sdk/.done build/mbed-host/.done build/mbed-ps5/.done $(CA)

privacy:
	@python3 tools/check_privacy.py src && python3 tools/check_privacy.py effects

# Pinned downloads
build/dl/sdk.zip:
	python3 tools/fetch.py https://github.com/ps5-payload-dev/sdk/releases/download/v0.50/ps5-payload-sdk.zip 2993a69e52fea04a32bf1753318fc60b3f918ab635bdf946870e7d1849557bb2 $@
build/dl/mbedtls.tar.bz2:
	python3 tools/fetch.py https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2 bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b $@
$(CA):
	python3 tools/fetch.py https://curl.se/ca/cacert.pem e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12 $@

build/sdk/.done: build/dl/sdk.zip
	rm -rf build/sdk && mkdir -p build/sdk && unzip -q $< -d build/sdk && touch $@
$(MBED)/.done: build/dl/mbedtls.tar.bz2
	rm -rf $(MBED) && tar -xjf $< -C build && touch $@

# mbedTLS, once for the Mac tests and once for the PS5
build/mbed-host/.done: $(MBED)/.done
	mkdir -p build/mbed-host && cd build/mbed-host && ls ../mbedtls-3.6.8/library/*.c | xargs -P4 -n8 clang -O1 -g -c -I../mbedtls-3.6.8/include -I../mbedtls-3.6.8/library
	ar rcs build/mbed-host/libmbed.a build/mbed-host/*.o && touch $@
build/mbed-ps5/.done: $(MBED)/.done build/sdk/.done
	mkdir -p build/mbed-ps5 && cd build/mbed-ps5 && ls ../mbedtls-3.6.8/library/*.c | xargs -P4 -n8 ../../$(PS5_CC) -O2 -c -I../mbedtls-3.6.8/include -I../mbedtls-3.6.8/library
	$(SDK_DIR)/bin/prospero-ar rcs build/mbed-ps5/libmbed.a build/mbed-ps5/*.o && touch $@

all: golive.elf
# --script with a relative path: the SDK's own default breaks on spaces.
PS5_CFLAGS := -std=gnu11 -Wall -Wextra -Werror -O2 -pthread
PS5_LINK   := -Wl,--script,$(SDK_DIR)/ldscripts/elf_x86_64.x
CHECK_NEEDED = @python3 tools/check_needed.py $(dir $(LLVM_CONFIG))llvm-readelf $@
CAPTURE_SRC := src/capture_main.c src/avcap.c src/audio.c src/flv.c src/link.c src/layout.c src/mic.c
build/capture.elf: $(CAPTURE_SRC) $(wildcard src/*.h) build/sdk/.done | privacy
	$(PS5_CC) $(PS5_CFLAGS) -o $@ $(CAPTURE_SRC) $(PS5_LINK)
	$(CHECK_NEEDED)

# Files built into golive.elf
EMBED = python3 tools/embed.py $< $@
build/gen/ca.h: $(CA) tools/embed.py
	$(EMBED) ca_pem
build/gen/%_page.h: web/%.html tools/embed.py
	$(EMBED) $*_page
build/gen/param.h: assets/param.json tools/embed.py
	$(EMBED) param_json
build/gen/icon.h: assets/icon0.png tools/embed.py
	$(EMBED) icon_png
build/gen/capture_elf.h: build/capture.elf tools/embed.py
	$(EMBED) capture_elf
PAGES := build/gen/app_page.h build/gen/key_page.h
TILE  := build/gen/param.h build/gen/icon.h

MAIN_SRC := src/main.c src/install.c src/web.c src/session.c src/accounts.c src/rtmp.c src/https.c src/tls.c \
            src/effects.c src/store.c src/vault.c src/json.c src/link.c $(QR)/qrcodegen.c
MAIN_DEP := $(MAIN_SRC) $(wildcard src/*.h) build/gen/ca.h $(PAGES) $(TILE) build/gen/capture_elf.h build/gen/helper_elf.h effects/wire.h
MAIN_INC := -Ibuild/gen -I$(QR) -I$(MBED)/include
golive.elf: $(MAIN_DEP) build/mbed-ps5/.done | privacy
	$(PS5_CC) $(PS5_CFLAGS) $(MAIN_INC) -o $@ $(MAIN_SRC) build/mbed-ps5/libmbed.a $(PS5_LINK)
	$(CHECK_NEEDED)
build/host/golive: $(MAIN_DEP) build/mbed-host/.done
	@mkdir -p build/host
	@$(HOST_CC) -DGOLIVE_TEST -DLINK_PORT=19472 -DFX_MAIN_PORT=19492 -DFX_RENDERER_PORT=19493 -DFX_MIC_PORT=19494 $(MAIN_INC) -o $@ $(MAIN_SRC) build/mbed-host/libmbed.a

# Mac tests. Each writes to its own file, so `make -j6 test` is safe.
HOST_CC := clang -std=gnu11 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -pthread
UNIT := mic layout link flv avcap audio capture_main store json rtmp session install
test: privacy test-privacy $(UNIT:%=test-%) test-net test-accounts test-web test-e2e test-uvc test-effects
test-capture: test-link test-flv test-avcap test-audio test-capture_main

build/host/%: tests/test_%.c $(wildcard src/*.[ch])
	@mkdir -p build/host
	@$(HOST_CC) -o $@ $< $(SRC_$*) $(LIBS_$*)
$(UNIT:%=test-%): test-%: build/host/%
	@./$< > $<.log 2>&1 || { tail -20 $<.log; echo "FAILED: $*"; exit 1; }; tail -1 $<.log
SRC_mic := src/mic.c
SRC_layout := src/layout.c
SRC_link := src/link.c
SRC_flv := src/flv.c
VAULT := src/vault.c -I$(MBED)/include build/mbed-host/libmbed.a
SRC_store := src/store.c $(VAULT)
SRC_json := src/json.c
SRC_rtmp := src/rtmp.c
SRC_session := src/link.c src/store.c $(VAULT)
build/host/store build/host/session: build/mbed-host/.done
SRC_capture_main := src/link.c src/flv.c src/mic.c
SRC_install := src/install.c src/json.c -Ibuild/gen
build/host/install: $(TILE)

# GOLIVE_TEST lets the tests swap in a local server and its certificate authority.
HOST_NET := -DGOLIVE_TEST -Ibuild/gen -I$(MBED)/include src/tls.c src/https.c src/rtmp.c src/json.c build/mbed-host/libmbed.a
build/host/net_cli: tests/net_cli.c $(wildcard src/*.[ch]) build/gen/ca.h build/mbed-host/.done
	@mkdir -p build/host
	@$(HOST_CC) -o $@ $< $(HOST_NET)
build/host/accounts_cli: tests/accounts_cli.c $(wildcard src/*.[ch]) build/gen/ca.h build/mbed-host/.done
	@mkdir -p build/host
	@$(HOST_CC) -o $@ $< src/accounts.c src/store.c src/vault.c $(HOST_NET)
build/host/web_cli: tests/web_cli.c $(wildcard src/*.[ch]) $(PAGES) build/mbed-host/.done
	@mkdir -p build/host
	@$(HOST_CC) -DGOLIVE_TEST -Ibuild/gen -I$(QR) -o $@ $< src/web.c src/store.c src/json.c $(QR)/qrcodegen.c $(VAULT)
build/host/store_cli: tests/store_cli.c src/store.c src/store.h src/vault.c src/vault.h build/mbed-host/.done
	@mkdir -p build/host
	@$(HOST_CC) -o $@ $< $(VAULT)
test-net: build/host/net_cli
test-accounts: build/host/accounts_cli build/host/store_cli
test-web: build/host/web_cli build/host/store_cli
test-e2e: build/host/golive
test-net test-accounts test-web test-e2e:
	@python3 -W ignore::ResourceWarning -m unittest -q tests.$(@:test-%=test_%) > build/host/$@.log 2>&1 || { tail -40 build/host/$@.log; exit 1; }; echo "$(@:test-%=%): ok"

test-privacy:
	@python3 -m unittest -q tests.test_privacy_check 2>&1 | tail -1 | grep OK

deploy: golive.elf
	python3 tools/deploy.py $(PS5_HOST) 9021 $<

include effects/rules.mk

clean:
	rm -rf golive.elf build/gen build/host build/capture.elf
