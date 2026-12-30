// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <charconv>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>
#include <codecvt>
#include <fstream>
#include <sstream>
#include <string>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <pugixml.hpp>
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/emulator_state.h"
#include "core/file_format/psf.h"
#include "memory_patcher.h"
#include "nhl_limits.h"
#include "common/pattern_match.h"
#include "common/types.h"
#include "common/utah_branding.h"
#include "core/memory.h"
#include <thread>
#include <atomic>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>
#include <cstdio>
#endif

namespace MemoryPatcher {

EXPORT uintptr_t g_eboot_address;
uint64_t g_eboot_image_size;
std::string g_eboot_name;
std::string g_game_serial;
std::string patch_file;
bool patches_applied = false;
std::vector<patchInfo> pending_patches;

std::string toHex(u64 value, size_t byteSize) {
    std::stringstream ss;
    ss << std::hex << std::setfill('0') << std::setw(byteSize * 2) << value;
    return ss.str();
}

static bool isHexSym(const std::string& s) {
    return (s.size() >= 2 && (s[0] == '$' || s[0] == '#'));
}

static bool isHex0x(const std::string& s) {
    return (s.size() >= 3 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'));
}

// possible prefixes == (s == `0x` || s == `#` || s == `$`) will be interpet as hex value, else is
// decimal
static int convertNumBase(const std::string& s) {
    return (isHex0x(s) || isHexSym(s)) ? 16 : 10;
}

std::string convertValueToHex(const std::string type, const std::string valueStr) {
    std::string result;

    if (type == "byte") {
        const u32 value = std::stoul(valueStr, nullptr, convertNumBase(valueStr));
        result = toHex(value, 1);
    } else if (type == "bytes16") {
        const u32 value = std::stoul(valueStr, nullptr, convertNumBase(valueStr));
        result = toHex(value, 2);
    } else if (type == "bytes32") {
        const u32 value = std::stoul(valueStr, nullptr, convertNumBase(valueStr));
        result = toHex(value, 4);
    } else if (type == "bytes64") {
        const u64 value = std::stoull(valueStr, nullptr, convertNumBase(valueStr));
        result = toHex(value, 8);
    } else if (type == "float32") {
        union {
            float f;
            uint32_t i;
        } floatUnion;
        floatUnion.f = std::stof(valueStr);
        result = toHex(std::byteswap(floatUnion.i), sizeof(floatUnion.i));
    } else if (type == "float64") {
        union {
            double d;
            uint64_t i;
        } doubleUnion;
        doubleUnion.d = std::stod(valueStr);
        result = toHex(std::byteswap(doubleUnion.i), sizeof(doubleUnion.i));
    } else if (type == "utf8") {
        std::vector<unsigned char> byteArray =
            std::vector<unsigned char>(valueStr.begin(), valueStr.end());
        byteArray.push_back('\0');
        std::stringstream ss;
        for (unsigned char c : byteArray) {
            ss << std::hex << std::setfill('0') << std::setw(2) << static_cast<int>(c);
        }
        result = ss.str();
    } else if (type == "utf16") {
        std::wstring wide_str(valueStr.size(), L'\0');
        std::mbstowcs(&wide_str[0], valueStr.c_str(), valueStr.size());
        wide_str.resize(std::wcslen(wide_str.c_str()));

        std::u16string valueStringU16;

        for (wchar_t wc : wide_str) {
            if (wc <= 0xFFFF) {
                valueStringU16.push_back(static_cast<char16_t>(wc));
            } else {
                wc -= 0x10000;
                valueStringU16.push_back(static_cast<char16_t>(0xD800 | (wc >> 10)));
                valueStringU16.push_back(static_cast<char16_t>(0xDC00 | (wc & 0x3FF)));
            }
        }

        std::vector<unsigned char> byteArray;
        // convert to little endian
        for (char16_t ch : valueStringU16) {
            unsigned char low_byte = static_cast<unsigned char>(ch & 0x00FF);
            unsigned char high_byte = static_cast<unsigned char>((ch >> 8) & 0x00FF);

            byteArray.push_back(low_byte);
            byteArray.push_back(high_byte);
        }
        byteArray.push_back('\0');
        byteArray.push_back('\0');
        std::stringstream ss;

        for (unsigned char ch : byteArray) {
            ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(ch);
        }
        result = ss.str();
    } else if (type == "bytes") {
        result = valueStr;
    } else if (type == "mask" || type == "mask_jump32") {
        result = valueStr;
    } else {
        LOG_INFO(Loader, "Error applying Patch, unknown type: {}", type);
    }
    return result;
}

void ApplyPendingPatches();

void ApplyPatchesFromXML(std::filesystem::path path) {
    pugi::xml_document doc;
    pugi::xml_parse_result result = doc.load_file(path.c_str());

    auto* param_sfo = Common::Singleton<PSF>::Instance();
    auto app_version = param_sfo->GetString("APP_VER").value_or("Unknown version");

    if (result) {
        auto patchXML = doc.child("Patch");
        for (pugi::xml_node_iterator it = patchXML.children().begin();
             it != patchXML.children().end(); ++it) {

            if (std::string(it->name()) == "Metadata") {
                if (std::string(it->attribute("isEnabled").value()) == "true") {
                    std::string currentPatchName = it->attribute("Name").value();
                    std::string metadataAppVer = it->attribute("AppVer").value();
                    std::string metadataAppElf = it->attribute("AppElf").value();
                    bool versionMatches = metadataAppVer == app_version;

                    if (metadataAppElf != g_eboot_name)
                        continue;

                    auto patchList = it->first_child();
                    for (pugi::xml_node_iterator patchLineIt = patchList.children().begin();
                         patchLineIt != patchList.children().end(); ++patchLineIt) {

                        std::string type = patchLineIt->attribute("Type").value();
                        if (!versionMatches && type != "mask" && type != "mask_jump32")
                            continue;

                        std::string address = patchLineIt->attribute("Address").value();
                        std::string patchValue = patchLineIt->attribute("Value").value();
                        std::string maskOffsetStr = patchLineIt->attribute("Offset").value();
                        std::string targetStr = "";
                        std::string sizeStr = "";
                        if (type == "mask_jump32") {
                            targetStr = patchLineIt->attribute("Target").value();
                            sizeStr = patchLineIt->attribute("Size").value();
                        } else {
                            try {
                                patchValue = convertValueToHex(type, patchValue);
                            } catch (std::exception& e) {
                                ASSERT_MSG(false,
                                           "Failed to parse patch value \"{}\" for \"{}\" in "
                                           "patch \"{}\", error: \"{}\"\n"
                                           "If the patch was working on earlier versions, then it "
                                           "was using a format that shadPS4 handled incorrectly, "
                                           "and the patch should instead be fixed.",
                                           patchValue, address, currentPatchName, e.what());
                            }
                        }

                        bool littleEndian = false;
                        if (type == "bytes16" || type == "bytes32" || type == "bytes64") {
                            littleEndian = true;
                        }

                        MemoryPatcher::PatchMask patchMask = MemoryPatcher::PatchMask::None;
                        int maskOffsetValue = 0;

                        if (type == "mask")
                            patchMask = MemoryPatcher::PatchMask::Mask;

                        if (type == "mask_jump32")
                            patchMask = MemoryPatcher::PatchMask::Mask_Jump32;

                        if ((type == "mask" || type == "mask_jump32") && !maskOffsetStr.empty()) {
                            maskOffsetValue = std::stoi(maskOffsetStr, 0, 10);
                        }

                        const patchInfo patch = {
                            .gameSerial = "*",
                            .modNameStr = currentPatchName,
                            .offsetStr = address,
                            .valueStr = patchValue,
                            .targetStr = targetStr,
                            .sizeStr = sizeStr,
                            .littleEndian = littleEndian,
                            .patchMask = patchMask,
                            .maskOffset = maskOffsetValue,
                        };
                        MemoryPatcher::PatchMemory(patch);
                    }
                }
            }
        }
    } else {
        LOG_ERROR(Loader, "Could not parse patch XML: {}", result.description());
    }
}

// Reads a whole string as one hex number; no sign, space or other character is accepted.
static std::optional<u64> ParseHex(std::string_view text) {
    u64 value = 0;
    const char* const end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value, 16);
    if (text.empty() || ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

static std::optional<std::vector<u8>> ParseHexBytes(std::string_view text) {
    if (text.empty() || text.size() % 2 != 0) {
        return std::nullopt;
    }
    std::vector<u8> bytes;
    bytes.reserve(text.size() / 2);
    for (size_t i = 0; i < text.size(); i += 2) {
        const auto byte = ParseHex(text.substr(i, 2));
        if (!byte) {
            return std::nullopt;
        }
        bytes.push_back(static_cast<u8>(*byte));
    }
    return bytes;
}

// Applies the patch file the Overtime app writes (nhl24.overtime.xml). It has the layout of
// nhl24.xml, but a program makes it for one exact eboot, so it is read strictly: only Type="bytes"
// lines, and Expect="<hex>" on a line (optional) is what must be at the address before anything is
// written. An entry is applied whole or not at all.
static void ApplyOvertimePatches(const std::filesystem::path& path) {
    constexpr u64 AddressBase = 0x400000;

    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return;
    }

    pugi::xml_document doc;
    const pugi::xml_parse_result result = doc.load_file(path.c_str());
    if (!result) {
        LOG_ERROR(Loader, "Overtime patches: nhl24.overtime.xml could not be read ({}), ignored",
                  result.description());
        return;
    }

    // The image has unmapped gaps between its segments, so an address inside it is not enough.
    std::vector<std::pair<VAddr, u64>> ranges;
    Core::Memory::Instance()->ForEachReadableRange(
        [&](VAddr base, u64 size) { ranges.emplace_back(base, size); });
    const auto is_in_image = [&](u64 offset, u64 size) {
        if (offset > g_eboot_image_size || size > g_eboot_image_size - offset) {
            return false;
        }
        const VAddr address = g_eboot_address + offset;
        return std::ranges::any_of(ranges, [&](const auto& range) {
            return address >= range.first && address + size <= range.first + range.second;
        });
    };

    struct Write {
        u64 offset;
        std::vector<u8> value;
    };
    const std::string_view app_version =
        Common::Singleton<PSF>::Instance()->GetString("APP_VER").value_or("Unknown version");

    // Fills `writes` and returns an empty string, or returns why the entry cannot be applied.
    const auto check_entry = [&](const pugi::xml_node& entry,
                                 std::vector<Write>& writes) -> std::string {
        const std::string_view entry_version = entry.attribute("AppVer").value();
        const std::string_view entry_elf = entry.attribute("AppElf").value();
        if (entry_version != app_version) {
            return fmt::format("it is for game version {}, not {}", entry_version, app_version);
        }
        if (entry_elf != g_eboot_name) {
            return fmt::format("it is for {}, not {}", entry_elf, g_eboot_name);
        }
        for (const pugi::xml_node& line : entry.child("PatchList").children()) {
            const std::string_view address_text = line.attribute("Address").value();
            if (std::string_view{line.name()} != "Line" ||
                std::string_view{line.attribute("Type").value()} != "bytes") {
                return fmt::format("the line at \"{}\" is not a Line of Type bytes", address_text);
            }
            std::string_view digits = address_text;
            if (digits.starts_with("0x") || digits.starts_with("0X")) {
                digits.remove_prefix(2);
            }
            const auto address = ParseHex(digits);
            auto value = ParseHexBytes(line.attribute("Value").value());
            if (!address || !value) {
                return fmt::format("the address or value of the line at \"{}\" is not hex",
                                   address_text);
            }
            if (*address < AddressBase || !is_in_image(*address - AddressBase, value->size())) {
                return fmt::format("{} is outside the loaded game", address_text);
            }
            const u64 offset = *address - AddressBase;
            if (const pugi::xml_attribute expect_text = line.attribute("Expect")) {
                const auto expect = ParseHexBytes(expect_text.value());
                if (!expect) {
                    return fmt::format("Expect of the line at \"{}\" is not hex", address_text);
                }
                if (!is_in_image(offset, expect->size()) ||
                    std::memcmp(reinterpret_cast<const void*>(g_eboot_address + offset),
                                expect->data(), expect->size()) != 0) {
                    return fmt::format("the bytes at {} are not the expected ones", address_text);
                }
            }
            writes.push_back({offset, std::move(*value)});
        }
        return writes.empty() ? "it has no lines" : "";
    };

    for (const pugi::xml_node& entry : doc.child("Patch").children("Metadata")) {
        if (std::string_view{entry.attribute("isEnabled").value()} != "true") {
            continue;
        }
        const std::string_view name = entry.attribute("Name").value();
        std::vector<Write> writes;
        const std::string problem = check_entry(entry, writes);
        if (!problem.empty()) {
            LOG_ERROR(Loader, "Overtime patch skipped: {}: {}", name, problem);
            continue;
        }
        for (const Write& write : writes) {
            std::memcpy(reinterpret_cast<void*>(g_eboot_address + write.offset),
                        write.value.data(), write.value.size());
        }
        LOG_INFO(Loader, "Overtime patch applied: {}: {} lines", name, writes.size());
    }
}

typedef void (PS4_SYSV_ABI *UIInsertFn)(void* map, const char* key, const char* val);
static UIInsertFn s_orig_ui_insert = nullptr;

static void PS4_SYSV_ABI Hook_UIInsert(void* map, const char* key, const char* val) {
    static thread_local UtahBranding::MapState state;
    static const bool log_all = [] {
        const char* v = std::getenv("NHLPORT_UI_LOG");
        return v && *v && *v != '0';
    }();
    if (key != nullptr && reinterpret_cast<uintptr_t>(key) >= 0x10000 &&
        (val == nullptr || reinterpret_cast<uintptr_t>(val) >= 0x10000)) {
        const char* orig_val = val;
        val = UtahBranding::Rewrite(state, map, key, val);
        if (val != orig_val) {
            LOG_INFO(Loader, "UIInsert override: key='{}', val='{}' -> '{}'", key,
                     orig_val ? orig_val : "<null>", val);
        } else if (log_all && state.is_utah) {
            LOG_INFO(Loader, "UIInsert (Utah map {:#x}): key='{}', val='{}'",
                     reinterpret_cast<uintptr_t>(map), key, val ? val : "<null>");
        }
    }
    s_orig_ui_insert(map, key, val);
}

#ifndef _WIN32
// Protection flags of the mapping that holds `addr`, read from /proc/self/maps.
static bool PageProtection(uintptr_t addr, int& prot) {
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        uintptr_t lo = 0;
        uintptr_t hi = 0;
        char perms[5] = {};
        if (std::sscanf(line.c_str(), "%lx-%lx %4s", &lo, &hi, perms) != 3) {
            continue;
        }
        if (addr >= lo && addr < hi) {
            prot = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) |
                   (perms[2] == 'x' ? PROT_EXEC : 0);
            return true;
        }
    }
    return false;
}

