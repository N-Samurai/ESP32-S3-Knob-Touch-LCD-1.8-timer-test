#pragma once
#include <lvgl.h>

// 画面構築（サイバーパンクUI）
void build_cyber_timer_ui(void);

// 停止中のみ：エンコーダから ±秒で設定時間を編集（0未満禁止、0ならStartでカウントアップ）
void ui_timer_nudge_seconds(int delta_sec);

// タイマー動作中か？
bool ui_timer_is_running(void);

// ユーザー操作があったことをUIへ通知（スリープ解除用）
void ui_timer_mark_user_activity(void);

// 右上にバッテリー%を表示（0..100 / -1なら "—%" 表示）
void ui_set_battery_percent(int percent);
