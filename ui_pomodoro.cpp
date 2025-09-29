#include "ui_pomodoro.h"

// バックライト (duty: 0..255) 既存BSP関数
extern "C" void lcd_bl_pwm_bsp_init(uint8_t duty);

static struct {
  // 設定・状態
  bool     running = false;           // 実行中
  bool     count_up_mode = false;     // set_secs==0 で Start → カウントアップ
  uint32_t set_secs = 25*60;          // 停止中に編集する「設定時間(秒)」
  uint64_t elapsed_ms = 0;            // 実行中に進む経過ミリ秒
  uint32_t tick_ms = 20;              // アナログ感の更新刻み(20ms)

  // 停止中に“保持表示”するためのスナップショット
  uint32_t view_secs = 25*60;         // 停止中に中央へ表示する秒（残り or 経過）
  int      view_prog = 0;             // 停止中のリング進捗(0..1000)を保持

  // スリープ管理（実行中のみ監視）
  bool     sleeping = false;
  uint32_t last_activity_ms = 0;      // 最終ユーザー操作 (lv_tick_get)
  uint32_t sleep_after_ms   = 60*1000;// 無操作1分でスリープ

  // UI部品
  lv_obj_t* arc_bg     = nullptr;     // 背景リング
  lv_obj_t* arc_glow   = nullptr;     // グロー
  lv_obj_t* arc_fg     = nullptr;     // 進捗リング
  lv_obj_t* label_time = nullptr;     // 中央の時間表示
  lv_obj_t* btn_toggle = nullptr;     // Start/Stop
  lv_obj_t* label_batt = nullptr;     // 右上: 電池%
  lv_timer_t* timer    = nullptr;     // 20msタイマー
} T;

static inline void set_backlight(uint8_t duty) { lcd_bl_pwm_bsp_init(duty); }

void ui_timer_mark_user_activity(void)
{
  T.last_activity_ms = lv_tick_get();
  if (T.sleeping) {
    T.sleeping = false;
    set_backlight(255);
  }
}

// ------------ 表示更新 -------------
static void refresh_time_label()
{
  static uint32_t last_secs = 0xFFFFFFFF;  // 初回は必ず更新
  uint32_t secs;

  if (T.running) {
    if (T.count_up_mode) {
      secs = (uint32_t)(T.elapsed_ms / 1000ULL);   // 経過を表示
    } else {
      uint64_t total_ms  = (uint64_t)T.set_secs * 1000ULL;
      uint64_t remain_ms = (total_ms > T.elapsed_ms) ? (total_ms - T.elapsed_ms) : 0;
      secs = (uint32_t)(remain_ms / 1000ULL);       // 残りを表示
    }
  } else {
    secs = T.view_secs;                              // 停止中は保持値
  }

  if (secs == last_secs) return;   // ★ 秒が変わった時だけ更新
  last_secs = secs;

  char buf[20];
  if (secs >= 3600) {
    uint32_t h = secs / 3600, m = (secs % 3600) / 60, s = secs % 60;
    lv_snprintf(buf, sizeof(buf), "%u:%02u:%02u", h, m, s);
  } else {
    uint32_t m = secs / 60, s = secs % 60;
    lv_snprintf(buf, sizeof(buf), "%02u:%02u", m, s);
  }
  lv_label_set_text(T.label_time, buf);
}


static void refresh_arc()
{
  // 0..1000 の滑らかなスケール
  lv_arc_set_range(T.arc_fg,   0, 1000);
  lv_arc_set_range(T.arc_bg,   0, 1000);
  lv_arc_set_range(T.arc_glow, 0, 1000);

  int v = 0;
  if (T.running) {
    if (T.count_up_mode) {
      // ストップウォッチ：1分で一周（アナログ感）
      uint32_t mod_ms = (uint32_t)(T.elapsed_ms % 60000ULL);
      v = (int)((mod_ms * 1000) / 60000UL);
    } else {
      uint64_t total_ms = (uint64_t)T.set_secs * 1000ULL;
      if (total_ms > 0) {
        uint64_t clamped = (T.elapsed_ms > total_ms) ? total_ms : T.elapsed_ms;
        v = (int)((clamped * 1000ULL) / total_ms);
      } else v = 0;
    }
  } else {
    v = T.view_prog;   // ★ 停止中は“保持した進捗”をそのまま表示（リセットしない）
  }

  lv_arc_set_value(T.arc_fg, v);
  lv_arc_set_value(T.arc_glow, v);
}