// Writes `size` bytes of code at `target`, making each host page writable only for the copy and
// putting back the protection it had.
static bool WriteCode(uintptr_t target, const void* src, size_t size) {
    const uintptr_t page = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    const uintptr_t first = target & ~(page - 1);
    const uintptr_t last = (target + size - 1) & ~(page - 1);
    std::vector<int> old;
    for (uintptr_t p = first; p <= last; p += page) {
        int prot = 0;
        if (!PageProtection(p, prot)) {
            return false;
        }
        old.push_back(prot);
    }
    for (uintptr_t p = first; p <= last; p += page) {
        if (mprotect(reinterpret_cast<void*>(p), page, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            return false;
        }
    }
    std::memcpy(reinterpret_cast<void*>(target), src, size);
    size_t i = 0;
    for (uintptr_t p = first; p <= last; p += page, ++i) {
        mprotect(reinterpret_cast<void*>(p), page, old[i]);
    }
    __builtin___clear_cache(reinterpret_cast<char*>(target),
                            reinterpret_cast<char*>(target + size));
    return true;
}
#endif

static void InstallUtahBrandingHook() {
    if (g_game_serial != "CUSA37933" && !g_game_serial.empty()) {
        return;
    }
    if (g_eboot_address == 0) {
        return;
    }

    // The UI-insert function has the same prologue in every known APP_VER; only its offset in
    // the eboot image differs. 01.00 (CUSA37933 base) and 01.60 are both supported.
    struct HookTarget {
        const char* label;
        uintptr_t offset;
    };
    static constexpr HookTarget kTargets[] = {
        {"01.00", 0x25e9580},
        {"01.60", 0x256cab0},
    };
    static const uint8_t expected_prologue[17] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28
    };

    uintptr_t target = 0;
    const char* target_label = nullptr;
    uintptr_t target_offset = 0;
    for (const auto& entry : kTargets) {
        const uintptr_t candidate = g_eboot_address + entry.offset;
        if (std::memcmp(reinterpret_cast<const void*>(candidate), expected_prologue,
                        sizeof(expected_prologue)) == 0) {
            target = candidate;
            target_label = entry.label;
            target_offset = entry.offset;
            break;
        }
        LOG_WARNING(Loader, "Utah branding hook: prologue mismatch for APP_VER {} at {:#x} (offset {:#x})",
                    entry.label, candidate, entry.offset);
    }
    if (target == 0) {
        LOG_WARNING(Loader, "Utah branding hook: no matching APP_VER target, skipping hook");
        return;
    }

    // Allocate executable trampoline buffer
#ifdef _WIN32
    uint8_t* trampoline = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)
    );
