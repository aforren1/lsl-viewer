// Lane scales: the value that one lane height of a stacked plot shows, one per group of
// channels with the same type and unit. No ImGui and no LSL, so tests/lane_scale_test.cpp can
// run it headless.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace lane_scale {

// A unit as an SI prefix times a base unit that has defaults. factor: the base-unit value of one
// `unit` (1e-6 for "uV"). factor 0: a unit without defaults ("a.u.", "counts", "%").
struct ParsedUnit {
    double      factor = 0.0;
    const char* base   = "";   // "V", "T", "T/m"
};

inline bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return true;
}
inline bool istarts(std::string_view s, std::string_view p) { return s.size() >= p.size() && iequals(s.substr(0, p.size()), p); }

inline std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && std::isspace((unsigned char)s.back()))  s.remove_suffix(1);
    return s;
}

inline ParsedUnit parseUnit(std::string_view u) {
    u = trim(u);
    if (u.empty()) return {};
    // Words, as the XDF EEG meta-data recommends ("microvolts"): any case, singular or plural.
    struct Word { const char* w; double f; };
    static constexpr Word kWordPrefix[] = { {"femto", 1e-15}, {"pico", 1e-12}, {"nano", 1e-9}, {"micro", 1e-6},
                                            {"milli", 1e-3},  {"kilo", 1e3},   {"", 1.0} };
    for (const Word& p : kWordPrefix) {
        if (!istarts(u, p.w)) continue;
        const std::string_view rest = u.substr(std::strlen(p.w));
        if (iequals(rest, "volt") || iequals(rest, "volts"))   return {p.f, "V"};
        if (iequals(rest, "tesla") || iequals(rest, "teslas")) return {p.f, "T"};
    }
    // Symbols: a case-sensitive prefix ("mV" is not "MV"), with both micro signs and "u".
    struct Sym { const char* s; double f; };
    static constexpr Sym kSymPrefix[] = { {"\xc2\xb5", 1e-6}, {"\xce\xbc", 1e-6}, {"f", 1e-15}, {"p", 1e-12},
                                          {"n", 1e-9}, {"u", 1e-6}, {"m", 1e-3}, {"k", 1e3}, {"", 1.0} };
    for (const Sym& p : kSymPrefix) {
        const std::size_t n = std::strlen(p.s);
        if (u.substr(0, n) != p.s) continue;
        const std::string_view rest = u.substr(n);
        if (rest == "V") return {p.f, "V"};
        if (rest == "T") return {p.f, "T"};
        if (rest == "T/m")  return {p.f, "T/m"};
        if (rest == "T/cm") return {p.f * 100.0, "T/m"};   // MNE shows gradiometers in fT/cm
    }
    return {};
}

// The lane scale a group starts with, in the group's own unit. 0: no default, so the viewer
// fits the scale to the first data. The values are MNE-Python's plot_raw scalings (a half range)
// times 7.5, rounded to 1-2-5, so that EEG keeps the 150 uV that this viewer always had. The
// LSL/XDF meta-data has no MEG convention, so magnetometers (OPM included) and gradiometers are
// known by their unit, whatever their type string is.
inline double defaultScale(std::string_view type, std::string_view unit) {
    const ParsedUnit p = parseUnit(unit);
    if (p.factor <= 0.0) return 0.0;
    double si = 0.0;
    if (std::strcmp(p.base, "T") == 0) {
        si = 1e-11;                                              // 10 pT
    } else if (std::strcmp(p.base, "T/m") == 0) {
        si = 2e-10;                                              // 200 pT/m
    } else {                                                     // V
        type = trim(type);
        if (iequals(type, "EEG"))                                si = 150e-6;
        else if (iequals(type, "EOG") || iequals(type, "HEOG") || iequals(type, "VEOG")) si = 1e-3;
        else if (iequals(type, "EMG"))                           si = 10e-3;
        else if (iequals(type, "ECG") || iequals(type, "EKG"))   si = 5e-3;
        else if (iequals(type, "SEEG") || iequals(type, "ECOG") || iequals(type, "IEEG") ||
                 iequals(type, "DBS") || iequals(type, "LFP"))   si = 1e-3;
        // Untyped microvolts: the default every microvolt channel had before types counted.
        else if (p.factor == 1e-6)                               si = 150e-6;
        // Untyped volts are anything from a microphone to a 5 V trigger line: fit the data.
    }
    return si / p.factor;
}