// 現在の状態から“停止表示用スナップショット”を更新
static void snapshot_view_from_now()
{
  if (T.running) {
    if (T.count_up_mode) {
      T.view_secs = (uint32_t)(T.elapsed_ms / 1000ULL);     // 経過を保持表示
      // カウントアップは1分で一周
      uint32_t mod_ms = (uint32_t)(T.elapsed_ms % 60000ULL);
      T.view_prog = (int)((mod_ms * 1000) / 60000UL);
    } else {
      uint64_t total_ms  = (uint64_t)T.set_secs * 1000ULL;
      uint64_t remain_ms = (total_ms > T.elapsed_ms) ? (total_ms - T.elapsed_ms) : 0;
      T.view_secs = (uint32_t)(remain_ms / 1000ULL);        // 残りを保持表示
      T.view_prog = (total_ms > 0) ? (int)((T.elapsed_ms * 1000ULL) / total_ms) : 0;
      if (T.view_prog > 1000) T.view_prog = 1000;
    }
  } else {
    // 停止中に設定変更した場合：表示は設定値、進捗は0とする
    T.view_secs = T.set_secs;
    T.view_prog = 0;
  }
}

// ------------ Start/Stop ------------
static void on_toggle(lv_event_t* e)
{
  (void)e;
  ui_timer_mark_user_activity();

  if (!T.running) {
    // Start：続きから or 新規開始
    T.count_up_mode = (T.set_secs == 0);
    // 「続きから」にするため、elapsed_ms は保持（停止時に保持されている）
    // ※ 初期状態（起動直後）はelapsed_ms=0なので自然に0スタート
    lv_label_set_text(lv_obj_get_child(T.btn_toggle, 0), "Stop");
    T.running = true;
  } else {
    // Stop：一時停止（ここで“その時点の表示を保持”）
    snapshot_view_from_now();
    lv_label_set_text(lv_obj_get_child(T.btn_toggle, 0), "Start");
    T.running = false;
  }

  refresh_time_label();
  refresh_arc();
}

// ------------ 20ms タイマー ------------
static void tick_cb(lv_timer_t*)
{
  // 実行中は内部時間を進める
  if (T.running) {
    T.elapsed_ms += T.tick_ms;

    // 無操作スリープ（動作中のみ）
    if (!T.sleeping && lv_tick_elaps(T.last_activity_ms) > T.sleep_after_ms) {
      T.sleeping = true;
      set_backlight(0);
    }

    // カウントダウン終了判定
    if (!T.count_up_mode) {
      uint64_t total_ms = (uint64_t)T.set_secs * 1000ULL;
      if (T.elapsed_ms >= total_ms) {
        // 完走→停止。ただし表示は「00:00 / リング=100%」に保持
        T.elapsed_ms = total_ms;
        T.running = false;
        T.view_secs = 0;
        T.view_prog = 1000;
        lv_label_set_text(lv_obj_get_child(T.btn_toggle, 0), "Start");
      }
    }
  }

  if (T.sleeping) return;   // スリープ中は描画更新を止める

  refresh_time_label();
  refresh_arc();
}

// ------------ 外部API（停止中の時間編集） ------------
void ui_timer_nudge_seconds(int delta_sec)
{
  if (T.running) return;         // 実行中は編集不可
  ui_timer_mark_user_activity();

  int32_t v = (int32_t)T.set_secs + delta_sec;
  if (v < 0) v = 0;              // 0 未満禁止（0 なら Start でカウントアップ）
  if (v > 24*3600) v = 24*3600;
  T.set_secs = (uint32_t)v;

  // 停止中の表示を更新（進捗は0に）
  snapshot_view_from_now();
  refresh_time_label();
  refresh_arc();
}

bool ui_timer_is_running(void) { return T.running; }

// ------------ Battery % 表示 ------------
void ui_set_battery_percent(int percent)
{
  if (!T.label_batt) return;
  if (percent < 0) { lv_label_set_text(T.label_batt, "—%"); return; }
  if (percent > 100) percent = 100;

  char buf[8]; lv_snprintf(buf, sizeof(buf), "%d%%", percent);
  lv_label_set_text(T.label_batt, buf);

  // 色を残量で変化（赤→黄→シアン）
  lv_color_t c = (percent < 20) ? lv_color_hex(0xFF4D4D)
                 : (percent < 50) ? lv_color_hex(0xFFC14D)
                 : lv_color_hex(0x00FFC6);
  lv_obj_set_style_text_color(T.label_batt, c, 0);
}

