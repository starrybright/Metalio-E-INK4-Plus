#include <cstdio>
#include <cstring>
#include <esp_log.h>
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/apps/settings/settings_test/settings_test_battery_screen.h"
#include "assets/lang_config.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/power/battery_gauge/battery_gauge.h"
#include "boards/common/power/cx25601n/cx25601n.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"

static UiPageLifecycle s_page_lifecycle;

static constexpr const char* TAG = "SettingsTestBat";
static constexpr const char* kScreenId = "settings_test_battery";
static constexpr uint32_t kPollPeriodMs = 1000;
static constexpr lv_coord_t kRowH = UiSy(48);
static constexpr lv_coord_t kTitleW = UiSx(168);

struct BatteryTestLabels {
    lv_obj_t* gauge;
    lv_obj_t* soc;
    lv_obj_t* mode;
    lv_obj_t* design;
    lv_obj_t* fcc;
    lv_obj_t* rm;
    lv_obj_t* soc_raw;
    lv_obj_t* volt;
    lv_obj_t* volt_range;
    lv_obj_t* curr;
    lv_obj_t* gauge_chg;
    lv_obj_t* vbus;
    lv_obj_t* chrg;
    lv_obj_t* chg_en;
    lv_obj_t* ichg;
    lv_obj_t* vreg;
    lv_obj_t* mismatch;
};

static BatteryTestLabels s_labels{};
static lv_obj_t* s_scr = nullptr;
static lv_obj_t* s_body = nullptr;
static bool s_alive = false;

static bool s_have_volt = false;
static uint16_t s_volt_min = 0;
static uint16_t s_volt_max = 0;

static const char* ChrgStatUi(uint8_t stat) {
    switch (stat) {
        case CX25601N_CHG_STAT_NOT:
            return LangString_SETTINGS_TEST_BATTERY_CHG_NOT;
        case CX25601N_CHG_STAT_CC:
            return LangString_SETTINGS_TEST_BATTERY_CHG_CC;
        case CX25601N_CHG_STAT_CV:
            return LangString_SETTINGS_TEST_BATTERY_CHG_CV;
        case CX25601N_CHG_STAT_TOPOFF:
            return LangString_SETTINGS_TEST_BATTERY_CHG_TOPOFF;
        default:
            return LangString_COMMON_UNKNOWN;
    }
}

static const char* VbusStatUi(uint8_t stat) {
    switch (stat) {
        case 0:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_NONE;
        case 1:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_SDP;
        case 2:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_CDP;
        case 3:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_DCP;
        case 4:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_UNK_ADP;
        case 5:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_NONSTD;
        case 7:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_OTG;
        default:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_ADP;
    }
}

static void SetValue(lv_obj_t* label, const char* text) {
    if (!s_alive || label == nullptr || !lv_obj_is_valid(label)) {
        return;
    }
    const char* value = text != nullptr ? text : "--";
    if (std::strcmp(lv_label_get_text(label), value) != 0) {
        lv_label_set_text(label, value);
    }
}

