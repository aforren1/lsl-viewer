// Headless tests for src/lane_scale.hpp: unit parsing, default lane scales, SI display, the
// robust group fit, and the workspace text. Exits non-zero on failure.

#include "lane_scale.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;
#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            ++g_failures;                                                   \
            std::printf("  FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);   \
            std::printf(__VA_ARGS__);                                       \
            std::printf("\n");                                              \
        }                                                                   \
    } while (0)

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6 * std::max(std::fabs(a), std::fabs(b)); }

void units() {
    using lane_scale::parseUnit;
    struct Case { const char* u; double f; const char* base; };
    const Case cases[] = {
        {"microvolts", 1e-6, "V"}, {"Microvolt", 1e-6, "V"}, {"uV", 1e-6, "V"}, {"\xc2\xb5V", 1e-6, "V"},
        {"\xce\xbcV", 1e-6, "V"},  {"mV", 1e-3, "V"},        {"V", 1.0, "V"},   {" volts ", 1.0, "V"},
        {"millivolts", 1e-3, "V"}, {"nV", 1e-9, "V"},        {"T", 1.0, "T"},   {"fT", 1e-15, "T"},
        {"pT", 1e-12, "T"},        {"nT", 1e-9, "T"},        {"femtotesla", 1e-15, "T"},
        {"nanotesla", 1e-9, "T"},  {"T/m", 1.0, "T/m"},      {"fT/cm", 1e-13, "T/m"},
    };
    for (const Case& c : cases) {
        const auto p = parseUnit(c.u);
        CHECK(near(p.factor, c.f) && std::strcmp(p.base, c.base) == 0, "'%s' -> %g %s", c.u, p.factor, p.base);
    }
    for (const char* u : {"", "a.u.", "counts", "%", "MV", "deg", "Hz"})
        CHECK(parseUnit(u).factor == 0.0, "'%s' should have no defaults", u);
}

void defaults() {
    using lane_scale::defaultScale;
    CHECK(near(defaultScale("EEG", "microvolts"), 150.0), "EEG uV %g", defaultScale("EEG", "microvolts"));
    CHECK(near(defaultScale("eeg", "V"), 150e-6), "EEG V %g", defaultScale("eeg", "V"));
    CHECK(near(defaultScale("EOG", "uV"), 1000.0), "EOG %g", defaultScale("EOG", "uV"));
    CHECK(near(defaultScale("", "microvolts"), 150.0), "untyped uV keeps 150");
    CHECK(defaultScale("", "V") == 0.0, "untyped V fits the data");
    CHECK(defaultScale("AUX", "mV") == 0.0, "AUX mV fits the data");
    CHECK(near(defaultScale("MEG", "fT"), 1e4), "MEG fT %g", defaultScale("MEG", "fT"));
    CHECK(near(defaultScale("OPM", "nT"), 1e-2), "OPM nT %g", defaultScale("OPM", "nT"));
    CHECK(near(defaultScale("", "T"), 1e-11), "untyped T %g", defaultScale("", "T"));
    CHECK(near(defaultScale("GRAD", "fT/cm"), 2e3), "grad %g", defaultScale("GRAD", "fT/cm"));
    CHECK(defaultScale("EEG", "a.u.") == 0.0, "a.u. fits the data");
}

void display() {
    char b[48];
    auto fmt = [&](double v, const char* u) { lane_scale::format(v, u, b, sizeof b); return b; };
    CHECK(std::strcmp(fmt(150, "microvolts"), "150 \xc2\xb5V") == 0, "%s", b);
    CHECK(std::strcmp(fmt(1.5e-4, "V"), "150 \xc2\xb5V") == 0, "%s", b);
    CHECK(std::strcmp(fmt(0.015, "V"), "15 mV") == 0, "%s", b);
    CHECK(std::strcmp(fmt(1000, "uV"), "1 mV") == 0, "%s", b);
    CHECK(std::strcmp(fmt(1e-11, "T"), "10 pT") == 0, "%s", b);
    CHECK(std::strcmp(fmt(0.5, "nT"), "500 pT") == 0, "%s", b);
    CHECK(std::strcmp(fmt(3, "a.u."), "3 a.u.") == 0, "%s", b);
    CHECK(std::strcmp(fmt(3, ""), "3") == 0, "%s", b);
    CHECK(std::strcmp(fmt(9.997e-4, "V"), "1 mV") == 0, "%s", b);        // not "1e+03 uV"
    CHECK(std::strcmp(fmt(999.4, "uV"), "999 \xc2\xb5V") == 0, "%s", b);
    CHECK(std::strcmp(fmt(2e3, "fT/cm"), "200 pT/m") == 0, "%s", b);

    const auto d = lane_scale::displayUnit(25, "%");
    char f[32];
    lane_scale::widgetFormat(d, "%.3g", f, sizeof f);
    CHECK(std::strcmp(f, "%.3g %%") == 0, "%s", f);
}