#else
    void* mapped = mmap(nullptr, 64, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t* trampoline = mapped == MAP_FAILED ? nullptr : static_cast<uint8_t*>(mapped);
#endif
    if (!trampoline) {
        LOG_ERROR(Loader, "Utah branding hook: failed to allocate trampoline memory");
        return;
    }

    // Copy stolen 17 bytes to trampoline
    std::memcpy(trampoline, reinterpret_cast<const void*>(target), 17);

    // Append 14-byte 64-bit indirect jump back to target + 17
    trampoline[17] = 0xFF;
    trampoline[18] = 0x25;
    trampoline[19] = 0x00;
    trampoline[20] = 0x00;
    trampoline[21] = 0x00;
    trampoline[22] = 0x00;
    uint64_t ret_addr = static_cast<uint64_t>(target + 17);
    std::memcpy(&trampoline[23], &ret_addr, sizeof(ret_addr));

#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), trampoline, 31);
#else
    if (mprotect(trampoline, 64, PROT_READ | PROT_EXEC) != 0) {
        LOG_ERROR(Loader, "Utah branding hook: could not make the trampoline executable");
        munmap(trampoline, 64);
        return;
    }
#endif
    s_orig_ui_insert = reinterpret_cast<UIInsertFn>(trampoline);

    // Overwrite target with 14-byte 64-bit jump to Hook_UIInsert + 3 NOPs
    uint8_t jump_code[17];
    jump_code[0] = 0xFF;
    jump_code[1] = 0x25;
    jump_code[2] = 0x00;
    jump_code[3] = 0x00;
    jump_code[4] = 0x00;
    jump_code[5] = 0x00;
    uint64_t hook_addr = reinterpret_cast<uint64_t>(&Hook_UIInsert);
    std::memcpy(&jump_code[6], &hook_addr, sizeof(hook_addr));
    jump_code[14] = 0x90;
    jump_code[15] = 0x90;
    jump_code[16] = 0x90;

#ifdef _WIN32
    DWORD old_protect;
    if (!VirtualProtect(reinterpret_cast<void*>(target), 17, PAGE_EXECUTE_READWRITE,
                        &old_protect)) {
        LOG_ERROR(Loader, "Utah branding hook: VirtualProtect failed at target");
        return;
    }
    std::memcpy(reinterpret_cast<void*>(target), jump_code, sizeof(jump_code));
    VirtualProtect(reinterpret_cast<void*>(target), 17, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), 17);