// How to show a value of `unit`: multiply by `mul` and print with `unit`. For units with
// defaults, the prefix makes the number of `ref` fall in [1, 1000): 1.5e-4 V shows as "150 uV"
// (with a micro sign). Other units show as they are.
struct DisplayUnit {
    double mul = 1.0;
    char   unit[24] = "";
};
inline DisplayUnit displayUnit(double ref, std::string_view unit) {
    DisplayUnit d;
    const ParsedUnit p = parseUnit(unit);
    if (p.factor <= 0.0 || !(ref > 0.0) || !std::isfinite(ref)) {
        const std::string_view t = trim(unit);
        const std::size_t n = std::min(t.size(), sizeof d.unit - 1);
        std::memcpy(d.unit, t.data(), n);
        d.unit[n] = '\0';
        return d;
    }
    struct Pre { int e; const char* s; };
    static constexpr Pre kPre[] = { {-15, "f"}, {-12, "p"}, {-9, "n"}, {-6, "\xc2\xb5"}, {-3, "m"}, {0, ""}, {3, "k"} };
    // Picked from the value as "%.3g" prints it: 999.7 uV prints as 1000, so it is 1 mV, not
    // "1e+03 uV". The small bias keeps an exact 1000 from rounding down in log10.
    char r[32];
    std::snprintf(r, sizeof r, "%.3g", ref * p.factor);
    const double si = std::atof(r);
    const int e = (int)std::floor(std::log10(si) / 3.0 + 1e-9) * 3;
    const Pre* pick = &kPre[0];
    for (const Pre& q : kPre) if (q.e <= e) pick = &q;
    d.mul = p.factor / std::pow(10.0, pick->e);
    std::snprintf(d.unit, sizeof d.unit, "%s%s", pick->s, p.base);
    return d;
}
// "150 uV" (micro sign), "10 pT", "3 a.u.".
inline void format(double v, std::string_view unit, char* buf, std::size_t n) {
    const DisplayUnit d = displayUnit(v, unit);
    std::snprintf(buf, n, d.unit[0] ? "%.3g %s" : "%.3g", v * d.mul, d.unit);
}
// A printf format for an ImGui widget that shows `unit` after the number. '%' is a unit too.
inline void widgetFormat(const DisplayUnit& d, const char* number, char* buf, std::size_t n) {
    std::size_t k = (std::size_t)std::snprintf(buf, n, "%s", number);
    if (d.unit[0] && k + 1 < n) buf[k++] = ' ';
    for (const char* c = d.unit; *c && k + 2 < n; ++c) {
        if (*c == '%') buf[k++] = '%';
        buf[k++] = *c;
    }
    if (k < n) buf[k] = '\0';
}

// The q quantile (0..1) of v[0, n), n > 0. Reorders v.
inline float quantile(float* v, int n, double q) {
    const int k = std::clamp((int)(q * (n - 1) + 0.5), 0, n - 1);
    std::nth_element(v, v + k, v + n);
    return v[k];
}