void fit() {
    // A sine of amplitude 10 in 100 bins, with one huge spike: the spike does not count.
    std::vector<double> mn(100), mx(100);
    for (int i = 0; i < 100; ++i) { mn[i] = -10.0; mx[i] = 10.0; }
    mx[50] = 1e6;
    std::vector<float> scratch;
    const float a = lane_scale::laneAmplitude(mn.data(), mx.data(), 100, scratch);
    CHECK(near(a, 10.0), "sine %g", a);

    // An offset sine, 10 +/- 2 (filters off): the lane must hold 12 above its center, not 2.
    for (int i = 0; i < 100; ++i) { mn[i] = 8.0; mx[i] = 12.0; }
    CHECK(near(lane_scale::laneAmplitude(mn.data(), mx.data(), 100, scratch), 12.0), "offset sine");

    // A trigger line: 0 V, with 5 V pulses in 3 of 100 bins. Nothing at the percentiles, so the
    // extremes count: 5 V up from the center, so the pulses stay in their lane at the fill.
    for (int i = 0; i < 100; ++i) { mn[i] = 0.0; mx[i] = (i % 33 == 5) ? 5.0 : 0.0; }
    const float tr = lane_scale::laneAmplitude(mn.data(), mx.data(), 100, scratch);
    CHECK(near(tr, 5.0), "trigger %g", tr);
    for (int i = 0; i < 100; ++i) { mn[i] = 2.0; mx[i] = 2.0; }   // flat: its level
    CHECK(near(lane_scale::laneAmplitude(mn.data(), mx.data(), 100, scratch), 2.0), "flat at 2");
    for (int i = 0; i < 100; ++i) { mn[i] = 0.0; mx[i] = 0.0; }
    CHECK(lane_scale::laneAmplitude(mn.data(), mx.data(), 100, scratch) == 0.0f, "flat at 0");

    // 20 channels near 10, one railed, one flat: the scale follows the many.
    std::vector<float> amps(20, 10.0f);
    amps.push_back(1e5f);
    amps.push_back(0.0f);
    const float s = lane_scale::groupScale(amps);
    CHECK(near(s, 10.0 / lane_scale::kFill), "group scale %g", s);

    std::vector<float> none{0.0f, NAN};
    CHECK(lane_scale::groupScale(none) == 0.0f, "nothing to fit");
}

void saved() {
    std::string s;
    lane_scale::appendSaved(s, "EEG", "microvolts", 150.0f);
    lane_scale::appendSaved(s, "my type", "\xc2\xb5V", 2.5e-3f);
    lane_scale::appendSaved(s, "", "a.u.", 1e-12f);
    CHECK(s.find(' ') == std::string::npos, "no space in '%s'", s.c_str());
    const auto v = lane_scale::parseSaved(s + " next=1");
    CHECK(v.size() == 3, "%zu entries", v.size());
    if (v.size() == 3) {
        CHECK(v[0].type == "EEG" && v[0].unit == "microvolts" && near(v[0].scale, 150.0), "entry 0");
        CHECK(v[1].type == "my type" && v[1].unit == "\xc2\xb5V" && near(v[1].scale, 2.5e-3), "entry 1");
        CHECK(v[2].type.empty() && v[2].unit == "a.u." && near(v[2].scale, 1e-12), "entry 2");
    }
    CHECK(lane_scale::parseSaved("x;EEG:uV:-1;EEG:uV;:uV:abc;").empty(), "bad entries skipped");
}

}  // namespace

int main() {
    units();
    defaults();
    display();
    fit();
    saved();
    if (g_failures) { std::printf("lane_scale_test: %d failure(s)\n", g_failures); return 1; }
    std::printf("lane_scale_test: all passed\n");
    return 0;
}