#else
    if (!WriteCode(target, jump_code, sizeof(jump_code))) {
        LOG_ERROR(Loader, "Utah branding hook: could not write the jump at target");
        s_orig_ui_insert = nullptr;
        munmap(trampoline, 64);
        return;
    }
#endif

    LOG_INFO(Loader, "Utah branding hook successfully installed for APP_VER {} at target {:#x} (offset {:#x}) -> trampoline {:#x}",
             target_label, target, target_offset, reinterpret_cast<uintptr_t>(trampoline));
}


// Copies guest memory without faulting. Returns false if part of the range is no longer mapped or readable;
// `got` is then the number of bytes copied before the problem.
static bool SafeReadMemory(VAddr src, void* dst, size_t size, size_t& got) {
#ifdef _WIN32
    SIZE_T copied = 0;
    const BOOL ok = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(src), dst, size, &copied);
    got = static_cast<size_t>(copied);
    return ok != FALSE;
#else
    // process_vm_readv on our own pid fails with EFAULT on an unmapped page instead of raising
    // SIGSEGV.
    iovec local{dst, size};
    iovec remote{reinterpret_cast<void*>(src), size};
    const ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    got = n > 0 ? static_cast<size_t>(n) : 0;
    return n >= 0 && static_cast<size_t>(n) == size;
