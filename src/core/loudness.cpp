#include "loudness.hpp"

#include "clo_refiner.hpp" // renderCloOnSignal
#include "common.hpp"      // readFileBytes / writeFileBytes

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace ntc {
namespace {

constexpr double kSampleRate = 44100.0;
constexpr double kPi = 3.14159265358979323846;
// NAM Loader's PLAY_SCALE: the chords at -15 dBFS peak ("hard playing
// measured at the pedal's input", OpenGP5 2026-11-17).
constexpr double kPlayScale = 0.17782794100389229;
// NAM Loader skips the first 50 ms of the render when measuring.
constexpr std::size_t kSkipSamples = 2205;
constexpr double kMaxGainDb = 40.0;

// --- CLO layout (see docs/Reference.md Appendix B) ---------------------------
constexpr std::size_t kDeclaredSizeOffset = 0x04;
constexpr std::size_t kCrcOffset = 0x08;
constexpr std::size_t kCrcDataOffset = 0x0C;
constexpr std::size_t kStartBOffset = 0x80;
constexpr std::size_t kCountBOffset = 0x84;
constexpr std::size_t kCoeffBase = 0x88;

std::uint32_t readLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8)
         | (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint16_t crc16Modbus(const std::uint8_t* data, std::size_t size) {
    std::uint16_t crc = 0xFFFFu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<std::uint16_t>(data[i]);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1u) ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001u) : static_cast<std::uint16_t>(crc >> 1);
    }
    return crc;
}

// Karplus-Strong string, ported from NAM Loader's calib_synth.py pluck().
void pluck(std::vector<double>& out, std::size_t start, int period, std::size_t length, std::uint32_t& state) {
    auto lcg = [&state]() {
        state = 1664525u * state + 1013904223u;
        return static_cast<double>(state) / 4294967296.0 - 0.5;
    };
    std::vector<double> buf(static_cast<std::size_t>(period));
    for (auto& v : buf) v = lcg();
    std::size_t i = 0;
    for (std::size_t n = 0; n < length && start + n < out.size(); ++n) {
        const double a = buf[i];
        const double b = buf[(i + 1) % buf.size()];
        out[start + n] += a;
        buf[i] = 0.4985 * (a + b);
        i = (i + 1) % buf.size();
    }
}

struct Biquad {
    double b0, b1, b2, a1, a2;
};

// ITU-R BS.1770 K-weighting for any sample rate (the libebur128 design:
// high shelf at ~1682 Hz, +4 dB, then a ~38 Hz high-pass). At 48 kHz this
// reproduces the coefficients NAM Loader hard-codes.
std::array<Biquad, 2> kWeighting(double fs) {
    std::array<Biquad, 2> f{};
    {
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        const double K = std::tan(kPi * f0 / fs);
        const double Vh = std::pow(10.0, G / 20.0);
        const double Vb = std::pow(Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        f[0] = {(Vh + Vb * K / Q + K * K) / a0, 2.0 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0,
                2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0};
    }
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773;
        const double K = std::tan(kPi * f0 / fs);
        const double a0 = 1.0 + K / Q + K * K;
        f[1] = {1.0, -2.0, 1.0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0};
    }
    return f;
}

double peakDb(const std::vector<float>& x, std::size_t skip) {
    double peak = 0.0;
    for (std::size_t i = skip; i < x.size(); ++i) peak = std::max(peak, std::abs(static_cast<double>(x[i])));
    return 20.0 * std::log10(peak + 1e-30);
}

} // namespace

std::vector<float> levelReferenceSignal44100() {
    // NAM Loader's chord list is written in string periods at 48 kHz; scale
    // them so the pitches (and string spacing) are the same at 44.1 kHz.
    constexpr int kChords[12][3] = {{218, 163, 109}, {146, 98, 73}, {436, 327, 245}, {97, 65, 49},
                                   {290, 218, 184}, {122, 91, 61}, {183, 137, 92}, {82, 61, 41},
                                   {326, 244, 163}, {109, 82, 55}, {245, 184, 123}, {73, 55, 41}};
    const std::size_t sr = static_cast<std::size_t>(kSampleRate);
    const double rateRatio = kSampleRate / 48000.0;
    std::vector<double> pl(6 * sr, 0.0);
    std::uint32_t state = 12345u;
    for (std::size_t k = 0; k < 12; ++k) {
        for (std::size_t j = 0; j < 3; ++j) {
            const int period = static_cast<int>(std::lround(kChords[k][j] * rateRatio));
            const std::size_t start = k * sr / 2 + static_cast<std::size_t>(std::lround(j * 720 * rateRatio));
            pluck(pl, start, period, sr, state);
        }
    }
    double peak = 0.0;
    for (double v : pl) peak = std::max(peak, std::abs(v));
    std::vector<float> out(3 * sr);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<float>(pl[i] / peak * 0.99 * kPlayScale);
    return out;
}

