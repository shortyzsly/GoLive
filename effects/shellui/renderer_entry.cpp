/*
 * Common FPS for PS5
 * Copyright (C) 2026 porhe911
 * Modifications Copyright (C) 2026 erickdavestech
 * Changed for GoLive, 2026.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "../wire.h"
#include "renderer.hpp"
#include <cstdio>
#include <unistd.h>

namespace common_fps::ps5::shellui {
void record_stage(const char* stage) noexcept {
    if (FILE* fp = std::fopen(kStagePath, "w")) {
        std::fprintf(fp, "%d %.47s\n", getpid(), stage);
        std::fclose(fp);
    }
}
}

extern "C" __attribute__((noreturn, visibility("default")))
void* elf_main(void*) {
    using namespace common_fps::ps5::shellui;
    record_stage("entry");
    bool ready = false;
    for (int attempt = 0; attempt < 60 && !(ready = initialize_runtime()); ++attempt)
        usleep(1000000);
    /* Returning from this thread can crash the console, so a failure just waits here. */
    if (!ready)
        for (;;)
            usleep(1000000);
    if (FILE* fp = std::fopen(common_fps::kMarkerPath, "w")) {
        std::fprintf(fp, "%d v%d\n", getpid(), FX_VERSION);
        std::fclose(fp);
    }
    record_stage("ready");
    start_threads();
    run_forever();
}