#endif
}

static bool ScanAndPatchUtahUniforms() {
    auto* mem = Core::Memory::Instance();
    if (!mem) return false;

    static const uint8_t sig403[8] = {0x6e, 0x58, 0x40, 0x37, 0x28, 0x03, 0x01, 0x00};
    static const uint8_t sig457[8] = {0x7e, 0x58, 0x40, 0x3f, 0x94, 0x03, 0x01, 0x00};
    static const uint8_t sig635[8] = {0x7e, 0x58, 0x40, 0x3f, 0xf8, 0x04, 0x01, 0x00};

    constexpr size_t stride_457 = (457 - 403) * 172;
    constexpr size_t stride_635 = (635 - 403) * 172;
    constexpr size_t required_span = stride_635 + 172;

    bool patched = false;

    // Searches one copied chunk and patches any match in the live memory it came from.
    const auto scan_buffer = [&](const uint8_t* b, size_t n, VAddr addr0) {
        if (n < required_span) return;
        const uint8_t* const last = b + n - required_span;
        for (const uint8_t* cur = b; cur <= last; ++cur) {
            cur = static_cast<const uint8_t*>(std::memchr(cur, 0x6e, static_cast<size_t>(last - cur) + 1));
            if (!cur) break;
            if (std::memcmp(cur, sig403, 8) != 0 || std::memcmp(cur + stride_457, sig457, 8) != 0 ||
                std::memcmp(cur + stride_635, sig635, 8) != 0) {
                continue;
            }
            if (cur[8] == 0xf0 && cur[9] == 0x28 && cur[stride_457 + 8] == 0xf0 &&
                cur[stride_457 + 9] == 0xe0 && cur[stride_635 + 8] == 0xf0 && cur[stride_635 + 9] == 0x28) {
                patched = true;
                continue;
            }

            uint8_t* target = reinterpret_cast<uint8_t*>(addr0 + static_cast<VAddr>(cur - b));
            static const uint8_t patch403[2] = {0xf0, 0x28};
            static const uint8_t patch457[2] = {0xf0, 0xe0};
            static const uint8_t patch635[2] = {0xf0, 0x28};
#ifdef _WIN32
            DWORD old_protect;
            if (VirtualProtect(target, required_span, PAGE_EXECUTE_READWRITE, &old_protect)) {
                const HANDLE self = GetCurrentProcess();
                SIZE_T written = 0;
                const bool ok = WriteProcessMemory(self, target + 8, patch403, 2, &written) &&
                                WriteProcessMemory(self, target + stride_457 + 8, patch457, 2, &written) &&
                                WriteProcessMemory(self, target + stride_635 + 8, patch635, 2, &written);
                VirtualProtect(target, required_span, old_protect, &old_protect);
                if (ok) {
                    LOG_INFO(Loader, "Utah uniform patch: successfully forced in-memory yUAn JOlt=120 at {:#x}",
                             reinterpret_cast<uintptr_t>(target));
                    patched = true;
                }
            }
#else
            const auto t = reinterpret_cast<uintptr_t>(target);
            if (WriteCode(t + 8, patch403, 2) && WriteCode(t + stride_457 + 8, patch457, 2) &&
                WriteCode(t + stride_635 + 8, patch635, 2)) {
                LOG_INFO(Loader,
                         "Utah uniform patch: successfully forced in-memory yUAn JOlt=120 at {:#x}",
                         t);
                patched = true;
            }
#endif
        }
    };

    // Snapshot the mapped ranges and release the memory manager's lock before scanning.
    // ForEachReadableRange keeps the lock shared for as long as its callback runs, and searching every
    // mapped byte that way took about 0.9 s each round. The game maps, unmaps and protects guest memory
    // constantly while it loads, and every one of those calls waited for the scan, so the whole game froze for
    // 0.4-1.3 s about every 3 s. The ranges are read in chunks through SafeReadMemory instead, which fails
    // without faulting if a range was unmapped after the snapshot.
    std::vector<std::pair<VAddr, u64>> ranges;
    mem->ForEachReadableRange([&](VAddr base, u64 size) {
        if (size >= required_span) {
            ranges.emplace_back(base, size);
        }
    });

    constexpr size_t kChunk = 1u << 20;
    std::vector<uint8_t> buf(kChunk);
    for (const auto& [base, size] : ranges) {
        u64 off = 0;
        while (off + required_span <= size) {
            const size_t want = static_cast<size_t>(std::min<u64>(kChunk, size - off));
            size_t got = 0;
            const bool ok = SafeReadMemory(base + off, buf.data(), want, got);
            scan_buffer(buf.data(), got, base + off);
            if (!ok) {
                // Part of the chunk is unreadable now: carry on after the bad page.
                off = ((base + off + got + 0x1000) & ~u64{0xfff}) - base;
                continue;
            }
            if (off + want >= size) {
                break;
            }
            // Overlap the next chunk so a match that straddles the boundary is still found.
            off += want - required_span + 1;
        }
    }

    return patched;
}

