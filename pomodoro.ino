// main.ino — 完全版（ESP32-S3 / LVGL / Cyber Timer + Encoder + Battery）

#include <Arduino.h>
#include <lvgl.h>
#include "lcd_bsp.h"
#include "lcd_config.h"
#include "cst816.h"
#include "lcd_bl_pwm_bsp.h"
#include "bidi_switch_knob.h"

#include "ui_pomodoro.h"
// ===== エンコーダ配線（必要に応じて変更） =====
#ifndef EXAMPLE_ENCODER_ECA_PIN
  #define EXAMPLE_ENCODER_ECA_PIN  8
#endif
#ifndef EXAMPLE_ENCODER_ECB_PIN
  #define EXAMPLE_ENCODER_ECB_PIN  7
#endif

// 1パルスで何秒動かすか（要望：1分刻み）
#define STEP_SECONDS   60
// 回転方向が逆なら -1 に
#define PULSE_SIGN      1

// ==== 累積カウンタ（取りこぼし防止）====
static volatile int32_t g_knob_accum = 0;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static knob_handle_t s_knob = nullptr;

// コールバックは“積むだけ”（軽量）
static void _left(void*, void*)  {
  portENTER_CRITICAL(&s_mux); g_knob_accum += (-1 * PULSE_SIGN); portEXIT_CRITICAL(&s_mux);
}
static void _right(void*, void*) {
  portENTER_CRITICAL(&s_mux); g_knob_accum += (+1 * PULSE_SIGN); portEXIT_CRITICAL(&s_mux);
}

// LVGLタイマー：一定間隔でUIスレッドから安全に反映
static void apply_knob_cb(lv_timer_t*)
{
  // まず溜まっているパルスを取り出してクリア
  int32_t pulses;
  portENTER_CRITICAL(&s_mux);
  pulses = g_knob_accum;
  g_knob_accum = 0;
  portEXIT_CRITICAL(&s_mux);

  if (pulses == 0) return;

  if (ui_timer_is_running()) {
    // 動作中：時間変更は不可。ただし操作としてスリープ解除は行う。
    ui_timer_mark_user_activity();
    return;
  }

  // 停止中：1パルス=60秒で編集（0未満は禁止はUI側で担保）
  ui_timer_nudge_seconds((int)(pulses * STEP_SECONDS));
}

// ===== Battery (ESP32-S3 / ADC1) =====
// VBAT を分圧して ADC に入れている前提（例：100k/100k → 1/2）
#define BAT_ADC_PIN     3          // GPIO4 (ADC1_CH3) 推奨。未使用なら -1
#define BAT_DIV_RATIO   3.00f      // 分圧比（100k/100k なら 2.0）
#define BAT_V_MIN       3.30f      // 0% とみなす電圧
#define BAT_V_MAX       4.20f      // 100% とみなす電圧
static int s_batt_pct_avg = -1;

static int voltage_to_percent(float vbat) {
  float pctf = (vbat - BAT_V_MIN) / (BAT_V_MAX - BAT_V_MIN) * 100.0f;
  if (pctf < 0) pctf = 0;
  if (pctf > 100) pctf = 100;
  return (int)(pctf + 0.5f);
}

// 5秒ごとに%更新（重複宣言なし版）
static void battery_timer_cb(lv_timer_t*)
{
#if (BAT_ADC_PIN >= 0)
  uint32_t mv = analogReadMilliVolts(BAT_ADC_PIN);
  float    v_bat = (mv / 1000.0f) * BAT_DIV_RATIO;
  Serial.printf("[BAT] adc=%umV  vbat≈%.2fV  -> %d%%\n",
                mv, v_bat, voltage_to_percent(v_bat));

  int pct = voltage_to_percent(v_bat);
  if (s_batt_pct_avg < 0) s_batt_pct_avg = pct;
  s_batt_pct_avg = (s_batt_pct_avg * 3 + pct) / 4;
  ui_set_battery_percent(s_batt_pct_avg);
#else
  ui_set_battery_percent(-1);
#endif
}



void setup() {
  Serial.begin(115200);
  delay(50);

  // --- LCD + LVGL 初期化 ---
  lcd_lvgl_Init();
  Touch_Init();
  lcd_bl_pwm_bsp_init(255);




  // --- サイバーパンクUI ---
  build_cyber_timer_ui();
// 画面もタッチも 180° に揃える（BSPが作成済みのハンドルに対して設定）


  // --- Battery ADC 設定＆周期更新 ---
#if (BAT_ADC_PIN >= 0)
  analogSetPinAttenuation(BAT_ADC_PIN, ADC_11db);   // 〜約3.3Vレンジ
#endif
  lv_timer_create(battery_timer_cb, 5000, nullptr); // 5秒ごとに%更新

  // --- エンコーダ初期化 ---
  knob_config_t cfg = { .gpio_encoder_a = EXAMPLE_ENCODER_ECA_PIN,
                        .gpio_encoder_b = EXAMPLE_ENCODER_ECB_PIN };
  s_knob = iot_knob_create(&cfg);
  if (s_knob) {
    iot_knob_register_cb(s_knob, KNOB_LEFT,  _left,  nullptr);
    iot_knob_register_cb(s_knob, KNOB_RIGHT, _right, nullptr);
  } else {
    Serial.println("knob create failed");
  }

  // 50msごとにエンコーダ入力を反映（取りこぼし無し＆UIスレッド安全）
  lv_timer_create(apply_knob_cb, 50, nullptr);
}

void loop() {
  // LVGL は lcd_bsp 側タスクが動かしているので空でOK
  delay(1000);
}