// ------------ 画面構築 ------------
void build_cyber_timer_ui(void)
{
  lv_obj_t* scr = lv_scr_act();






  lv_obj_clean(scr);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

  // サイバーパンク配色
  lv_color_t neon_fg   = lv_color_hex(0xFF0505);
  lv_color_t neon_glow = lv_color_hex(0x000000);
  lv_color_t neon_bg   = lv_color_hex(0x101218);
  lv_color_t neon_txt  = lv_color_hex(0xE1FF54);
  lv_color_t neon_btn  = lv_color_hex(0xFF2BD4);

  lv_obj_set_style_bg_color(scr, neon_bg, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

  // 円形画面の安全余白
  const int SAFE = 12;
  int w = lv_disp_get_hor_res(NULL);
  int h = lv_disp_get_ver_res(NULL);
  int dia = (w < h ? w : h) - SAFE*2;

  // 背景リング
  T.arc_bg = lv_arc_create(scr);
  lv_obj_set_size(T.arc_bg, dia, dia);
  lv_obj_center(T.arc_bg);
  lv_arc_set_bg_angles(T.arc_bg, 0, 360);
  lv_arc_set_rotation(T.arc_bg, 270);
  lv_arc_set_mode(T.arc_bg, LV_ARC_MODE_NORMAL);
  lv_obj_clear_flag(T.arc_bg, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_style(T.arc_bg, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_width(T.arc_bg, 22, LV_PART_MAIN);
  lv_obj_set_style_arc_width(T.arc_bg, 22, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(T.arc_bg, lv_color_hex(0x233041), LV_PART_MAIN);
  lv_obj_set_style_arc_color(T.arc_bg, lv_color_hex(0x233041), LV_PART_INDICATOR);

  // グローリング
  T.arc_glow = lv_arc_create(scr);
  lv_obj_set_size(T.arc_glow, dia, dia);
  lv_obj_center(T.arc_glow);
  lv_arc_set_bg_angles(T.arc_glow, 0, 360);
  lv_arc_set_rotation(T.arc_glow, 270);
  lv_arc_set_mode(T.arc_glow, LV_ARC_MODE_NORMAL);
  lv_obj_clear_flag(T.arc_glow, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_style(T.arc_glow, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_width(T.arc_glow, 30, LV_PART_MAIN);
  lv_obj_set_style_arc_width(T.arc_glow, 30, LV_PART_INDICATOR);
  lv_obj_set_style_opa(T.arc_glow, LV_OPA_60, 0);
  lv_obj_set_style_arc_color(T.arc_glow, neon_glow, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(T.arc_glow, lv_color_hex(0x000000), LV_PART_MAIN);

  // 前景リング（進捗）
  T.arc_fg = lv_arc_create(scr);
  lv_obj_set_size(T.arc_fg, dia, dia);
  lv_obj_center(T.arc_fg);
  lv_arc_set_bg_angles(T.arc_fg, 0, 360);
  lv_arc_set_rotation(T.arc_fg, 270);
  lv_arc_set_mode(T.arc_fg, LV_ARC_MODE_NORMAL);
  lv_obj_clear_flag(T.arc_fg, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_style(T.arc_fg, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_width(T.arc_fg, 22, LV_PART_MAIN);
  lv_obj_set_style_arc_width(T.arc_fg, 22, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(T.arc_fg, lv_color_hex(0x141922), LV_PART_MAIN);
  lv_obj_set_style_arc_color(T.arc_fg, neon_fg, LV_PART_INDICATOR);

  // 中央：時間表示（利用可能な最大フォントを自動選択）
  T.label_time = lv_label_create(scr);
  lv_obj_set_style_text_color(T.label_time, neon_txt, 0);
  const lv_font_t* bigfont =
#if defined(LV_FONT_MONTSERRAT_48) && LV_FONT_MONTSERRAT_48
    &lv_font_montserrat_48;

#endif
  lv_obj_set_style_text_font(T.label_time, bigfont, 0);
  lv_obj_center(T.label_time);

  // 中央下：Start/Stop
  T.btn_toggle = lv_btn_create(scr);
  lv_obj_set_size(T.btn_toggle, 132, 48);
  lv_obj_set_style_radius(T.btn_toggle, 24, 0);
  lv_obj_set_style_bg_color(T.btn_toggle, neon_btn, 0);
  lv_obj_set_style_shadow_width(T.btn_toggle, 18, 0);
  lv_obj_set_style_shadow_color(T.btn_toggle, neon_btn, 0);
  lv_obj_set_style_shadow_opa(T.btn_toggle, LV_OPA_40, 0);
  lv_obj_align(T.btn_toggle, LV_ALIGN_CENTER, 0, 60);
  lv_obj_add_event_cb(T.btn_toggle, on_toggle, LV_EVENT_CLICKED, NULL);
  {
    lv_obj_t* lbl = lv_label_create(T.btn_toggle);
    lv_label_set_text(lbl, "Start");
    lv_obj_center(lbl);
  }

  // 右上：Battery %
  T.label_batt = lv_label_create(scr);
  lv_obj_set_style_text_color(T.label_batt, lv_color_hex(0xFF0505), 0);
#if defined(LV_FONT_MONTSERRAT_20) && LV_FONT_MONTSERRAT_20
  lv_obj_set_style_text_font(T.label_batt, &lv_font_montserrat_20, 0);
#endif
  lv_label_set_text(T.label_batt, "—%");
lv_obj_align(T.label_batt, LV_ALIGN_TOP_MID, 0, SAFE + 6);

  // 初期表示（停止中＝設定値を保持表示）
  T.sleeping = false;
  set_backlight(255);
  T.elapsed_ms = 0;
  T.view_secs = T.set_secs;
  T.view_prog = 0;
  ui_timer_mark_user_activity();
  refresh_time_label();
  refresh_arc();

  if (!T.timer) T.timer = lv_timer_create(tick_cb, T.tick_ms, NULL);
}