static void StartUtahUniformMonitor() {
    static std::atomic<bool> s_monitor_started{false};
    if (s_monitor_started.exchange(true)) {
        return;
    }
    std::thread([]() {
        for (int i = 0; i < 300; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            ScanAndPatchUtahUniforms();
        }
    }).detach();
}

// nhlport: the size the game draws at. It is a Frostbite settings block in the game's data, 1.0f 1.0f
// 0 0 | width height | 0 0 | 3840 2160, found once in 01.00 and once in 01.60 (signature: NHL24PC V3.2
// by LEVASTAK, GPL-2.0). Only the copy in memory is changed, never eboot.bin.
// NHLPORT_RENDER_RES=1280x720, 1920x1080, 2560x1440 or 3840x2160; not set: nothing is touched.
static void ApplyRenderResolution() {
    const char* env = std::getenv("NHLPORT_RENDER_RES");
    if (env == nullptr || *env == '\0') {
        return;
    }
    const auto size = NhlLimits::ParseRenderResolution(env);
    if (!size) {
        LOG_ERROR(Loader, "NHLPORT_RENDER_RES={} is not a known size, nothing changed", env);
        return;
    }
    static const std::string signature =
        "00 00 80 3F 00 00 80 3F 00 00 00 00 00 00 00 00 ?? ?? ?? ?? ?? ?? ?? ?? "
        "00 00 00 00 00 00 00 00 00 0F 00 00 70 08 00 00";
    u32 matches = 0;
    const uintptr_t match = PatternScan(signature, &matches);
    if (ClassifyPatternMatch(match, matches) != PatternMatchResult::Unique) {
        LOG_ERROR(Loader, "Render resolution not changed: its place was found {} times in {}",
                  matches, g_eboot_name);
        return;
    }
    u32 old[2];
    std::memcpy(old, reinterpret_cast<const void*>(match + 16), sizeof(old));
    const u32 now[2] = {size->width, size->height};
    std::memcpy(reinterpret_cast<void*>(match + 16), now, sizeof(now));
    LOG_INFO(Loader, "Render resolution {}x{} (was {}x{}), Address {:#x}", now[0], now[1], old[0],
             old[1], match + 16 - g_eboot_address + 0x400000);
}

void OnGameLoaded() {
    std::filesystem::path patch_dir = Common::FS::GetUserPath(Common::FS::PathType::PatchesDir);
    if (!patch_file.empty()) {

        auto file_path = (patch_dir / patch_file).native();
        if (std::filesystem::exists(patch_file)) {
            ApplyPatchesFromXML(patch_file);
        } else {
            ApplyPatchesFromXML(file_path);
        }
    } else if (EmulatorState::GetInstance()->IsAutoPatchesLoadEnabled()) {
        for (auto const& repo : std::filesystem::directory_iterator(patch_dir)) {
            if (!repo.is_directory()) {
                continue;
            }

            const auto files_json_path = repo.path() / "files.json";

            if (!std::filesystem::is_regular_file(files_json_path)) {
                LOG_ERROR(Loader, "The folder '{}' does not contain the files.json file.",
                          repo.path().filename().string());
                continue;
            }

            std::ifstream json_file{files_json_path};
            nlohmann::json available_patches;

            if (!json_file.is_open()) {
                LOG_ERROR(Loader, "Could not open patch index: {}", files_json_path.string());
                continue;
            }

            try {
                available_patches = nlohmann::json::parse(json_file);
            } catch (const nlohmann::json::parse_error& e) {
                LOG_ERROR(Loader, "Could not parse patch index {}: {}", files_json_path.string(),
                          e.what());
                continue;
            }

            std::filesystem::path game_patch_file;
            for (auto const& [filename, serials] : available_patches.items()) {
                if (std::find(serials.begin(), serials.end(), g_game_serial) != serials.end()) {
                    game_patch_file = repo.path() / filename;
                    break;
                }
            }
            if (std::filesystem::exists(game_patch_file)) {
                ApplyPatchesFromXML(game_patch_file);
            }
        }
    }
    ApplyPendingPatches();
    ApplyRenderResolution();
    ApplyOvertimePatches(patch_dir / "nhl24.overtime.xml");
    InstallUtahBrandingHook();
    ScanAndPatchUtahUniforms();
    StartUtahUniformMonitor();
}

void AddPatchToQueue(const patchInfo& patchToAdd) {
    if (patches_applied) {
        PatchMemory(patchToAdd);
        return;
    }
    pending_patches.push_back(patchToAdd);
}

void ApplyPendingPatches() {
    patches_applied = true;
    for (size_t i = 0; i < pending_patches.size(); ++i) {
        const patchInfo& currentPatch = pending_patches[i];

        if (currentPatch.gameSerial != "*" && currentPatch.gameSerial != g_game_serial)
            continue;

        PatchMemory(currentPatch);
    }

    pending_patches.clear();
}

