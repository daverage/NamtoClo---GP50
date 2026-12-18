#pragma once

// Output-level measurement and normalization for finished CLO files.
//
// Why this exists: the reconstructed official algorithm fits each CLO to
// 0.31 x the NAM's own output and never normalizes loudness, so a converted
// SnapTone inherits whatever level its capture was recorded at. NAM captures
// differ by 30 dB or more (OpenGP5 NAM Loader's measurements), which is why
// converted SnapTones often play much quieter than the factory models.
//
// Block B is the last, purely linear stage of the CLO signal path
// (Pre -> A -> P/K shaper -> Post -> B), so multiplying it by a constant
// changes output level only -- it cannot change tone or gain feel.
//
// The level metric is the method OpenGP5 NAM Loader uses for its "Normalize"
// option (compat/1.0/nam-loader/tools/a2r_export.py, MIT): render a fixed
// synthetic signal (Karplus-Strong plucked chords, peak -15 dBFS, "hard
// playing measured at the pedal's input") through the model, apply ITU-R
// BS.1770 K-weighting, and take the mean-square level in dB. Levels here are
// in this project's CLO render domain (renderCloOnSignal at unity gain), not
// device dBFS: the GP-5's internal scaling around the SnapTone block is not
// known. Use them as relative numbers -- pick a target by ear once, or match
// a CLO whose level you already like.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ntc {
namespace fs = std::filesystem;

// The plucked-chord test signal at 44.1 kHz, peak -15 dBFS, 3 seconds.
std::vector<float> levelReferenceSignal44100();

// K-weighted (BS.1770 pre-filter, no gating) mean-square level in dB of x at
// sample rate fs, ignoring the first skipSamples samples.
double kWeightedLevelDb(const std::vector<float>& x, double fs, std::size_t skipSamples = 0);

struct CloLevel {
    double levelDb = 0.0;   // K-weighted level of the test signal through the CLO
    double peakDb = 0.0;    // sample peak of the same render
    unsigned blockBTaps = 0;
};

// Renders the test signal through clo and measures its output level.
bool measureCloLevel(const fs::path& clo, CloLevel& out, std::string& error);

// Copies source to destination (which may be the same path) with Block B
// multiplied by gainLinear and the CRC recomputed. Works for any VTSI CLO
// size: GP-200 2048/1024-tap and GP-5/GP-50 512-tap.
bool scaleCloBlockB(const fs::path& source, const fs::path& destination, double gainLinear, std::string& error);

struct LevelRequest {
    // Exactly one of targetDb / matchClo selects the level; neither = only gainDb.
    std::optional<double> targetDb;
    fs::path matchClo;              // match the measured level of this CLO
    double gainDb = 0.0;            // added on top (or the whole change if no target)
    std::optional<double> peakCeilingDb; // optional cap on the render's peak
};

struct LevelResult {
    CloLevel before;
    CloLevel after;
    double appliedGainDb = 0.0;
    bool peakLimited = false;
    std::optional<double> matchedLevelDb; // level of matchClo, when used
};

// Measures source, computes the gain the request asks for (clamped to
// +/-40 dB like NAM Loader), and writes the result to destination.
bool levelClo(const fs::path& source, const fs::path& destination, const LevelRequest& request,
              LevelResult& result, std::string& error);

} // namespace ntc