static lv_obj_t* CreateRow(lv_obj_t* parent, const char* title) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, kRowH);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(row, 2, 0);
    lv_obj_set_style_border_color(row, UiColorForeground(), 0);
    lv_obj_set_style_pad_hor(row, 4, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title_lbl = lv_label_create(row);
    lv_label_set_text(title_lbl, title);
    lv_obj_set_width(title_lbl, kTitleW);
    lv_obj_set_height(title_lbl, lv_font_get_line_height(UiFont()));
    lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(title_lbl, UiFont(), 0);
    lv_obj_set_style_text_color(title_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(title_lbl, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* value = lv_label_create(row);
    lv_label_set_text(value, "…");
    lv_obj_set_flex_grow(value, 1);
    lv_obj_set_height(value, lv_font_get_line_height(UiFont()));
    lv_label_set_long_mode(value, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(value, UiFont(), 0);
    lv_obj_set_style_text_color(value, UiColorForeground(), 0);
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_clear_flag(value, LV_OBJ_FLAG_CLICKABLE);

    return value;
}

static void TrackVoltage(uint16_t mv) {
    if (!s_have_volt) {
        s_volt_min = mv;
        s_volt_max = mv;
        s_have_volt = true;
    } else {
        if (mv < s_volt_min) {
            s_volt_min = mv;
        }
        if (mv > s_volt_max) {
            s_volt_max = mv;
        }
    }
}

static void Poll() {
    if (!s_alive) {
        return;
    }

    char buf[48];
    auto& gauge = BatteryGauge::GetInstance();

    int level = 0;
    bool charging = false;
    bool discharging = false;
    const bool ready = gauge.IsReady();
    BatteryGauge::Sample sample;
    const bool gauge_ok = gauge.GetDiagnosticLevel(level, charging, discharging, &sample);
    const bool chip = sample.chip_soc;
    const uint16_t mv = sample.mv;
    const int16_t ma = sample.ma;
    const char* unavailable = ready ? LangString_SETTINGS_TEST_READ_FAIL : "--";
    uint16_t bt_percent = 0, bt_mv = 0;
    const bool fallback = !gauge_ok && BluetoothAudio_GetBattery(bt_percent, bt_mv);
    SetValue(s_labels.gauge, ready ? gauge.GetModelName() : LangString_SETTINGS_TEST_NOT_DETECTED);
    const char* mode = chip ? LangString_SETTINGS_TEST_BATTERY_CHIP : LangString_SETTINGS_TEST_BATTERY_CURVE;
    SetValue(s_labels.mode, ready || gauge_ok ? mode : "--");
    SetValue(lv_obj_get_sibling(s_labels.soc_raw, -1), chip ? mode : LangString_SETTINGS_TEST_BATTERY_SOC_RAW);
    const bool has_capacity = chip && sample.design_mah != 0;
    for (auto* label : {s_labels.design, s_labels.fcc, s_labels.rm}) {
        lv_obj_set_flag(lv_obj_get_parent(label), LV_OBJ_FLAG_HIDDEN, !has_capacity);
    }

    auto show = [&](lv_obj_t* label, unsigned value, const char* unit, bool valid) {
        std::snprintf(buf, sizeof(buf), "%u%s", value, unit);
        SetValue(label, valid ? buf : "--");
    };
    show(s_labels.soc, fallback ? bt_percent : level, "%", gauge_ok || fallback);
    int raw_pct = sample.percent;
    if (gauge_ok && ready && !chip) {
        raw_pct = static_cast<int>(BatteryGauge::VoltageToPercent(mv, ma > 5) + 0.5f);
    }
    show(s_labels.soc_raw, raw_pct, "%", gauge_ok);
    if (has_capacity) {
        show(s_labels.design, sample.design_mah, " mAh", gauge_ok);
        show(s_labels.fcc, sample.full_mah, " mAh", gauge_ok);
        show(s_labels.rm, sample.remaining_mah, " mAh", gauge_ok);
    }
    const char* gauge_state = charging ? LangString_SETTINGS_TEST_BATTERY_CHARGING
                              : discharging ? LangString_SETTINGS_TEST_BATTERY_DISCHARGING
                                            : LangString_SETTINGS_TEST_BATTERY_IDLE_LOAD;
    SetValue(s_labels.gauge_chg, gauge_ok ? gauge_state : "--");
    if (mv || fallback) {
        std::snprintf(buf, sizeof(buf), "%u mV", static_cast<unsigned>(fallback ? bt_mv : mv));
        SetValue(s_labels.volt, buf);
    } else {
        SetValue(s_labels.volt, unavailable);
    }
    if (mv) {
        TrackVoltage(mv);
        std::snprintf(buf, sizeof(buf), "%u~%u Δ%u", static_cast<unsigned>(s_volt_min),
                      static_cast<unsigned>(s_volt_max), static_cast<unsigned>(s_volt_max - s_volt_min));
        SetValue(s_labels.volt_range, buf);
    } else {
        SetValue(s_labels.volt_range, "--");
    }
    if (ready && mv) {
        std::snprintf(buf, sizeof(buf), "%+d mA", static_cast<int>(ma));
        SetValue(s_labels.curr, buf);
    } else {
        SetValue(s_labels.curr, unavailable);
    }

    bool cx_ok = cx25601n_is_ready();
    uint8_t chrg_stat = 0;
    uint8_t vbus_stat = 0;
    bool chg_en = false;
    uint32_t ichg_ma = 0;
    uint32_t vreg_mv = 0;
    bool have_chrg = false;
    bool have_vbus = false;

    if (!cx_ok) {
        if (sample.charge == BatteryGauge::ChargeState::Unavailable) {
            SetValue(s_labels.vbus, LangString_SETTINGS_TEST_NOT_DETECTED);
        } else {
            SetValue(s_labels.vbus, sample.charge == BatteryGauge::ChargeState::Discharging
                                 ? LangString_SETTINGS_TEST_BATTERY_VBUS_NONE
                                 : LangString_SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN);
        }
        SetValue(s_labels.chrg, "--");
        SetValue(s_labels.chg_en, "--");
        SetValue(s_labels.ichg, "--");
        SetValue(s_labels.vreg, "--");
    } else {
        have_vbus = (cx25601n_get_vbus_stat(&vbus_stat) == ESP_OK);
        have_chrg = (cx25601n_get_chrg_stat(&chrg_stat) == ESP_OK);
        const bool chip_active = have_chrg && (chrg_stat == CX25601N_CHG_STAT_CC || chrg_stat == CX25601N_CHG_STAT_CV ||
                                               chrg_stat == CX25601N_CHG_STAT_TOPOFF);
        // 初始化关了 DPDM：VBUS_STAT 常为 0，但芯片仍可充电；有充电流/STAT 时按有输入显示
        if (have_vbus) {
            if (vbus_stat == 0 && (chip_active || charging)) {
                SetValue(s_labels.vbus, LangString_SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN);
            } else {
                SetValue(s_labels.vbus, VbusStatUi(vbus_stat));
            }
        } else {
            SetValue(s_labels.vbus, LangString_SETTINGS_TEST_READ_FAIL);
        }
        SetValue(s_labels.chrg, have_chrg ? ChrgStatUi(chrg_stat) : LangString_SETTINGS_TEST_READ_FAIL);

        if (cx25601n_is_charge_enabled(&chg_en) == ESP_OK) {
            SetValue(s_labels.chg_en,
                     chg_en ? LangString_SETTINGS_TEST_BATTERY_EN_ON : LangString_SETTINGS_TEST_BATTERY_EN_OFF);
        } else {
            SetValue(s_labels.chg_en, LangString_SETTINGS_TEST_READ_FAIL);
        }
        if (cx25601n_get_ichg_ma(&ichg_ma) == ESP_OK) {
            std::snprintf(buf, sizeof(buf), "%lu mA", static_cast<unsigned long>(ichg_ma));
            SetValue(s_labels.ichg, buf);
        } else {
            SetValue(s_labels.ichg, LangString_SETTINGS_TEST_READ_FAIL);
        }
        if (cx25601n_get_vreg_mv(&vreg_mv) == ESP_OK) {
            std::snprintf(buf, sizeof(buf), "%lu mV", static_cast<unsigned long>(vreg_mv));
            SetValue(s_labels.vreg, buf);
        } else {
            SetValue(s_labels.vreg, LangString_SETTINGS_TEST_READ_FAIL);
        }
    }

    // 表计电流判定 vs 充电芯片状态
    if (gauge_ok && cx_ok && have_chrg) {
        const bool chip_active = (chrg_stat == CX25601N_CHG_STAT_CC || chrg_stat == CX25601N_CHG_STAT_CV ||
                                  chrg_stat == CX25601N_CHG_STAT_TOPOFF);
        const bool chip_idle = (chrg_stat == CX25601N_CHG_STAT_NOT);
        const bool vbus_typed = have_vbus && (vbus_stat != 0);
        const bool power_present = vbus_typed || chip_active || charging;

        if (chip_active && !charging) {
            SetValue(s_labels.mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_CHIP);
        } else if (charging && chip_idle) {
            SetValue(s_labels.mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_GAUGE);
        } else if (vbus_typed && chip_idle && !charging) {
            SetValue(s_labels.mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_NO_CHG);
        } else if (!power_present && (charging || chip_active)) {
            SetValue(s_labels.mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_NO_IN);
        } else if (!vbus_typed && (charging || chip_active)) {
            SetValue(s_labels.mismatch, LangString_SETTINGS_TEST_BATTERY_MATCH_DPDM);
        } else {
            SetValue(s_labels.mismatch, LangString_SETTINGS_TEST_BATTERY_MATCH_OK);
        }
    } else {
        SetValue(s_labels.mismatch, "--");
    }

    if (mv) {
        ESP_LOGD(TAG, "soc=%d%% raw=%d%% mv=%u(%u~%u) ma=%+d chg=%d cx=%s/%s en=%d", gauge_ok ? level : -1, gauge_ok ? raw_pct : -1,
                 static_cast<unsigned>(mv), static_cast<unsigned>(s_volt_min), static_cast<unsigned>(s_volt_max),
                 static_cast<int>(ma), charging ? 1 : 0,
                 have_vbus ? cx25601n_vbus_stat_str(vbus_stat) : "-",
                 have_chrg ? cx25601n_chrg_stat_str(chrg_stat) : "-", chg_en ? 1 : 0);
    }
}

static bool OnBatteryKey(const char* key) {
    return s_alive && SettingsHandleScrollKey(s_body, key);
}

static bool OnBatteryPageKey(const char* key, bool long_press) {
    if (!s_alive || !s_body) {
        return false;
    }
    if (!long_press) {
        return SettingsHandleScrollKey(s_body, key, true);
    }
    return true;
}

static void OnDeleted(lv_event_t* e) {
    if (lv_event_get_target(e) != s_scr) {
        return;
    }
    s_alive = false;
    s_scr = nullptr;
    s_body = nullptr;
    s_labels = {};
    s_have_volt = false;
    s_volt_min = 0;
    s_volt_max = 0;
    ESP_LOGD(TAG, "battery test screen deleted");
}


lv_obj_t* SettingsTestBatteryScreen::Create() {
    ESP_LOGD(TAG, "create battery test screen");

    s_alive = false;
    s_have_volt = false;
    s_volt_min = 0;
    s_volt_max = 0;

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_scr = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    lv_obj_add_event_cb(scr, OnDeleted, LV_EVENT_DELETE, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);

    lv_obj_t* body = lv_obj_create(scr);
    s_body = body;
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, LV_VER_RES - status.height);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status.height);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(body, kSettingsContentPad, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(body, 0, 0);
    SettingsAttachPagedScroll(body);

    lv_obj_t* title = lv_label_create(body);
    lv_label_set_text(title, LangString_SETTINGS_TEST_BATTERY);
    lv_obj_set_style_text_font(title, UiFont(), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    s_labels.gauge = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_GAUGE);
    s_labels.mode = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_MODE);
    s_labels.soc = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_SOC);
    s_labels.soc_raw = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_SOC_RAW);
    s_labels.design = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_DESIGN);
    s_labels.fcc = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_FCC);
    s_labels.rm = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_RM);
    s_labels.volt = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VOLT);
    s_labels.volt_range = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VOLT_RANGE);
    s_labels.curr = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CURR);
    s_labels.gauge_chg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_GAUGE_STAT);
    s_labels.vbus = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VBUS);
    s_labels.chrg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CHIP_CHG);
    s_labels.chg_en = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CHG_EN);
    s_labels.ichg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_ICHG);
    s_labels.vreg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VREG);
    s_labels.mismatch = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_MATCH);

    ScreenSetIsHome(false);
    VkKeyScreenDesc keys{SettingsTestBatteryScreen::Create};
    keys.on_key = OnBatteryKey;
    keys.on_page_key = OnBatteryPageKey;
    VkKey_AttachScreen(scr, kScreenId, keys);

    s_alive = true;
    Poll();
    s_page_lifecycle.Bind(scr, {Poll, nullptr, nullptr, kPollPeriodMs});
    return scr;
}