void PatchMemory(const patchInfo& patch) {
    // Send a request to modify the process memory.
    void* cheatAddress = nullptr;

    if (patch.patchMask == PatchMask::None) {
        if (patch.isOffset) {
            cheatAddress =
                reinterpret_cast<void*>(g_eboot_address + std::stoi(patch.offsetStr, 0, 16));
        } else {
            cheatAddress = reinterpret_cast<void*>(g_eboot_address +
                                                   (std::stoi(patch.offsetStr, 0, 16) - 0x400000));
        }
    }

    if (patch.patchMask == PatchMask::Mask) {
        // A signature that is not in this eboot (another game version or dump) must not be
        // written at address 0 + Offset: that crashed the game at its start.
        u32 matches = 0;
        const uintptr_t match = PatternScan(patch.offsetStr, &matches);
        const auto result = ClassifyPatternMatch(match, matches);
        if (result == PatternMatchResult::Missing) {
            LOG_ERROR(Loader, "Patch {} not applied: its signature {} is not in {}",
                      patch.modNameStr, patch.offsetStr, g_eboot_name);
            return;
        }
        if (result == PatternMatchResult::Ambiguous) {
            LOG_WARNING(Loader,
                        "Patch {} not applied: its signature {} is in {} places of {} (expected "
                        "one)",
                        patch.modNameStr, patch.offsetStr, matches, g_eboot_name);
            return;
        }
        cheatAddress = reinterpret_cast<void*>(match + patch.maskOffset);
    }

    if (patch.patchMask == PatchMask::Mask_Jump32) {
        int jumpSize = std::stoi(patch.sizeStr);

        constexpr int MAX_PATTERN_LENGTH = 256;
        if (jumpSize < 5) {
            LOG_ERROR(Loader, "Jump size must be at least 5 bytes");
            return;
        }
        if (jumpSize > MAX_PATTERN_LENGTH) {
            LOG_ERROR(Loader, "Jump size must be no more than {} bytes.", MAX_PATTERN_LENGTH);
            return;
        }

        // Find both patterns before writing anything: a missing, repeated or invalid entry must
        // change nothing.
        u32 baseMatches = 0;
        const uintptr_t baseAddress = PatternScan(patch.offsetStr, &baseMatches);
        const auto baseResult = ClassifyPatternMatch(baseAddress, baseMatches);
        if (baseResult == PatternMatchResult::Missing) {
            LOG_ERROR(Loader, "PatternScan failed for mask_jump32 with pattern: {}",
                      patch.offsetStr);
            return;
        }
        if (baseResult == PatternMatchResult::Ambiguous) {
            LOG_WARNING(Loader,
                        "Patch {} not applied: its base signature {} is in {} places of {} "
                        "(expected one)",
                        patch.modNameStr, patch.offsetStr, baseMatches, g_eboot_name);
            return;
        }

        u32 targetMatches = 0;
        const uintptr_t jump_target = PatternScan(patch.targetStr, &targetMatches);
        const auto targetResult = ClassifyPatternMatch(jump_target, targetMatches);
        if (targetResult == PatternMatchResult::Missing) {
            LOG_ERROR(Loader, "PatternScan failed to Target with pattern: {}", patch.targetStr);
            return;
        }
        if (targetResult == PatternMatchResult::Ambiguous) {
            LOG_WARNING(Loader,
                        "Patch {} not applied: its target signature {} is in {} places of {} "
                        "(expected one)",
                        patch.modNameStr, patch.targetStr, targetMatches, g_eboot_name);
            return;
        }

        // Converts the Value attribute to a byte array (payload)
        std::vector<u8> payload;
        for (size_t i = 0; i < patch.valueStr.length(); i += 2) {
            std::string tempStr = patch.valueStr.substr(i, 2);
            const char* byteStr = tempStr.c_str();
            char* endPtr;
            unsigned int byteVal = std::strtoul(byteStr, &endPtr, 16);

            if (endPtr != byteStr + 2) {
                LOG_ERROR(Loader, "Invalid byte in Value: {}", patch.valueStr.substr(i, 2));
                return;
            }
            payload.push_back(static_cast<u8>(byteVal));
        }

        const uintptr_t patchAddress = baseAddress + patch.maskOffset;

        // Fills the original region (jumpSize bytes) with NOPs
        std::vector<u8> nopBytes(jumpSize, 0x90);
        std::memcpy(reinterpret_cast<void*>(patchAddress), nopBytes.data(), nopBytes.size());

        // Calculates the end of the code cave (where the return jump will be inserted)
        uintptr_t code_cave_end = jump_target + payload.size();

        // Write the payload to the code cave, from jump_target
        std::memcpy(reinterpret_cast<void*>(jump_target), payload.data(), payload.size());

        // Inserts the initial jump in the original region to divert to the code cave
        u8 jumpInstruction[5];
        jumpInstruction[0] = 0xE9;
        s32 relJump = static_cast<s32>(jump_target - patchAddress - 5);
        std::memcpy(&jumpInstruction[1], &relJump, sizeof(relJump));
        std::memcpy(reinterpret_cast<void*>(patchAddress), jumpInstruction,
                    sizeof(jumpInstruction));

        // Inserts jump back at the end of the code cave to resume execution after patching
        u8 jumpBack[5];
        jumpBack[0] = 0xE9;
        // Calculates the relative offset to return to the instruction immediately following the
        // overwritten region
        s32 target_return = static_cast<s32>((patchAddress + jumpSize) - (code_cave_end + 5));
        std::memcpy(&jumpBack[1], &target_return, sizeof(target_return));
        std::memcpy(reinterpret_cast<void*>(code_cave_end), jumpBack, sizeof(jumpBack));

        LOG_INFO(Loader,
                 "Applied Patch mask_jump32: {}, PatchAddress: {:#x}, JumpTarget: {:#x}, "
                 "CodeCaveEnd: {:#x}, JumpSize: {}",
                 patch.modNameStr, patchAddress, jump_target, code_cave_end, jumpSize);
        return;
    }

    if (cheatAddress == nullptr) {
        LOG_ERROR(Loader, "Failed to get address for patch {}", patch.modNameStr);
        return;
    }

    std::vector<unsigned char> bytePatch;

    for (size_t i = 0; i < patch.valueStr.length(); i += 2) {
        unsigned char byte = static_cast<unsigned char>(
            std::strtol(patch.valueStr.substr(i, 2).c_str(), nullptr, 16));

        bytePatch.push_back(byte);
    }

    if (patch.littleEndian) {
        std::reverse(bytePatch.begin(), bytePatch.end());
    }

    std::memcpy(cheatAddress, bytePatch.data(), bytePatch.size());

    // Address is in the patch files' convention (0x400000 + eboot offset), to compare with nhl24.xml.
    LOG_INFO(Loader, "Applied patch: {}, Offset: {:#x} (Address {:#x}), Value: {}", patch.modNameStr,
             (uintptr_t)cheatAddress, (uintptr_t)cheatAddress - g_eboot_address + 0x400000,
             patch.valueStr);
}

