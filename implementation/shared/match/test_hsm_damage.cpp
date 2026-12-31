// Unit tests for match/hsm_damage.h. Run via implementation/shared/run_tests.sh test_hsm_damage.
#include "match/hsm_damage.h"
#include <cstdio>
#include <limits>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;

static void TestRangeFromSlider() {
    DamageRange r = DamageRangeFrom(0.0, 2.0, 0.1, 1.0);
    CHECK(r.minPct == 0 && r.maxPct == 200 && r.stepPct == 10 && r.stockPct == 100);
    r = DamageRangeFrom(0.1, 1.0, 0.0, 0.5);               // no step on the slider: 10%
    CHECK(r.minPct == 10 && r.maxPct == 100 && r.stepPct == 10 && r.stockPct == 50);
    r = DamageRangeFrom(0.0, 1.0, 0.25, 1.5);              // a stock value past the slider still fits
    CHECK(r.maxPct == 150 && r.stepPct == 25);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    r = DamageRangeFrom(nan, 5.0, nan, nan);               // nothing usable: the defaults
    CHECK(r.minPct == 0 && r.maxPct == 200 && r.stepPct == 10 && r.stockPct == 100);
    r = DamageRangeFrom(1.0, 0.5, 0.1, 1.0);               // min above max: the defaults
    CHECK(r.minPct == 0 && r.maxPct == 200);
}

static void TestStepStopsAtStock() {
    const DamageRange r = DamageRangeFrom(0.0, 1.0, 0.3, 0.5);   // 0, 30, 50 (stock), 80, 100
    CHECK(DamagePct(kDamageStock, r) == 50);
    CHECK(StepDamage(kDamageStock, 1, r) == 80 && StepDamage(kDamageStock, -1, r) == 20);
    CHECK(StepDamage(20, 1, r) == kDamageStock);           // 20 + 30 passes the stock value: stops on it
    CHECK(StepDamage(80, -1, r) == kDamageStock);
    CHECK(StepDamage(80, 1, r) == 100 && StepDamage(100, 1, r) == 100);
    CHECK(StepDamage(20, -1, r) == 0 && StepDamage(0, -1, r) == 0);
    CHECK(DamagePct(900, r) == 900 && DamagePct(1500, r) == kDamageMaxPct);   // a typed value passes the slider's end (pre26), up to the max
    CHECK(DamagePct(0, DamageRangeFrom(0.1, 1.0, 0.1, 0.5)) == 10);   // below the slider's minimum: clamped
    CHECK(StepDamage(350, -1, r) == 100 && StepDamage(350, 1, r) == 350);   // past the end: down onto the end, not further up
    CHECK(StepDamage(350, -1, DamageRangeFrom(0.0, 1.0, 0.1, 1.0)) == kDamageStock);   // the end is the stock value
    CHECK(DamageRate(kDamageStock, r) == 0.5 && DamageRate(80, r) == 0.8);
    CHECK(DamageLabel(kDamageStock, r) == "50%" && DamageLabel(80, r) == "80%");
}

static void TestSliderSelectionAndClientClamp() {
    CHECK(IsGameSettingsSlider("Slider /Game/UI/UI_GameSettings.UI_GameSettings_C:WidgetTree.Slider_DamagePlayer"));
    CHECK(IsGameSettingsSlider("Slider /Game/UI/UI_GameSettings.Default__UI_GameSettings_C:WidgetTree.Slider_DamagePlayer"));
    CHECK(IsGameSettingsSlider("UI_GameSettings_C:WidgetTree.Slider_DamagePlayer"));
    CHECK(!IsGameSettingsSlider("Slider /Game/UI/UI_CameraSettings.UI_CameraSettings_C:WidgetTree.Slider_DamagePlayer"));   // negative control
    CHECK(!IsGameSettingsSlider("Slider /Game/UI/UI_GameSettingsOld.UI_GameSettingsOld_C:WidgetTree.Slider_DamagePlayer"));
    CHECK(!IsGameSettingsSlider("Slider /Game/UI/XUI_GameSettings.XUI_GameSettings_C:WidgetTree.Slider_DamagePlayer"));
    CHECK(!IsGameSettingsSlider("") && !IsGameSettingsSlider("Slider_DamagePlayer"));
    const DamageRange cam = DamageRangeFrom(0.0, 1.0, 0.1, 1.0);   // the wrong slider's 0..100%
    CHECK(DamagePct(150, cam) == 150 && DamagePct(1200, cam) == kDamageMaxPct);   // the host: up to the max, past its slider (pre26)
    CHECK(DamagePct(150, cam, true) == 150 && DamageRate(150, cam, true) == 1.5);   // a client takes the host's value
    CHECK(DamagePct(5000, cam, true) == kDamageMaxPct);     // still bounded
    CHECK(DamagePct(kDamageStock, cam, true) == 100);
}