double kWeightedLevelDb(const std::vector<float>& x, double fs, std::size_t skipSamples) {
    const auto filters = kWeighting(fs);
    std::vector<double> y(x.begin(), x.end());
    for (const auto& f : filters) {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& v : y) {
            const double in = v;
            const double out = f.b0 * in + f.b1 * x1 + f.b2 * x2 - f.a1 * y1 - f.a2 * y2;
            x2 = x1; x1 = in; y2 = y1; y1 = out;
            v = out;
        }
    }
    if (skipSamples >= y.size()) return -std::numeric_limits<double>::infinity();
    double ms = 0.0;
    for (std::size_t i = skipSamples; i < y.size(); ++i) ms += y[i] * y[i];
    ms /= static_cast<double>(y.size() - skipSamples);
    return 10.0 * std::log10(ms + 1e-30);
}

bool measureCloLevel(const fs::path& clo, CloLevel& out, std::string& error) {
    std::vector<std::uint8_t> bytes;
    if (!readFileBytes(clo, bytes, error)) return false;
    if (bytes.size() < kCoeffBase || std::memcmp(bytes.data(), "VTSI", 4) != 0) {
        error = "Not a VTSI CLO: " + clo.string();
        return false;
    }
    std::vector<float> rendered;
    if (!renderCloOnSignal(clo, levelReferenceSignal44100(), rendered, error)) return false;
    out.levelDb = kWeightedLevelDb(rendered, kSampleRate, kSkipSamples);
    out.peakDb = peakDb(rendered, kSkipSamples);
    out.blockBTaps = readLe32(bytes.data() + kCountBOffset);
    return true;
}

bool scaleCloBlockB(const fs::path& source, const fs::path& destination, double gainLinear, std::string& error) {
    if (!std::isfinite(gainLinear) || gainLinear <= 0.0) {
        error = "Block B gain must be a positive, finite number.";
        return false;
    }
    std::vector<std::uint8_t> d;
    if (!readFileBytes(source, d, error)) return false;
    if (d.size() < kCoeffBase || std::memcmp(d.data(), "VTSI", 4) != 0) {
        error = "Not a VTSI CLO: " + source.string();
        return false;
    }
    const std::size_t declared = readLe32(d.data() + kDeclaredSizeOffset);
    const std::size_t startB = readLe32(d.data() + kStartBOffset);
    const std::size_t countB = readLe32(d.data() + kCountBOffset);
    if (declared < kCoeffBase || declared > d.size() || countB == 0
        || kCoeffBase + 4 * (startB + countB) > declared) {
        error = "Unexpected CLO layout (declared size / Block B extent) in " + source.string();
        return false;
    }
    // Refuse files whose stored CRC is already wrong: rewriting the CRC
    // would otherwise silently "bless" a corrupted file.
    const std::uint16_t storedCrc = static_cast<std::uint16_t>((d[kCrcOffset] << 8) | d[kCrcOffset + 1]);
    if (crc16Modbus(d.data() + kCrcDataOffset, declared - kCrcDataOffset) != storedCrc) {
        error = "CRC check failed on " + source.string() + " (file corrupted or not a supported CLO).";
        return false;
    }
    for (std::size_t i = 0; i < countB; ++i) {
        std::uint8_t* p = d.data() + kCoeffBase + 4 * (startB + i);
        float v = 0.0f;
        std::memcpy(&v, p, sizeof v);
        const double scaled = static_cast<double>(v) * gainLinear;
        if (!std::isfinite(scaled) || std::abs(scaled) > std::numeric_limits<float>::max()) {
            error = "Block B gain produced an out-of-range coefficient.";
            return false;
        }
        v = static_cast<float>(scaled);
        std::memcpy(p, &v, sizeof v);
    }
    const std::uint16_t crc = crc16Modbus(d.data() + kCrcDataOffset, declared - kCrcDataOffset);
    d[kCrcOffset] = static_cast<std::uint8_t>(crc >> 8);
    d[kCrcOffset + 1] = static_cast<std::uint8_t>(crc & 0xFFu);
    return writeFileBytes(destination, d.data(), d.size(), error);
}

bool levelClo(const fs::path& source, const fs::path& destination, const LevelRequest& request,
              LevelResult& result, std::string& error) {
    result = {};
    if (!measureCloLevel(source, result.before, error)) return false;

    std::optional<double> target = request.targetDb;
    if (!request.matchClo.empty()) {
        CloLevel reference;
        if (!measureCloLevel(request.matchClo, reference, error)) return false;
        result.matchedLevelDb = reference.levelDb;
        target = reference.levelDb;
    }

    double gainDb = target ? (*target - result.before.levelDb) : 0.0;
    gainDb += request.gainDb;
    if (request.peakCeilingDb) {
        const double peakRoom = *request.peakCeilingDb - result.before.peakDb;
        if (gainDb > peakRoom) {
            gainDb = peakRoom;
            result.peakLimited = true;
        }
    }
    gainDb = std::clamp(gainDb, -kMaxGainDb, kMaxGainDb);
    result.appliedGainDb = gainDb;

    if (!scaleCloBlockB(source, destination, std::pow(10.0, gainDb / 20.0), error)) return false;
    return measureCloLevel(destination, result.after, error);
}

} // namespace ntc
