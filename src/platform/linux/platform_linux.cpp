#include "platform.hpp"

// Linux implementation of the platform.hpp seam. wchar_t is 32-bit on
// Linux/glibc exactly as on macOS, so toUtf8/fromUtf8 are the same
// UTF-8 <-> UTF-32 conversions as src/platform/macos/platform_mac.cpp
// (copied verbatim rather than shared, to leave the macOS build untouched).

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ntc {

std::string toUtf8(const std::wstring& value) {
    std::string out;
    out.reserve(value.size());
    for (const wchar_t wc : value) {
        const std::uint32_t cp = static_cast<std::uint32_t>(wc);
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return {};
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

std::wstring fromUtf8(const std::string& value) {
    std::wstring out;
    out.reserve(value.size());
    std::size_t i = 0;
    const std::size_t n = value.size();
    while (i < n) {
        const std::uint32_t b0 = static_cast<unsigned char>(value[i]);
        std::uint32_t cp = 0;
        std::size_t extra = 0;
        std::uint32_t minCp = 0;
        if (b0 < 0x80u) { cp = b0; }
        else if ((b0 & 0xE0u) == 0xC0u) { cp = b0 & 0x1Fu; extra = 1; minCp = 0x80u; }
        else if ((b0 & 0xF0u) == 0xE0u) { cp = b0 & 0x0Fu; extra = 2; minCp = 0x800u; }
        else if ((b0 & 0xF8u) == 0xF0u) { cp = b0 & 0x07u; extra = 3; minCp = 0x10000u; }
        else return {};
        if (i + extra >= n) return {};
        for (std::size_t k = 1; k <= extra; ++k) {
            const std::uint32_t bk = static_cast<unsigned char>(value[i + k]);
            if ((bk & 0xC0u) != 0x80u) return {};
            cp = (cp << 6) | (bk & 0x3Fu);
        }
        if (extra != 0 && cp < minCp) return {};
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return {};
        out.push_back(static_cast<wchar_t>(cp));
        i += extra + 1;
    }
    return out;
}

fs::path executablePath() {
    std::error_code ec;
    fs::path resolved = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return {};
    return resolved;
}

std::string platformErrorMessage(const std::uint32_t code) {
    return std::strerror(static_cast<int>(code));
}

// Only `namtoclo tone3000 preview` uses this, and that command is macOS-only.
bool playAudioFileBlocking(const fs::path& /*wav*/, std::string& error) {
    error = "Audio preview playback is not implemented on Linux.";
    return false;
}

} // namespace ntc
