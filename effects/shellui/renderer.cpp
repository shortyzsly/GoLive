/*
 * Common FPS for PS5
 * Copyright (C) 2026 porhe911
 * Modifications Copyright (C) 2026 khalifa007 (SimpleFPS)
 * Modifications Copyright (C) 2026 erickdavestech
 * Changed for GoLive, 2026: draws a live picture and its frame, and reads the
 * microphone. Making pictures from memory follows ps5-mono-overlay by xCENTx.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Runs inside the PS5's own interface (SceShellUI). It never touches the game.
 */

#include "renderer.hpp"
#include "shellui_hook_protocol.hpp"
#include "../wire.h"

#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef GOLIVE_TEST
extern "C" const std::uint64_t test_calls[];
const char* test_folder();
#endif

namespace common_fps::ps5::shellui {

namespace {

struct MonoDomain;
struct MonoThread;
struct MonoAssembly;
struct MonoImage;
struct MonoClass;
struct MonoMethod;
struct MonoProperty;
struct MonoObject;
struct MonoString;

using mono_get_root_domain_t = MonoDomain* (*)();
using mono_domain_get_t = MonoDomain* (*)();
using mono_thread_attach_t = MonoThread* (*)(MonoDomain*);
using mono_domain_assembly_open_t = MonoAssembly* (*)(MonoDomain*, const char*);
using mono_assembly_get_image_t = MonoImage* (*)(MonoAssembly*);
using mono_class_from_name_t = MonoClass* (*)(MonoImage*, const char*, const char*);
using mono_class_get_method_from_name_t = MonoMethod* (*)(MonoClass*, const char*, int);
using mono_class_get_property_from_name_t = MonoProperty* (*)(MonoClass*, const char*);
using mono_property_get_get_method_t = MonoMethod* (*)(MonoProperty*);
using mono_property_get_set_method_t = MonoMethod* (*)(MonoProperty*);
using mono_runtime_invoke_t = MonoObject* (*)(MonoMethod*, void*, void**, MonoObject**);
using mono_string_new_t = MonoString* (*)(MonoDomain*, const char*);
using mono_object_new_t = MonoObject* (*)(MonoDomain*, MonoClass*);
using mono_runtime_object_init_t = void (*)(MonoObject*);
using mono_object_unbox_t = void* (*)(MonoObject*);
using mono_compile_method_t = void* (*)(MonoMethod*);
using mono_gchandle_new_t = std::uint32_t (*)(MonoObject*, int);
using mono_gchandle_get_target_t = MonoObject* (*)(std::uint32_t);
using mono_gchandle_free_t = void (*)(std::uint32_t);

struct MonoArray;
struct MonoType;
struct MonoMethodSignature;

extern "C" {
MonoMethod* mono_class_get_methods(MonoClass*, void**);
const char* mono_method_get_name(MonoMethod*);
MonoMethodSignature* mono_method_signature(MonoMethod*);
unsigned mono_signature_get_param_count(MonoMethodSignature*);
MonoType* mono_signature_get_params(MonoMethodSignature*, void**);
int mono_type_get_type(MonoType*);
char* mono_type_get_name(MonoType*);
void mono_free(void*);
MonoClass* mono_get_byte_class();
MonoArray* mono_array_new(MonoDomain*, MonoClass*, std::uintptr_t);
char* mono_array_addr_with_size(MonoArray*, int, std::uintptr_t);
MonoDomain* mono_get_root_domain();
MonoDomain* mono_domain_get();
MonoThread* mono_thread_attach(MonoDomain*);
MonoAssembly* mono_domain_assembly_open(MonoDomain*, const char*);
MonoImage* mono_assembly_get_image(MonoAssembly*);
MonoClass* mono_class_from_name(MonoImage*, const char*, const char*);
MonoMethod* mono_class_get_method_from_name(MonoClass*, const char*, int);
MonoProperty* mono_class_get_property_from_name(MonoClass*, const char*);
MonoMethod* mono_property_get_get_method(MonoProperty*);
MonoMethod* mono_property_get_set_method(MonoProperty*);
MonoObject* mono_runtime_invoke(MonoMethod*, void*, void**, MonoObject**);
MonoString* mono_string_new(MonoDomain*, const char*);
MonoObject* mono_object_new(MonoDomain*, MonoClass*);
void mono_runtime_object_init(MonoObject*);
void* mono_object_unbox(MonoObject*);
void* mono_compile_method(MonoMethod*);
std::uint32_t mono_gchandle_new(MonoObject*, int);
MonoObject* mono_gchandle_get_target(std::uint32_t);
void mono_gchandle_free(std::uint32_t);
}

mono_get_root_domain_t mono_get_root_domain_ = mono_get_root_domain;
mono_domain_get_t mono_domain_get_ = mono_domain_get;
mono_thread_attach_t mono_thread_attach_ = mono_thread_attach;
mono_domain_assembly_open_t mono_domain_assembly_open_ =
    mono_domain_assembly_open;
mono_assembly_get_image_t mono_assembly_get_image_ = mono_assembly_get_image;
mono_class_from_name_t mono_class_from_name_ = mono_class_from_name;
mono_class_get_method_from_name_t mono_class_get_method_from_name_ =
    mono_class_get_method_from_name;
mono_class_get_property_from_name_t mono_class_get_property_from_name_ =
    mono_class_get_property_from_name;
mono_property_get_get_method_t mono_property_get_get_method_ =
    mono_property_get_get_method;
mono_property_get_set_method_t mono_property_get_set_method_ =
    mono_property_get_set_method;
mono_runtime_invoke_t mono_runtime_invoke_ = mono_runtime_invoke;
mono_string_new_t mono_string_new_ = mono_string_new;
mono_object_new_t mono_object_new_ = mono_object_new;
mono_runtime_object_init_t mono_runtime_object_init_ =
    mono_runtime_object_init;
mono_object_unbox_t mono_object_unbox_ = mono_object_unbox;
mono_compile_method_t mono_compile_method_ = mono_compile_method;
mono_gchandle_new_t mono_gchandle_new_ = mono_gchandle_new;
mono_gchandle_get_target_t mono_gchandle_get_target_ =
    mono_gchandle_get_target;
mono_gchandle_free_t mono_gchandle_free_ = mono_gchandle_free;

MonoDomain* g_domain{};
MonoImage* g_pui_image{};
std::uint32_t g_game_scene_handle{};
enum { kPicture, kEdges, kWidgets = kEdges + 4 }; /* drawn in this order */
std::uint32_t g_widgets[kWidgets]{};
MonoMethod* g_find_scene_method{};
bool g_background_render_mode = false;
unsigned g_built = 0; /* kCamera and kFrame, as drawn now */
fx_look g_built_look{};
int g_build_failures = 0;

using application_update_t = void (*)(MonoObject*);
application_update_t g_application_update_original{};
bool g_hook_install_confirmed = false;
bool g_hook_attempted = false;
std::atomic_bool g_runtime_ready{false};

constexpr const char* kPuiDll =
    "/system_ex/common_ex/lib/Sce.PlayStation.PUI.dll";
constexpr const char* kAppSystemDll =
    "/system_ex/common_ex/lib/Sce.Vsh.ShellUI.AppSystem.dll";
constexpr const char* kCoreDll =
    "/system_ex/common_ex/lib/Sce.PlayStation.Core.dll";

extern "C" __attribute__((naked, noinline, used, aligned(16)))
void commonfps_update_trampoline() {
    __asm__ volatile(
        ".rept 128\n"
        "nop\n"
        ".endr\n"
        "ret\n");
}

void application_update_hook(MonoObject* instance);

constexpr std::size_t kAbsoluteJumpSize = 14;
constexpr std::size_t kAtomicPatchSize = 16;
constexpr std::size_t kTrampolineCapacity = 128;

void encode_absolute_jump(
    std::uint8_t* output,
    const void* destination) noexcept {

    static constexpr std::uint8_t kPrefix[6] = {
        0xff, 0x25, 0x00, 0x00, 0x00, 0x00,
    };
    std::memcpy(output, kPrefix, sizeof(kPrefix));
    const std::uint64_t target =
        reinterpret_cast<std::uint64_t>(destination);
    std::memcpy(output + sizeof(kPrefix), &target, sizeof(target));
}

bool prepare_trampoline(
    const std::uint8_t* original,
    std::size_t original_size,
    const void* continuation) noexcept {

    if (!original || original_size == 0 ||
        original_size + (continuation ? kAbsoluteJumpSize : 0) >
            kTrampolineCapacity) {
        return false;
    }

    auto* trampoline = reinterpret_cast<std::uint8_t*>(
        &commonfps_update_trampoline);
    std::memcpy(trampoline, original, original_size);
    std::size_t written = original_size;
    if (continuation) {
        encode_absolute_jump(trampoline + written, continuation);
        written += kAbsoluteJumpSize;
    }

    __builtin___clear_cache(
        reinterpret_cast<char*>(trampoline),
        reinterpret_cast<char*>(trampoline + written));
    return true;
}

std::size_t decode_relocatable_instruction(
    const std::uint8_t* code,
    std::size_t available) noexcept {

    if (!code || available == 0)
        return 0;

    std::size_t cursor = 0;
    bool rex_w = false;
    bool operand16 = false;

    while (cursor < available) {
        const std::uint8_t byte = code[cursor];
        if (byte == 0x66) {
            operand16 = true;
            ++cursor;
            continue;
        }
        if (byte == 0x67) {

            return 0;
        }
        if (byte == 0xf0 || byte == 0xf2 || byte == 0xf3 ||
            byte == 0x2e || byte == 0x36 || byte == 0x3e ||
            byte == 0x26 || byte == 0x64 || byte == 0x65) {
            ++cursor;
            continue;
        }
        if (byte >= 0x40 && byte <= 0x4f) {
            rex_w = (byte & 0x08U) != 0;
            ++cursor;
            continue;
        }
        break;
    }

    if (cursor >= available)
        return 0;

    const std::uint8_t opcode = code[cursor++];

    if ((opcode >= 0x50 && opcode <= 0x5f) || opcode == 0x90)
        return cursor;

    if (opcode == 0x68) {
        const std::size_t immediate = operand16 ? 2U : 4U;
        return cursor + immediate <= available
            ? cursor + immediate
            : 0;
    }
    if (opcode == 0x6a)
        return cursor + 1U <= available ? cursor + 1U : 0;

    if (opcode >= 0xb8 && opcode <= 0xbf) {
        const std::size_t immediate = rex_w ? 8U : (operand16 ? 2U : 4U);
        return cursor + immediate <= available
            ? cursor + immediate
            : 0;
    }

    if (opcode == 0xe8 || opcode == 0xe9 || opcode == 0xeb ||
        (opcode >= 0x70 && opcode <= 0x7f) ||
        (opcode >= 0xe0 && opcode <= 0xe3)) {
        return 0;
    }

    std::size_t immediate = 0;
    bool has_modrm = false;

    switch (opcode) {
    case 0x01: case 0x03: case 0x09: case 0x0b:
    case 0x21: case 0x23: case 0x29: case 0x2b:
    case 0x31: case 0x33: case 0x39: case 0x3b:
    case 0x63: case 0x85: case 0x87: case 0x89:
    case 0x8b: case 0x8d:
        has_modrm = true;
        break;
    case 0x80: case 0x82: case 0x83: case 0xc6:
        has_modrm = true;
        immediate = 1;
        break;
    case 0x81: case 0xc7:
        has_modrm = true;
        immediate = operand16 ? 2U : 4U;
        break;
    case 0x0f: {
        if (cursor >= available)
            return 0;
        const std::uint8_t second = code[cursor++];
        if (second >= 0x80 && second <= 0x8f)
            return 0;
        if (second == 0x1e || second == 0x1f ||
            second == 0xb6 || second == 0xb7 ||
            second == 0xbe || second == 0xbf) {
            has_modrm = true;
            break;
        }
        return 0;
    }
    default:
        return 0;
    }

    if (!has_modrm || cursor >= available)
        return 0;

    const std::uint8_t modrm = code[cursor++];
    const std::uint8_t mod = static_cast<std::uint8_t>(modrm >> 6);
    const std::uint8_t rm = static_cast<std::uint8_t>(modrm & 7U);

    if (mod != 3 && rm == 4) {
        if (cursor >= available)
            return 0;
        const std::uint8_t sib = code[cursor++];
        const std::uint8_t base = static_cast<std::uint8_t>(sib & 7U);
        if (mod == 0 && base == 5) {
            if (cursor + 4U > available)
                return 0;
            cursor += 4U;
        }
    } else if (mod == 0 && rm == 5) {

        return 0;
    }

    if (mod == 1) {
        if (cursor + 1U > available)
            return 0;
        cursor += 1U;
    } else if (mod == 2) {
        if (cursor + 4U > available)
            return 0;
        cursor += 4U;
    }

    if (cursor + immediate > available)
        return 0;
    return cursor + immediate;
}

std::size_t native_patch_length(
    const std::uint8_t* code) noexcept {

    std::size_t length = 0;
    while (length < kAbsoluteJumpSize) {
        const std::size_t decoded = decode_relocatable_instruction(
            code + length,
            kAtomicPatchSize - length);
        if (decoded == 0)
            return 0;
        length += decoded;
    }

    return length <= kAtomicPatchSize ? length : 0;
}

template <typename T>
bool write_exact_file(
    const char* path,
    const T& value) noexcept {

    FILE* fp = std::fopen(path, "wb");
    if (!fp)
        return false;

    const bool complete =
        std::fwrite(&value, 1, sizeof(value), fp) == sizeof(value) &&
        std::fflush(fp) == 0;
    const bool closed = std::fclose(fp) == 0;
    return complete && closed;
}

template <typename T>
bool read_exact_file(const char* path, T& value) noexcept {
    FILE* fp = std::fopen(path, "rb");
    if (!fp)
        return false;

    const std::size_t count = std::fread(&value, 1, sizeof(value), fp);
    std::fclose(fp);
    return count == sizeof(value);
}

bool publish_hook_request(
    std::uint8_t* method,
    const std::array<std::uint8_t, kAtomicPatchSize>& expected,
    const std::array<std::uint8_t, kAtomicPatchSize>& desired,
    std::size_t displaced_size,
    application_update_t original_call,
    std::uint64_t& nonce) noexcept {

    ShellUiHookRequest request{};
    request.pid = getpid();
    request.method_address =
        reinterpret_cast<std::uint64_t>(method);
    request.hook_address =
        reinterpret_cast<std::uint64_t>(&application_update_hook);
    request.original_call_address =
        reinterpret_cast<std::uint64_t>(original_call);
    request.displaced_size = static_cast<std::uint32_t>(displaced_size);
    std::memcpy(request.expected, expected.data(), expected.size());
    std::memcpy(request.desired, desired.data(), desired.size());
    request.nonce = request.method_address ^ request.hook_address ^
        request.original_call_address ^
        (static_cast<std::uint64_t>(request.pid) << 32U) ^
        0x8d4f23a76c19e502ULL;
    if (request.nonce == 0)
        request.nonce = 1;
    request.checksum = shellui_hook_request_checksum(request);
    nonce = request.nonce;

    return write_exact_file(
        kShellUiHookRequestPath,
        request);
}

bool wait_for_native_hook_ack(
    pid_t pid,
    std::uint64_t nonce,
    ShellUiHookAck& ack) noexcept;

void log_line(const char* fmt, ...);
MonoImage* open_image(const char* path);

bool probe_hook_bytes(
    std::uint8_t* method,
    std::array<std::uint8_t, kAtomicPatchSize>& expected) noexcept {

    const std::array<std::uint8_t, kAtomicPatchSize> empty{};
    std::uint64_t nonce = 0;
    record_stage("hook_probe_request");
    if (!publish_hook_request(
            method,
            empty,
            empty,
            0,
            nullptr,
            nonce)) {
        log_line(
            "Application.Update probe publish failed method=%p",
            static_cast<void*>(method));
        return false;
    }

    ShellUiHookAck ack{};
    record_stage("hook_probe_ack_wait");
    if (!wait_for_native_hook_ack(getpid(), nonce, ack)) {
        log_line(
            "Application.Update probe timeout method=%p nonce=0x%llx",
            static_cast<void*>(method),
            static_cast<unsigned long long>(nonce));
        return false;
    }

    if (ack.phase != static_cast<std::uint8_t>(ShellUiHookAckPhase::Probe) ||
        ack.status != static_cast<std::int32_t>(ShellUiHookStatus::Success) ||
        ack.verified == 0 || ack.detached == 0 || ack.auth_restored == 0) {
        log_line(
            "Application.Update probe failed method=%p status=%d "
            "read_rc=%d verified=%u detached=%u auth_restored=%u phase=%u",
            static_cast<void*>(method),
            ack.status,
            ack.read_rc,
            static_cast<unsigned>(ack.verified),
            static_cast<unsigned>(ack.detached),
            static_cast<unsigned>(ack.auth_restored),
            static_cast<unsigned>(ack.phase));
        return false;
    }

    std::memcpy(expected.data(), ack.observed, expected.size());
    return true;
}

bool wait_for_native_hook_ack(
    pid_t pid,
    std::uint64_t nonce,
    ShellUiHookAck& ack) noexcept {

    for (int attempt = 0; attempt < 1000; ++attempt) {
        ShellUiHookAck candidate{};
        if (read_exact_file(kShellUiHookAckPath, candidate) &&
            candidate.magic == kShellUiHookAckMagic &&
            candidate.version == kShellUiHookProtocolVersion &&
            candidate.pid == pid &&
            candidate.nonce == nonce &&
            candidate.checksum == shellui_hook_ack_checksum(candidate)) {
            ack = candidate;
            return true;
        }
        usleep(20000);
    }
    return false;
}

enum class MainThreadGuardResult {
    Installed,
    Unsupported,
    Failed,
};

bool publish_main_thread_guard_request(
    std::uint8_t* method,
    const std::array<std::uint8_t, kAtomicPatchSize>& expected,
    std::uint64_t& nonce) noexcept {

    ShellUiHookRequest request{};
    request.pid = getpid();
    request.method_address = reinterpret_cast<std::uint64_t>(method);
    request.hook_address = request.method_address;
    request.original_call_address = 0;
    request.displaced_size = 1;
    std::memcpy(request.expected, expected.data(), expected.size());
    std::memcpy(request.desired, expected.data(), expected.size());
    request.desired[0] = 0xc3;
    request.nonce = request.method_address ^
        (static_cast<std::uint64_t>(request.pid) << 32U) ^
        0x6d9bc2f1a54837e0ULL;
    if (request.nonce == 0)
        request.nonce = 1;
    request.checksum = shellui_hook_request_checksum(request);
    nonce = request.nonce;
    return write_exact_file(kShellUiHookRequestPath, request);
}

MainThreadGuardResult install_main_thread_guard() {
    record_stage("legacy_guard_lookup");

    MonoImage* core = open_image(kCoreDll);
    if (!core) {
        log_line("legacy guard: core image unavailable");
        return MainThreadGuardResult::Failed;
    }

    MonoClass* diagnostics = mono_class_from_name_(
        core,
        "Sce.PlayStation.Core.Runtime",
        "Diagnostics");
    MonoMethod* check = diagnostics
        ? mono_class_get_method_from_name_(
              diagnostics,
              "CheckRunningOnMainThread",
              0)
        : nullptr;
    if (!check) {
        log_line("legacy guard: CheckRunningOnMainThread unavailable");
        return MainThreadGuardResult::Failed;
    }

    record_stage("legacy_guard_compile");
    auto* address = static_cast<std::uint8_t*>(mono_compile_method_(check));
    if (!address) {
        log_line("legacy guard: compile failed");
        return MainThreadGuardResult::Failed;
    }

    std::array<std::uint8_t, kAtomicPatchSize> expected{};
    record_stage("legacy_guard_probe");
    if (!probe_hook_bytes(address, expected)) {
        log_line("legacy guard: probe failed method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Failed;
    }

    if (expected[0] == 0xc3) {
        log_line("legacy guard already disabled method=%p",
                 static_cast<void*>(address));
        record_stage("legacy_guard_ready");
        return MainThreadGuardResult::Installed;
    }

    std::uint64_t nonce = 0;
    record_stage("legacy_guard_request");
    if (!publish_main_thread_guard_request(address, expected, nonce)) {
        log_line("legacy guard: request publish failed method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Failed;
    }

    ShellUiHookAck ack{};
    record_stage("legacy_guard_ack_wait");
    if (!wait_for_native_hook_ack(getpid(), nonce, ack)) {
        log_line("legacy guard: request timeout method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Failed;
    }

    if (ack.status ==
        static_cast<std::int32_t>(ShellUiHookStatus::UnsupportedFirmware)) {
        log_line("legacy guard unsupported by controller method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Unsupported;
    }

    if (ack.phase != static_cast<std::uint8_t>(
            ShellUiHookAckPhase::MainThreadGuard) ||
        ack.status != static_cast<std::int32_t>(ShellUiHookStatus::Success) ||
        ack.verified == 0 || ack.detached == 0 || ack.auth_restored == 0) {
        log_line(
            "legacy guard failed method=%p status=%d read_rc=%d write_rc=%d "
            "verified=%u restored=%u detached=%u auth_restored=%u phase=%u",
            static_cast<void*>(address),
            ack.status,
            ack.read_rc,
            ack.write_rc,
            static_cast<unsigned>(ack.verified),
            static_cast<unsigned>(ack.restored),
            static_cast<unsigned>(ack.detached),
            static_cast<unsigned>(ack.auth_restored),
            static_cast<unsigned>(ack.phase));
        return MainThreadGuardResult::Failed;
    }

    log_line(
        "legacy main-thread guard online method=%p stopped_patch=1 "
        "bytes_changed=1 verified=1",
        static_cast<void*>(address));
    record_stage("legacy_guard_ready");
    return MainThreadGuardResult::Installed;
}

constexpr const char* kRendererLog = "/system_tmp/golive_effects.log";
constexpr long kRendererLogCap = 12 * 1024;

void log_line(const char* fmt, ...) {
    FILE* fp = std::fopen(kRendererLog, "a");
    if (!fp)
        return;
    if (std::fseek(fp, 0, SEEK_END) == 0 && std::ftell(fp) > kRendererLogCap) {
        fp = std::freopen(kRendererLog, "w", fp);
        if (!fp)
            return;
    }

    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(fp, fmt, ap);
    va_end(ap);
    std::fputc('\n', fp);
    std::fclose(fp);
}

MonoImage* open_image(const char* path) {
    if (!g_domain || !mono_domain_assembly_open_ || !mono_assembly_get_image_)
        return nullptr;

    MonoAssembly* assembly = mono_domain_assembly_open_(g_domain, path);
    return assembly ? mono_assembly_get_image_(assembly) : nullptr;
}

MonoObject* invoke(
    MonoMethod* method,
    MonoObject* instance,
    void** args = nullptr) {

    if (!method || !mono_runtime_invoke_)
        return nullptr;

    MonoObject* exception = nullptr;
    MonoObject* result = mono_runtime_invoke_(
        method,
        instance,
        args,
        &exception);

    return exception ? nullptr : result;
}

MonoMethod* property_getter(MonoClass* klass, const char* name) {
    if (!klass)
        return nullptr;
    MonoProperty* property =
        mono_class_get_property_from_name_(klass, name);
    return property ? mono_property_get_get_method_(property) : nullptr;
}

MonoMethod* property_setter(MonoClass* klass, const char* name) {
    if (!klass)
        return nullptr;
    MonoProperty* property =
        mono_class_get_property_from_name_(klass, name);
    return property ? mono_property_get_set_method_(property) : nullptr;
}

MonoObject* managed_target(std::uint32_t handle) {
    return handle != 0 && mono_gchandle_get_target_
        ? mono_gchandle_get_target_(handle)
        : nullptr;
}

bool replace_managed_handle(
    std::uint32_t& handle,
    MonoObject* object) {

    if (!object || !mono_gchandle_new_ || !mono_gchandle_get_target_)
        return false;

    if (handle != 0 && managed_target(handle) == object)
        return true;

    if (handle != 0 && mono_gchandle_free_)
        mono_gchandle_free_(handle);

    handle = mono_gchandle_new_(object, 1);
    return handle != 0 && managed_target(handle) == object;
}

void release_managed_handle(std::uint32_t& handle) {
    if (handle != 0 && mono_gchandle_free_)
        mono_gchandle_free_(handle);
    handle = 0;
}

MonoObject* get_root_widget() {
    MonoObject* game_scene = managed_target(g_game_scene_handle);
    if (!game_scene)
        return nullptr;

    static MonoMethod* getter = nullptr;
    if (!getter) {
        MonoClass* scene = mono_class_from_name_(
            g_pui_image,
            "Sce.PlayStation.PUI.UI2",
            "Scene");
        getter = property_getter(scene, "RootWidget");
    }
    return getter ? invoke(getter, game_scene) : nullptr;
}

template <typename T>
bool set_property_direct(MonoClass* klass, MonoObject* instance, const char* name, T value);

/* Takes a widget off the screen. RemoveChild left it there on a real console,
 * so it is hidden first and then removed: either one is enough. */
void take_down(std::uint32_t& handle) {
    if (handle == 0)
        return;
    MonoClass* klass = mono_class_from_name_(g_pui_image, "Sce.PlayStation.PUI.UI2", "Widget");
    MonoObject* widget = managed_target(handle);
    if (klass && widget) {
        const bool hidden = set_property_direct(klass, widget, "Visible", false);
        MonoMethod* remove = mono_class_get_method_from_name_(klass, "RemoveFromParent", 0);
        MonoObject* exception = nullptr;
        if (remove)
            mono_runtime_invoke_(remove, widget, nullptr, &exception);
        if (!hidden || !remove || exception)
            log_line("take down hidden=%d removed=%d", hidden ? 1 : 0, remove && !exception ? 1 : 0);
    }
    release_managed_handle(handle);
}

void release_widgets() {
    for (auto& handle : g_widgets)
        take_down(handle);
    g_built = 0;
    g_build_failures = 0;
}

bool refresh_game_scene() {
    if (!g_domain || !g_find_scene_method || !mono_string_new_)
        return false;

    static std::uint32_t game_path_handle = 0;
    MonoString* game_path = reinterpret_cast<MonoString*>(managed_target(game_path_handle));
    if (!game_path) {
        MonoDomain* active_domain = mono_domain_get_();
        game_path = mono_string_new_(active_domain ? active_domain : g_domain, "Game");
        if (game_path && mono_gchandle_new_)
            game_path_handle = mono_gchandle_new_(reinterpret_cast<MonoObject*>(game_path), 1);
    }
    if (!game_path)
        return false;
    void* find_args[1] = {game_path};
    MonoObject* game_scene = invoke(
        g_find_scene_method, nullptr, find_args);
    if (!game_scene)
        return false;

    if (managed_target(g_game_scene_handle) != game_scene) {
        release_widgets();
        if (!replace_managed_handle(g_game_scene_handle, game_scene))
            return false;
        log_line(
            "Game ContainerScene refreshed scene=%p handle=%u mode=%s",
            static_cast<void*>(game_scene),
            g_game_scene_handle,
            g_background_render_mode ? "legacy-background" : "update-hook");
    }
    return true;
}

template <typename T>
bool set_property_direct(
    MonoClass* klass,
    MonoObject* instance,
    const char* name,
    T value) {

    MonoMethod* setter = property_setter(klass, name);
    if (!setter)
        return false;

    void* thunk = mono_compile_method_(setter);
    if (!thunk)
        return false;

    auto fn = reinterpret_cast<void (*)(MonoObject*, T)>(thunk);
    fn(instance, value);
    return true;
}

bool set_property_object(
    MonoClass* klass,
    MonoObject* instance,
    const char* name,
    MonoObject* value) {

    MonoMethod* setter = property_setter(klass, name);
    if (!setter || !instance || !value)
        return false;

    void* args[1] = {value};
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(setter, instance, args, &exception);
    return exception == nullptr;
}

bool append_child(MonoObject* root, MonoObject* child) {
    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Widget");
    MonoMethod* method = klass
        ? mono_class_get_method_from_name_(klass, "AppendChild", 1)
        : nullptr;
    if (!method || !root || !child)
        return false;

    void* args[1] = {child};
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(method, root, args, &exception);
    return exception == nullptr;
}

bool write_file_once(const char* path, const unsigned char* data, unsigned len) {
    FILE* fp = std::fopen(path, "wb");
    if (!fp) {
        log_line("could not write %s", path);
        return false;
    }
    const size_t w = std::fwrite(data, 1, len, fp);
    std::fclose(fp);
    if (w != len)
        log_line("incomplete image bytes=%zu/%u path=%s", w, len, path);
    return w == len;
}

MonoObject* create_imagebox(
    const char* name,
    float x,
    float y,
    float w,
    float h,
    const char* uri) {

    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "ImageBox");
    if (!klass) {
        log_line("ImageBox class not found");
        return nullptr;
    }

    MonoObject* box = mono_object_new_(g_domain, klass);
    if (!box) {
        log_line("ImageBox alloc failed");
        return nullptr;
    }
    mono_runtime_object_init_(box);

    bool ok = true;
    ok &= set_property_direct(klass, box, "Name", mono_string_new_(g_domain, name));
    ok &= set_property_direct(klass, box, "X", x);
    ok &= set_property_direct(klass, box, "Y", y);
    ok &= set_property_direct(klass, box, "Width", w);
    ok &= set_property_direct(klass, box, "Height", h);
    ok &= set_property_direct(klass, box, "ImageScaleType", 1); /* fill the box */

    MonoMethod* load = mono_class_get_method_from_name_(klass, "LoadAsync", 1);
    if (!load) {
        log_line("ImageBox.LoadAsync(1) not found");
        return nullptr;
    }
    void* args[1] = {mono_string_new_(g_domain, uri)};
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(load, box, args, &exception);

    if (!ok || exception)
        log_line("ImageBox failed name=%s props_ok=%d load_exc=%p uri=%s",
                 name, ok, static_cast<void*>(exception), uri);
    return box;
}

float get_widget_float(MonoObject* w, const char* name) {
    MonoClass* klass = mono_class_from_name_(
        g_pui_image, "Sce.PlayStation.PUI.UI2", "Widget");
    MonoMethod* getter = property_getter(klass, name);
    if (!getter)
        return 0.0f;
    MonoObject* r = invoke(getter, w);
    if (!r)
        return 0.0f;
    void* boxed = mono_object_unbox_(r);
    return boxed ? *reinterpret_cast<float*>(boxed) : 0.0f;
}

/* A 16x16 PNG of one colour, uncompressed. After ps5-mono-overlay by xCENTx. */
constexpr unsigned kSolidRaw = 16 * (1 + 16 * 4), kSolidSize = 8 + 25 + 12 + 11 + kSolidRaw + 12;

void solid_png(const std::uint8_t rgb[3], std::uint8_t* out) {
    static constexpr std::uint8_t start[] = {137, 80, 78, 71, 13, 10, 26, 10};
    static constexpr std::uint8_t header[] = {0, 0, 0, 16, 0, 0, 0, 16, 8, 6, 0, 0, 0};
    std::uint8_t data[11 + kSolidRaw] = {0x78, 1, 1, kSolidRaw & 255, kSolidRaw >> 8, ~kSolidRaw & 255, (~kSolidRaw >> 8) & 255};
    std::uint32_t a = 1, b = 0;
    for (unsigned i = 0; i < kSolidRaw; ++i) {
        const unsigned column = i % 65; /* a filter byte, then 16 pixels */
        const std::uint8_t v = !column ? 0 : (column - 1) % 4 == 3 ? 255 : rgb[(column - 1) % 4];
        data[7 + i] = v;
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    const auto put32 = [](std::uint8_t* to, std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            to[i] = static_cast<std::uint8_t>(v >> (24 - 8 * i));
    };
    put32(data + 7 + kSolidRaw, b << 16 | a);
    const auto chunk = [&](const char* type, const std::uint8_t* from, unsigned size) {
        put32(out, size);
        std::memcpy(out + 4, type, 4);
        if (size)
            std::memcpy(out + 8, from, size);
        std::uint32_t crc = ~0u;
        for (unsigned i = 4; i < 8 + size; ++i) {
            crc ^= out[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        put32(out + 8 + size, ~crc);
        out += 12 + size;
    };
    std::memcpy(out, start, sizeof start);
    out += sizeof start;
    chunk("IHDR", header, sizeof header);
    chunk("IDAT", data, sizeof data);
    chunk("IEND", nullptr, 0);
}

/* Saves a picture of the colour where the interface can load it. It can't read
 * /data: loading an image from there hangs the console. */
bool color_uri(const std::uint8_t rgb[3], char (&uri)[192]) {
#ifdef GOLIVE_TEST
    static const char* const folders[] = {"/no_such_folder", test_folder()};
#else
    static const char* const folders[] = {"/Temp", "/download", "/system_tmp"};
#endif
    std::uint8_t png[kSolidSize];
    solid_png(rgb, png);
    for (const char* folder : folders) {
        std::snprintf(uri, sizeof uri, "file://%s/golive_%02x%02x%02x.png", folder, rgb[0], rgb[1], rgb[2]);
        if (write_file_once(uri + 7, png, sizeof png))
            return true;
    }
    return false;
}

/* ---- what the helper asked for ---- */

constexpr unsigned kCamera = 1, kFrame = 2;
constexpr unsigned kPictureRoom = FX_RAW_SIZE + 1024;
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER; /* for the block below */
fx_show g_show{};
std::uint8_t* g_bytes[2]{};            /* one being received, one ready */
std::uint32_t g_ready_size = 0;
int g_ready = 0;
bool g_fresh = false;

std::atomic<std::uint32_t> g_ticks{0}, g_rate{60}, g_shown{0};
std::atomic<int> g_bad_method{0};
std::atomic_bool g_frame_on{false}, g_draw_failed{false};

/* ---- a picture made from memory ---- */

constexpr int kBool = 0x02, kInt = 0x08, kEnum = 0x11, kClassType = 0x12, kArray = 0x1d;

bool invoke_ok(MonoMethod* method, MonoObject* instance, void** args) {
    if (!method)
        return false;
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(method, instance, args, &exception);
    return exception == nullptr;
}

/* The overload whose parameters have exactly these types. */
MonoMethod* overload(MonoClass* klass, const char* name, const int* types, unsigned count, const char* only_type = nullptr) {
    void* each = nullptr;
    while (MonoMethod* m = klass ? mono_class_get_methods(klass, &each) : nullptr) {
        if (std::strcmp(mono_method_get_name(m), name) != 0)
            continue;
        MonoMethodSignature* s = mono_method_signature(m);
        if (!s || mono_signature_get_param_count(s) != count)
            continue;
        void* at = nullptr;
        bool same = true;
        for (unsigned i = 0; i < count && same; ++i) {
            MonoType* type = mono_signature_get_params(s, &at);
            same = type && mono_type_get_type(type) == types[i];
            if (same && only_type) {
                char* full = mono_type_get_name(type);
                same = full && std::strcmp(full, only_type) == 0;
                if (full)
                    mono_free(full);
            }
        }
        if (same)
            return m;
    }
    return nullptr;
}

struct Screen { std::uint32_t texture, asset; };
Screen g_screens[2]{};
constexpr int kRetired = 8;             /* the screen may still be reading the last few */
Screen g_retired[kRetired]{};
int g_retired_at = 0, g_next_screen = 0;
std::uint32_t g_array{};
std::uint32_t g_array_size = 0;
int g_method_ready = 0;                 /* the method the objects above were made for */
MonoClass *g_texture_class{}, *g_asset_class{}, *g_box_class{};
MonoMethod *g_texture_new{}, *g_asset_new{}, *g_set_pixels{}, *g_texture_end{}, *g_asset_end{};

void drop(Screen& s) {
    /* Dispose frees the memory now. Waiting for the collector would fill the console's memory. */
    if (MonoObject* asset = managed_target(s.asset))
        invoke_ok(g_asset_end, asset, nullptr);
    if (MonoObject* texture = managed_target(s.texture))
        invoke_ok(g_texture_end, texture, nullptr);
    release_managed_handle(s.asset);
    release_managed_handle(s.texture);
}

bool make_screen(Screen& s, void** args) {
    MonoObject* texture = mono_object_new_(g_domain, g_texture_class);
    if (!replace_managed_handle(s.texture, texture) || !invoke_ok(g_texture_new, texture, args))
        return false;
    MonoObject* asset = mono_object_new_(g_domain, g_asset_class);
    void* asset_args[1] = {managed_target(s.texture)};
    return replace_managed_handle(s.asset, asset) && invoke_ok(g_asset_new, asset, asset_args);
}

bool prepare_method(int method) {
    if (g_method_ready == method)
        return true;
    MonoImage* core = open_image(kCoreDll);
    if (!core)
        return false;
    g_texture_class = mono_class_from_name_(core, "Sce.PlayStation.Core.Graphics", "Texture2D");
    g_asset_class = mono_class_from_name_(g_pui_image, "Sce.PlayStation.PUI", "ImageAsset");
    g_box_class = mono_class_from_name_(g_pui_image, "Sce.PlayStation.PUI.UI2", "ImageBox");
    if (!g_texture_class || !g_asset_class || !g_box_class)
        return false;
    static constexpr int one_class[] = {kClassType}, size_and_format[] = {kInt, kInt, kBool, kEnum}, level_and_pixels[] = {kInt, kClassType}, file[] = {kArray, kBool};
    g_asset_new = overload(g_asset_class, ".ctor", one_class, 1, "Sce.PlayStation.Core.Graphics.Texture");
    g_texture_end = mono_class_get_method_from_name_(g_texture_class, "Dispose", 0);
    g_asset_end = mono_class_get_method_from_name_(g_asset_class, "Dispose", 0);
    if (!g_asset_new)
        return false;
    if (method == FX_IN_PLACE) {
        g_texture_new = overload(g_texture_class, ".ctor", size_and_format, 4);
        g_set_pixels = overload(g_texture_class, "SetPixels", level_and_pixels, 2);
        if (!g_texture_new || !g_set_pixels)
            return false;
        int width = FX_WIDTH, height = FX_HEIGHT, rgba = 1;
        std::uint8_t mipmap = 0;
        void* args[4] = {&width, &height, &mipmap, &rgba};
        for (auto& screen : g_screens)
            if (!make_screen(screen, args))
                return false;
    } else {
        for (auto& screen : g_screens)
            drop(screen);
        g_texture_new = overload(g_texture_class, ".ctor", file, 2);
        /* Without Dispose this would use up the console's memory in minutes. */
        if (!g_texture_new || !g_texture_end)
            return false;
    }
    g_method_ready = method;
    log_line("picture method %d ready", method);
    return true;
}

/* Puts the newest picture into the webcam's box. */
bool present(int method, MonoObject* box) {
    if (!prepare_method(method))
        return false;
    pthread_mutex_lock(&g_lock);
    const std::uint32_t size = g_ready_size;
    bool ok = true;
    if (!g_array || g_array_size != size) {
        auto* made = reinterpret_cast<MonoObject*>(mono_array_new(g_domain, mono_get_byte_class(), size));
        ok = replace_managed_handle(g_array, made);
        g_array_size = ok ? size : 0;
    }
    char* to = ok ? mono_array_addr_with_size(reinterpret_cast<MonoArray*>(managed_target(g_array)), 1, 0) : nullptr;
    if (to)
        std::memcpy(to, g_bytes[g_ready], size);
    g_fresh = false;
    pthread_mutex_unlock(&g_lock);
    if (!to)
        return false;

    Screen& screen = g_screens[g_next_screen];
    if (method == FX_IN_PLACE) {
        int level = 0;
        void* args[2] = {&level, managed_target(g_array)};
        if (size != FX_RAW_SIZE || !invoke_ok(g_set_pixels, managed_target(screen.texture), args))
            return false;
    } else {
        drop(g_retired[g_retired_at]);
        g_retired[g_retired_at] = screen;
        g_retired_at = (g_retired_at + 1) % kRetired;
        screen = Screen{};
        std::uint8_t mipmap = 0;
        void* args[2] = {managed_target(g_array), &mipmap};
        if (!make_screen(screen, args))
            return false;
    }
    if (!set_property_object(g_box_class, box, "Image", managed_target(screen.asset)))
        return false;
    g_next_screen ^= 1;
    ++g_shown;
    return true;
}

/* ---- drawing, on the interface's own thread ---- */

MonoObject* create_picture_box(float x, float y, float w, float h) {
    MonoClass* klass = mono_class_from_name_(g_pui_image, "Sce.PlayStation.PUI.UI2", "ImageBox");
    MonoObject* box = klass ? mono_object_new_(g_domain, klass) : nullptr;
    if (!box)
        return nullptr;
    mono_runtime_object_init_(box);
    const bool ok = set_property_direct(klass, box, "Name", mono_string_new_(g_domain, "id_golive_picture")) &&
                    set_property_direct(klass, box, "X", x) && set_property_direct(klass, box, "Y", y) &&
                    set_property_direct(klass, box, "Width", w) && set_property_direct(klass, box, "Height", h) &&
                    set_property_direct(klass, box, "ImageScaleType", 1); /* fill the box */
    return ok ? box : nullptr;
}

struct Area { float x, y, w, h; };      /* on a 1920x1080 screen */
constexpr float kEdge = 10, kMargin = 40;

/* Where the webcam's picture goes. Its frame is drawn around it. */
Area camera_area(const fx_look& look) {
    static constexpr float widths[FX_SIZES] = {288, 384, FX_WIDTH};
    const float w = widths[look.size < FX_SIZES ? look.size : FX_LARGE], h = w * FX_HEIGHT / FX_WIDTH;
    const bool right = look.corner == FX_TOP_RIGHT || look.corner == FX_BOTTOM_RIGHT;
    const bool bottom = look.corner == FX_BOTTOM_LEFT || look.corner == FX_BOTTOM_RIGHT;
    return {right ? 1920 - kMargin - w : kMargin, bottom ? 1080 - kMargin - h : kMargin, w, h};
}

/* Four edges just outside `in`. */
bool build_frame(MonoObject* root, const Area& in, const std::uint8_t rgb[3], float sx, float sy) {
    char uri[192];
    if (!color_uri(rgb, uri))
        return false;
    const Area edges[4] = {{in.x - kEdge, in.y - kEdge, in.w + 2 * kEdge, kEdge}, {in.x - kEdge, in.y + in.h, in.w + 2 * kEdge, kEdge},
                           {in.x - kEdge, in.y, kEdge, in.h}, {in.x + in.w, in.y, kEdge, in.h}};
    for (int i = 0; i < 4; ++i) {
        const Area& e = edges[i];
        char id[40];
        std::snprintf(id, sizeof id, "id_golive_edge_%d", i);
        MonoObject* box = create_imagebox(id, e.x * sx, e.y * sy, e.w * sx, e.h * sy, uri);
        if (!box || !append_child(root, box) || !replace_managed_handle(g_widgets[kEdges + i], box))
            return false;
    }
    return true;
}

bool build(MonoObject* root, unsigned want, const fx_look& look) {
    const float sx = get_widget_float(root, "Width") / 1920.0f, sy = get_widget_float(root, "Height") / 1080.0f;
    if (sx <= 0.001f || sy <= 0.001f)
        return false;
    const Area at = camera_area(look);
    MonoObject* box = create_picture_box(at.x * sx, at.y * sy, at.w * sx, at.h * sy);
    return box && append_child(root, box) && replace_managed_handle(g_widgets[kPicture], box) &&
           (!(want & kFrame) || build_frame(root, at, look.color, sx, sy));
}

void draw() {
    static std::uint32_t arrived_at = 0, shown_at = 0;
    if (!g_runtime_ready.load())
        return;
    const std::uint32_t tick = ++g_ticks, rate = g_rate.load();
    pthread_mutex_lock(&g_lock);
    const fx_show show = g_show;
    const bool fresh = g_fresh, any = g_ready_size != 0;
    pthread_mutex_unlock(&g_lock);

    if (fresh)
        arrived_at = tick;
    /* The webcam appears with its first picture and goes when they stop. */
    const bool live = show.webcam && any && show.method && g_bad_method.load() != show.method && tick - arrived_at < 2 * rate;
    const unsigned want = !live ? 0 : show.overlay ? kCamera | kFrame : kCamera;
    if (!want && !g_built)
        return;
    if (!refresh_game_scene()) {
        release_widgets();
        g_frame_on = false;
        return;
    }
    MonoObject* root = get_root_widget();
    if (!root)
        return;
    if (g_built != want || (want && std::memcmp(&g_built_look, &show.look, sizeof(fx_look)) != 0)) {
        static fx_show refused{};
        const bool same = std::memcmp(&refused, &show, sizeof show) == 0;
        if (g_build_failures >= 3 && same)
            return;
        refused = show;
        const int failures = g_build_failures;
        release_widgets();
        if (want && !build(root, want, show.look)) {
            release_widgets();
            g_build_failures = failures + 1;
            g_draw_failed = g_build_failures >= 3;
            return;
        }
        g_built = want;
        g_built_look = show.look;
        g_draw_failed = false;
        shown_at = tick - rate;
        g_frame_on = (want & kFrame) != 0;
    }
    /* This runs once for each screen update, 60 or 120 a second. A picture is
     * shown for the same number of updates each time, so it moves evenly. */
    const std::uint32_t each = rate < 45 ? 1 : (rate + 15) / 30;
    if (live && fresh && tick - shown_at >= each) {
        shown_at = tick;
        if (!present(show.method, managed_target(g_widgets[kPicture]))) {
            log_line("picture method %d failed", show.method);
            g_bad_method = show.method;
        }
    }
}

void application_update_hook(MonoObject* instance) {
    draw();
    if (g_application_update_original)
        g_application_update_original(instance);
}

/* ---- the connection to the helper, on threads of our own ---- */

int g_socket = -1;
pthread_mutex_t g_send_lock = PTHREAD_MUTEX_INITIALIZER;
std::atomic<std::uint64_t> g_calls[CALL_COUNT]{};
std::atomic<int> g_mic_state{FX_MIC_CLOSED}, g_mic_error{0};

bool send_message(std::uint32_t type, const void* data, std::uint32_t size) {
    alignas(8) std::uint8_t out[sizeof(fx_header) + 1024];
    const fx_header h{FX_MAGIC, type, size};
    if (size > 1024)
        return false;
    std::memcpy(out, &h, sizeof h);
    if (size)
        std::memcpy(out + sizeof h, data, size);
    pthread_mutex_lock(&g_send_lock);
    bool ok = g_socket >= 0;
    for (std::size_t done = 0; ok && done < sizeof h + size;) {
        const auto n = send(g_socket, out + done, sizeof h + size - done, 0);
        ok = n > 0;
        done += ok ? static_cast<std::size_t>(n) : 0;
    }
    pthread_mutex_unlock(&g_send_lock);
    return ok;
}

bool receive(int fd, void* to, std::size_t size) {
    for (std::size_t done = 0; done < size;) {
        const auto n = recv(fd, static_cast<std::uint8_t*>(to) + done, size - done, 0);
        if (n <= 0)
            return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

void take_calls(const std::uint64_t* calls) {
    static bool asked = false;
#ifdef GOLIVE_TEST
    calls = test_calls;
#endif
    for (int i = 0; i < CALL_COUNT; ++i)
        g_calls[i] = calls[i];
    if ((calls[CALL_IN_OPEN] && calls[CALL_OUT_OPEN]) || asked || !calls[CALL_LOAD])
        return;
    asked = true;
    auto load = reinterpret_cast<int (*)(const char*, std::size_t, const void*, std::uint32_t, const void*, int*)>(calls[CALL_LOAD]);
    if (!calls[CALL_IN_OPEN])
        load("/system/common/lib/libSceAudioIn.sprx", 0, nullptr, 0, nullptr, nullptr);
    if (!calls[CALL_OUT_OPEN])
        load("/system/common/lib/libSceAudioOut.sprx", 0, nullptr, 0, nullptr, nullptr);
    send_message(FX_AGAIN, nullptr, 0);
}

void serve(int fd) {
    fx_header h;
    while (receive(fd, &h, sizeof h) && h.magic == FX_MAGIC) {
        if (h.type == FX_PICTURE && h.len && h.len <= kPictureRoom && g_bytes[0]) {
            if (!receive(fd, g_bytes[g_ready ^ 1], h.len))
                return;
            pthread_mutex_lock(&g_lock);
            g_ready ^= 1;
            g_ready_size = h.len;
            g_fresh = true;
            pthread_mutex_unlock(&g_lock);
        } else if (h.type == FX_SHOW && h.len == sizeof(fx_show)) {
            fx_show show;
            if (!receive(fd, &show, sizeof show))
                return;
            pthread_mutex_lock(&g_lock);
            if (show.method != g_show.method || !show.webcam) { /* old bytes belong to the old method */
                g_ready_size = 0;
                g_fresh = false;
            }
            g_show = show;
            pthread_mutex_unlock(&g_lock);
        } else if (h.type == FX_CALLS && h.len == CALL_COUNT * sizeof(std::uint64_t)) {
            std::uint64_t calls[CALL_COUNT];
            if (!receive(fd, calls, sizeof calls))
                return;
            take_calls(calls);
        } else {
            return;
        }
    }
}

void* connection_thread(void*) {
    for (;;) {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(FX_RENDERER_PORT);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
            int yes = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
            pthread_mutex_lock(&g_send_lock);
            g_socket = fd;
            pthread_mutex_unlock(&g_send_lock);
            g_bad_method = 0;
            serve(fd);
            pthread_mutex_lock(&g_send_lock);
            g_socket = -1;
            pthread_mutex_unlock(&g_send_lock);
            pthread_mutex_lock(&g_lock); /* nobody is in charge: show and hear nothing */
            g_show = fx_show{};
            g_ready_size = 0;
            pthread_mutex_unlock(&g_lock);
        }
        if (fd >= 0)
            close(fd);
        usleep(500000);
    }
    return nullptr;
}

std::int64_t now_us() {
    timeval t{};
    gettimeofday(&t, nullptr);
    return static_cast<std::int64_t>(t.tv_sec) * 1000000 + t.tv_usec;
}

void report_state() {
    static std::int64_t before = 0;
    static std::uint32_t ticks = 0;
    const std::int64_t now = now_us();
    if (now - before < 500000 && now >= before)
        return;
    const std::uint32_t count = g_ticks.load();
    if (before && now > before && now - before < 5000000) {
        const auto rate = static_cast<std::uint32_t>((count - ticks) * 1000000LL / (now - before));
        if (rate >= 10) /* the interface pauses at times; keep the last real rate */
            g_rate = rate;
    }
    before = now;
    ticks = count;
    fx_state s{};
    std::snprintf(s.stage, sizeof s.stage, "%s", g_draw_failed.load() ? "draw_failed" : "ready");
    s.rate = g_rate.load();
    s.pictures = g_shown.load();
    s.mic = static_cast<std::uint32_t>(g_mic_state.load());
    s.error = g_mic_error.load();
    s.frame = g_frame_on.load();
    s.bad_method = static_cast<std::uint8_t>(g_bad_method.load());
    send_message(FX_STATE, &s, sizeof s);
}

template <typename F>
F call(int which) { return reinterpret_cast<F>(g_calls[which].load()); }

/* The PS5 lets its own interface read the microphone, but not a payload. It
 * only runs at full speed when sound is played in step, so silence is. */
void* microphone_thread(void*) {
    alignas(16) static std::int16_t voice[FX_GRAIN], silence[FX_GRAIN * 2];
    int in = -1, out = -1, checks = 0;
    std::int64_t retry = 0;
    for (;;) {
        report_state();
        pthread_mutex_lock(&g_lock);
        const bool wanted = g_show.mic;
        pthread_mutex_unlock(&g_lock);
        if (!wanted || now_us() < retry) {
            if (in >= 0)
                call<int (*)(int)>(CALL_IN_CLOSE)(in);
            if (out >= 0)
                call<int (*)(int)>(CALL_OUT_CLOSE)(out);
            in = out = -1;
            if (!wanted) {
                g_mic_state = FX_MIC_CLOSED;
                retry = 0;
            }
            usleep(50000);
            continue;
        }
        if (in < 0) {
            int user = -1;
            if (!g_calls[CALL_IN_OPEN] || !g_calls[CALL_IN_READ] || !g_calls[CALL_IN_CLOSE] || !g_calls[CALL_USER]) {
                in = -2;
            } else if (call<int (*)(int*)>(CALL_USER)(&user) == 0) {
                in = call<int (*)(int, unsigned, unsigned, unsigned, unsigned, unsigned)>(CALL_IN_OPEN)(user, 0, 0, FX_GRAIN, 48000, 0);
            }
            if (in < 0) {
                g_mic_error = in;
                g_mic_state = FX_MIC_FAILED;
                in = -1;
                retry = now_us() + 2000000;
                continue;
            }
            if (g_calls[CALL_OUT_OPEN] && g_calls[CALL_OUT_WRITE] && g_calls[CALL_OUT_CLOSE])
                out = call<int (*)(int, int, int, unsigned, unsigned, unsigned)>(CALL_OUT_OPEN)(0xff, 0, 0, FX_GRAIN, 48000, 1);
            checks = 0;
        }
        const int got = call<int (*)(int, void*)>(CALL_IN_READ)(in, voice);
        if (got < 0) {
            g_mic_error = got;
            g_mic_state = FX_MIC_FAILED;
            retry = now_us() + 2000000;
            continue;
        }
        if (out >= 0)
            call<int (*)(int, const void*)>(CALL_OUT_WRITE)(out, silence);
        if (checks++ % 64 == 0) {
            const int quiet = g_calls[CALL_IN_SILENT] ? call<int (*)(int)>(CALL_IN_SILENT)(in) : 0;
            g_mic_state = quiet > 0 && (quiet & 1) ? FX_MIC_NONE : quiet > 0 && (quiet & 4) ? FX_MIC_MUTED : FX_MIC_OPEN;
        }
        send_message(FX_SOUND, voice, sizeof voice);
    }
    return nullptr;
}

bool install_update_hook(MonoClass* application_class) {
    record_stage("hook_lookup");
    MonoMethod* update = application_class
        ? mono_class_get_method_from_name_(
              application_class,
              "Update",
              0)
        : nullptr;
    record_stage("hook_compile");
    auto* address = update
        ? static_cast<std::uint8_t*>(mono_compile_method_(update))
        : nullptr;
    if (!address) {
        log_line("Application.Update compile failed");
        return false;
    }

    record_stage("hook_read_start");
    std::array<std::uint8_t, kAtomicPatchSize> expected{};
    if (!probe_hook_bytes(address, expected)) {
        return false;
    }
    record_stage("hook_read_ok");

    static constexpr std::uint8_t kAbsoluteJumpPrefix[6] = {
        0xff, 0x25, 0x00, 0x00, 0x00, 0x00,
    };

    const bool eta_chain =
        std::memcmp(
            expected.data(),
            kAbsoluteJumpPrefix,
            sizeof(kAbsoluteJumpPrefix)) == 0;

    record_stage("hook_prepare");
    std::size_t displaced_size = kAbsoluteJumpSize;
    application_update_t original_call = nullptr;

    if (eta_chain) {
        std::uint64_t previous_destination = 0;
        std::memcpy(
            &previous_destination,
            expected.data() + sizeof(kAbsoluteJumpPrefix),
            sizeof(previous_destination));

        if (previous_destination ==
            reinterpret_cast<std::uint64_t>(&application_update_hook)) {
            if (g_application_update_original &&
                g_hook_install_confirmed) {
                log_line(
                    "Application.Update hook already online method=%p",
                    static_cast<void*>(address));
                return true;
            }
            log_line(
                "Application.Update belongs to another resident renderer "
                "method=%p",
                static_cast<void*>(address));
            return false;
        }

        if (previous_destination < 0x10000ULL ||
            previous_destination >= 0x0000800000000000ULL ||
            previous_destination == reinterpret_cast<std::uint64_t>(address)) {
            log_line(
                "Application.Update etaHEN destination invalid method=%p "
                "destination=%p",
                static_cast<void*>(address),
                reinterpret_cast<void*>(previous_destination));
            return false;
        }

        original_call = reinterpret_cast<application_update_t>(
            previous_destination);
    } else {
        displaced_size = native_patch_length(expected.data());
        if (displaced_size == 0) {
            log_line(
                "Application.Update native prologue rejected "
                "method=%p bytes="
                "%02x%02x%02x%02x%02x%02x%02x%02x"
                "%02x%02x%02x%02x%02x%02x%02x%02x",
                static_cast<void*>(address),
                expected[0], expected[1], expected[2], expected[3],
                expected[4], expected[5], expected[6], expected[7],
                expected[8], expected[9], expected[10], expected[11],
                expected[12], expected[13], expected[14], expected[15]);
            return false;
        }

        record_stage("hook_trampoline");
        if (!prepare_trampoline(
                expected.data(),
                displaced_size,
                address + displaced_size)) {
            log_line(
                "Application.Update trampoline prepare failed method=%p "
                "mode=native-stopped-mdbg displaced=%zu",
                static_cast<void*>(address),
                displaced_size);
            return false;
        }
        original_call = reinterpret_cast<application_update_t>(
            &commonfps_update_trampoline);
    }

    std::array<std::uint8_t, kAtomicPatchSize> desired = expected;
    encode_absolute_jump(
        desired.data(),
        reinterpret_cast<const void*>(&application_update_hook));
    for (std::size_t i = kAbsoluteJumpSize;
         i < displaced_size;
         ++i) {
        desired[i] = 0x90;
    }

    g_application_update_original = original_call;

    std::uint64_t nonce = 0;
    record_stage("hook_request");
    if (!publish_hook_request(
            address,
            expected,
            desired,
            displaced_size,
            original_call,
            nonce)) {
        log_line(
            "Application.Update request publish failed method=%p",
            static_cast<void*>(address));
        return false;
    }

    log_line(
        "Application.Update request ready mode=%s method=%p hook=%p "
        "original=%p displaced=%zu nonce=0x%llx",
        eta_chain ? "etahen-stopped-chain" : "native-stopped-mdbg",
        static_cast<void*>(address),
        reinterpret_cast<void*>(&application_update_hook),
        reinterpret_cast<void*>(original_call),
        displaced_size,
        static_cast<unsigned long long>(nonce));

    ShellUiHookAck ack{};
    record_stage("hook_ack_wait");
    if (!wait_for_native_hook_ack(getpid(), nonce, ack)) {
        log_line(
            "Application.Update request timeout method=%p "
            "nonce=0x%llx",
            static_cast<void*>(address),
            static_cast<unsigned long long>(nonce));
        return false;
    }

    if (ack.status != static_cast<std::int32_t>(
            ShellUiHookStatus::Success) ||
        ack.phase != static_cast<std::uint8_t>(ShellUiHookAckPhase::Patch) ||
        ack.verified == 0 || ack.detached == 0 ||
        ack.auth_restored == 0) {
        log_line(
            "Application.Update request failed method=%p "
            "status=%d read_rc=%d write_rc=%d verified=%u "
            "restored=%u detached=%u auth_restored=%u",
            static_cast<void*>(address),
            ack.status,
            ack.read_rc,
            ack.write_rc,
            static_cast<unsigned>(ack.verified),
            static_cast<unsigned>(ack.restored),
            static_cast<unsigned>(ack.detached),
            static_cast<unsigned>(ack.auth_restored));
        return false;
    }

    log_line(
        "Application.Update hook online method=%p "
        "mode=%s original=%p hook=%p "
        "displaced=%zu stopped_patch=1 verified=1",
        static_cast<void*>(address),
        eta_chain ? "etahen-stopped-chain" : "native-stopped-mdbg",
        reinterpret_cast<void*>(original_call),
        reinterpret_cast<void*>(&application_update_hook),
        displaced_size);
    g_hook_install_confirmed = true;
    record_stage("hook_confirmed");
    return true;
}

}

bool initialize_runtime() {
    if (g_runtime_ready.load())
        return true;

    if (g_hook_attempted)
        return false;

    record_stage("mono_root_call");
    g_domain = mono_get_root_domain_();
    if (!g_domain) {
        log_line("root domain failed");
        return false;
    }
    mono_thread_attach_(g_domain);

    record_stage("mono_attached");

    g_pui_image = open_image(kPuiDll);
    MonoImage* app_system = open_image(kAppSystemDll);
    if (!g_pui_image || !app_system) {
        log_line("managed image open failed pui=%p app=%p",
                 static_cast<void*>(g_pui_image),
                 static_cast<void*>(app_system));
        return false;
    }

    record_stage("managed_images_ready");

    MonoClass* layer_manager = mono_class_from_name_(
        app_system,
        "Sce.Vsh.ShellUI.AppSystem",
        "LayerManager");
    g_find_scene_method = layer_manager
        ? mono_class_get_method_from_name_(
              layer_manager,
              "FindContainerSceneByPath",
              1)
        : nullptr;
    if (!g_find_scene_method) {
        log_line("FindContainerSceneByPath unavailable");
        return false;
    }

    if (!refresh_game_scene()) {
        log_line("no game scene yet");
    }

    record_stage("scene_ready");

    /* Room for the pictures, from the interface's own memory and never moved */
    static std::uint32_t room[2]{};
    for (int i = 0; i < 2; ++i) {
        MonoClass* bytes = mono_get_byte_class();
        auto* made = bytes ? reinterpret_cast<MonoObject*>(mono_array_new(g_domain, bytes, kPictureRoom)) : nullptr;
        if (!replace_managed_handle(room[i], made))
            return false;
        g_bytes[i] = reinterpret_cast<std::uint8_t*>(mono_array_addr_with_size(reinterpret_cast<MonoArray*>(made), 1, 0));
    }

#ifdef GOLIVE_TEST
    g_runtime_ready = true;
    return true;
#endif
    g_hook_attempted = true;
    MonoClass* application_class = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI",
        "Application");
    record_stage("hook_setup");
    if (application_class && install_update_hook(application_class)) {
        g_background_render_mode = false;
        log_line("renderer backend selected mode=application-update-hook");
    } else {
        log_line("Application.Update hook failed or unavailable, falling back to legacy-guard");
        const MainThreadGuardResult guard = install_main_thread_guard();
        if (guard == MainThreadGuardResult::Installed) {
            g_background_render_mode = true;
            log_line(
                "renderer backend selected mode=legacy-background-pui "
                "Application.Update=untouched");
        } else {
            log_line(
                "renderer backend selection failed; fail-closed without "
                "Application.Update write");
            return false;
        }
    }

    g_runtime_ready.store(true);
    log_line(
        "runtime ready pid=%d scene_handle=%u gc_mode=pinned backend=%s",
        getpid(),
        g_game_scene_handle,
        g_background_render_mode
            ? "legacy-background-pui"
            : "application-update-hook");
    return true;
}

void start_threads() {
    pthread_t thread;
    if (pthread_create(&thread, nullptr, connection_thread, nullptr) != 0 ||
        pthread_create(&thread, nullptr, microphone_thread, nullptr) != 0)
        record_stage("no_threads");
}

[[noreturn]] void run_forever() {
    for (;;) {
        usleep(16000);
        if (g_background_render_mode)
            draw();
    }
}

#ifdef GOLIVE_TEST
void test_tick() { application_update_hook(nullptr); }
#endif

}