// How far one channel goes from 0, from the min/max of its summary bins: the larger magnitude of
// the 10th percentile of the minima and the 90th percentile of the maxima, so a spike or a short
// dropout does not count. From 0, not half the range: a lane draws its value around the lane
// center with no offset taken off, so a 0..5 V trigger line goes 5 V up from it, and a fit to half
// its range (2.5 V) ran its pulses into the next lane. A sparse signal (a trigger line that pulses
// in fewer than 10% of the bins) has nothing at those percentiles, so it takes its extremes: its
// pulses are the signal. 0 only for a channel at 0. `scratch` is reused (no allocation once grown).
inline float laneAmplitude(const double* mn, const double* mx, int n, std::vector<float>& scratch) {
    if (n <= 0) return 0.0f;
    scratch.resize((std::size_t)n);
    for (int i = 0; i < n; ++i) scratch[(std::size_t)i] = (float)mn[i];
    const float lo = quantile(scratch.data(), n, 0.10);
    const float lo0 = *std::min_element(scratch.begin(), scratch.begin() + n);
    for (int i = 0; i < n; ++i) scratch[(std::size_t)i] = (float)mx[i];
    const float hi = quantile(scratch.data(), n, 0.90);
    const float hi0 = *std::max_element(scratch.begin(), scratch.begin() + n);
    if (hi > lo) return std::max(std::fabs(lo), std::fabs(hi));
    return std::max(std::fabs(lo0), std::fabs(hi0));   // sparse; also a flat channel: its level
}

// The amplitude of a channel at its group scale, as a fraction of a lane: 0.4 leaves a gap
// between the traces of adjacent lanes.
constexpr float kFill = 0.4f;

// A group's scale from the amplitudes of its channels: the 90th percentile, so that one railed
// channel does not shrink all the others, and one flat channel does not count. 0: nothing to fit
// (no channel with a range). Reorders `amps` and drops the unusable values from it.
inline float groupScale(std::vector<float>& amps) {
    amps.erase(std::remove_if(amps.begin(), amps.end(), [](float a) { return !(a > 0.0f) || !std::isfinite(a); }),
               amps.end());
    if (amps.empty()) return 0.0f;
    return quantile(amps.data(), (int)amps.size(), 0.90) / kFill;
}

// Workspace text: the payload is a space-separated "k=v" list, so a type or a unit with a space,
// ':' or ';' (the separators below) goes in as %XX.
inline void appendEscaped(std::string& out, std::string_view s) {
    static const char* kHex = "0123456789ABCDEF";
    for (const char ch : s) {
        const unsigned char c = (unsigned char)ch;
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_' || c == '/') { out += ch; continue; }
        out += '%'; out += kHex[c >> 4]; out += kHex[c & 15];
    }
}
inline std::string unescape(std::string_view s) {
    std::string out;
    auto hex = [](char c) { return std::isdigit((unsigned char)c) ? c - '0' : std::toupper((unsigned char)c) - 'A' + 10; };
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            out += (char)(hex(s[i + 1]) * 16 + hex(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

struct Saved { std::string type, unit; float scale = 0.0f; };
// "type:unit:scale;" per group with a scale.
inline void appendSaved(std::string& out, std::string_view type, std::string_view unit, float scale) {
    appendEscaped(out, type); out += ':';
    appendEscaped(out, unit); out += ':';
    char b[32]; std::snprintf(b, sizeof b, "%.6g", scale);
    out += b; out += ';';
}
// The inverse of appendSaved over a whole list (up to the next space). Bad entries are skipped.
inline std::vector<Saved> parseSaved(std::string_view s) {
    std::vector<Saved> out;
    s = s.substr(0, s.find(' '));
    while (!s.empty()) {
        const std::size_t end = s.find(';');
        const std::string_view e = s.substr(0, end);
        s = end == std::string_view::npos ? std::string_view() : s.substr(end + 1);
        const std::size_t a = e.find(':');
        const std::size_t b = a == std::string_view::npos ? a : e.find(':', a + 1);
        if (b == std::string_view::npos) continue;
        const std::string num(e.substr(b + 1));
        const float v = (float)std::atof(num.c_str());
        if (!(v > 0.0f) || !std::isfinite(v)) continue;
        out.push_back({unescape(e.substr(0, a)), unescape(e.substr(a + 1, b - a - 1)), v});
    }
    return out;
}

}  // namespace lane_scale