static std::vector<int32_t> PatternToByte(const std::string& pattern) {
    std::vector<int32_t> bytes;
    const char* start = pattern.data();
    const char* end = start + pattern.size();

    for (const char* current = start; current < end; ++current) {
        if (*current == '?') {
            ++current;
            if (*current == '?')
                ++current;
            bytes.push_back(-1);
        } else {
            bytes.push_back(strtoul(current, const_cast<char**>(&current), 16));
        }
    }

    return bytes;
}

// Finds the first place of the eboot image that matches the signature ("48 83 ?? 08"), or 0.
// `matches`, when given, gets the number of places that match; callers that write memory must
// pass it and act only when it is 1.
//
// The image has unmapped gaps between its segments, and reading one faults, so the image is read
// in chunks through SafeReadMemory, which stops at an unmapped page instead. A signature that is
// not in this eboot used to read on into such a gap and crash the game at its start.
uintptr_t PatternScan(const std::string& signature, u32* matches) {
    if (matches != nullptr) {
        *matches = 0;
    }
    const std::vector<int32_t> pattern = PatternToByte(signature);
    const size_t sig_size = pattern.size();
    if (sig_size == 0 || g_eboot_address == 0 || g_eboot_image_size < sig_size) {
        return 0;
    }

    uintptr_t first = 0;
    // Returns true when the scan can stop.
    const auto scan = [&](const u8* bytes, size_t size, uintptr_t address) {
        for (size_t i = 0; i + sig_size <= size; ++i) {
            bool found = true;
            for (size_t j = 0; j < sig_size; ++j) {
                if (pattern[j] != -1 && bytes[i + j] != pattern[j]) {
                    found = false;
                    break;
                }
            }
            if (!found) {
                continue;
            }
            if (first == 0) {
                first = address + i;
            }
            if (matches == nullptr) {
                return true; // the first match is all that was asked for
            }
            ++*matches;
        }
        return false;
    };

    constexpr u64 Chunk = 1u << 20;
    constexpr u64 Page = 0x1000;
    // The last sig_size - 1 bytes of a read stay in front of the next one, so a match across two
    // reads is found; they are dropped at an unmapped page.
    std::vector<u8> buffer(sig_size - 1 + Chunk);
    size_t carried = 0;
    const u64 size = g_eboot_image_size;
    u64 offset = 0;
    u64 limit = Chunk;
    while (offset < size) {
        const size_t want = static_cast<size_t>(std::min<u64>(limit, size - offset));
        size_t got = 0;
        const bool whole =
            SafeReadMemory(g_eboot_address + offset, buffer.data() + carried, want, got);
        got = std::min(got, want);
        if (got != 0) {
            if (scan(buffer.data(), carried + got, g_eboot_address + offset - carried)) {
                break;
            }
            const size_t keep = std::min(sig_size - 1, carried + got);
            std::memmove(buffer.data(), buffer.data() + carried + got - keep, keep);
            carried = keep;
            offset += got;
        }
        if (whole) {
            limit = Chunk;
            continue;
        }
        const u64 to_page_end = Page - ((g_eboot_address + offset) & (Page - 1));
        if (limit > to_page_end) {
            // A read can fail whole when only a later page of it is unmapped (process_vm_readv
            // does that): read up to the end of this page first.
            limit = to_page_end;
            continue;
        }
        // The page at offset is unmapped: carry on at the page after it.
        offset += to_page_end;
        carried = 0;
        limit = Chunk;
    }
    return first;
}

} // namespace MemoryPatcher