// Criterion (0.8.0-pre26): the lobby slider runs 0..200 in the vanilla step, snaps where it is let go, and stores the
// stock value as kDamageStock; a typed value is digits with an optional %, 0 to 1000.
static void TestSliderAndTyping() {
    const DamageRange r;                                   // vanilla: 0..200 by 10, stock 100
    CHECK(kDamageSliderMaxPct == 200 && DamageSliderMax(r) == 200);
    CHECK(DamageFromSlider(0.f, r) == 0 && DamageFromSlider(14.f, r) == 10 && DamageFromSlider(15.f, r) == 20);
    CHECK(DamageFromSlider(96.f, r) == kDamageStock && DamageFromSlider(200.f, r) == 200 && DamageFromSlider(260.f, r) == 200);
    CHECK(DamageFromSlider(-5.f, r) == 0 && DamageFromSlider(std::numeric_limits<float>::quiet_NaN(), r) == kDamageStock);
    const DamageRange odd = DamageRangeFrom(0.05, 1.0, 0.25, 1.0);   // steps from the minimum: 5, 30, 55, ...
    CHECK(DamageFromSlider(31.f, odd) == 30 && DamageFromSlider(0.f, odd) == 5 && DamageFromSlider(205.f, odd) == 200);
    CHECK(DamageSliderMax(DamageRangeFrom(0.0, 3.0, 0.1, 1.0)) == 300);   // a longer vanilla slider keeps its end
    CHECK(DamageSliderPos(kDamageStock, r) == 100.f && DamageSliderPos(150, r) == 150.f && DamageSliderPos(350, r) == 200.f);
    CHECK(DamageLabel(350, r) == "350%");                   // the label shows the real number past the slider's end
    CHECK(ParseDamageInput("350") == uint16_t(350) && ParseDamageInput(" 75 % ") == uint16_t(75) && ParseDamageInput("0") == uint16_t(0));
    CHECK(ParseDamageInput("1000%") == uint16_t(1000) && ParseDamageInput("0010") == uint16_t(10));
    CHECK(!ParseDamageInput("1001") && !ParseDamageInput("") && !ParseDamageInput("  % ") && !ParseDamageInput("-5"));
    CHECK(!ParseDamageInput("+5") && !ParseDamageInput("1.5") && !ParseDamageInput("50x") && !ParseDamageInput("99999") && !ParseDamageInput("5%%"));
    CHECK(DamageFromInput(100, r) == kDamageStock && DamageFromInput(350, r) == 350 && DamageFromInput(0, r) == 0);
    CHECK(DamageFromInput(0, DamageRangeFrom(0.1, 1.0, 0.1, 0.5)) == 10 && DamageFromInput(10, DamageRangeFrom(0.1, 1.0, 0.1, 0.1)) == kDamageStock);
}

static void TestOwnBeforeSave() {
    double own = 0.2;                                      // the player's own slider, at the minimum
    CHECK(OwnBeforeSave(own, 1.0, 1.0) == 0.2 && own == 0.2);   // the forced value in the game instance: not theirs
    CHECK(OwnBeforeSave(own, 0.7, 1.0) == 0.7 && own == 0.7);   // they moved their slider: kept as theirs
    CHECK(OwnBeforeSave(own, 0.7, 1.0) == 0.7);            // a level load read their save back: the same value
    own = 1.0;
    CHECK(OwnBeforeSave(own, 1.0, 1.0) == 1.0);            // own equal to the forced one
}

int main() {
    // The fast read used each frame and a full lobby read must agree, including malformed Steam rows.
    CHECK(SanitizeDamagePct(-1) == 0 && SanitizeDamagePct(0) == 0);
    CHECK(SanitizeDamagePct(350) == 350 && SanitizeDamagePct(1000) == 1000);
    CHECK(SanitizeDamagePct(1001) == 1000 && SanitizeDamagePct(65534) == 1000);
    CHECK(SanitizeDamagePct(65535) == kDamageStock && SanitizeDamagePct(65536) == kDamageStock);
    CHECK(std::string(DamageCacheField(GameLine::V0615)) == "Damagr Rste Var" && std::string(DamageCacheField(GameLine::V07)) == "Damagr Rate Var");
    TestRangeFromSlider();
    TestStepStopsAtStock();
    TestSliderSelectionAndClientClamp();
    TestSliderAndTyping();
    TestOwnBeforeSave();
    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_damage: ok\n");
    return 0;
}
