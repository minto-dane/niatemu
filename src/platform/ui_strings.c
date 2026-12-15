#include "ui_strings.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *english;
    const char *japanese;
} StringPair;

static const StringPair TRANSLATIONS[] = {
    { "New Tab", "新しいタブ" },
    { "New Window", "新しいウィンドウ" },
    { "Move Tab to New Window", "タブを新しいウィンドウへ移動" },
    { "Move Tab to Other Window", "タブを他のウィンドウへ移動" },
    { "Close Tab", "タブを閉じる" },
    { "Split Right", "右に分割" },
    { "Split Down", "下に分割" },
    { "Zoom Pane", "ペインの最大化切替" },
    { "Focus Next Pane", "次のペインへフォーカス" },
    { "Copy", "コピー" },
    { "Paste", "貼り付け" },
    { "Copy Last Command Output", "直前のコマンド出力をコピー" },
    { "Search", "検索" },
    { "Fullscreen", "全画面表示" },
    { "Font Zoom In", "フォントを拡大" },
    { "Font Zoom Out", "フォントを縮小" },
    { "Font Zoom Reset", "フォントサイズをリセット" },
    { "Theme Toggle", "テーマ切替" },
    { "Cycle Minimum Contrast", "最小コントラスト切替" },
    { "Next Profile", "次のプロファイル" },
    { "Settings", "設定" },
    { "Erase All Data", "全データを消去" },
    { "Save Workspace", "ワークスペースを保存" },
    { "Export Scrollback", "スクロールバックをエクスポート" },
    { "Quake Hide/Show", "Quake 表示/非表示" },
    { "ligatures", "リガチャ" },
    { "shell integration", "シェル統合" },
    { "copy on select", "選択時にコピー" },
    { "theme", "テーマ" },
    { "bell mode", "ベル" },
    { "osc52 clipboard", "OSC52 クリップボード" },
    { "minimum contrast", "最小コントラスト" },
    { "font size", "フォントサイズ" },
    { "window padding", "ウィンドウ余白" },
    { "inactive pane dim", "非アクティブペインの減光" },
    { "enabled", "有効" },
    { "disabled", "無効" },
    { "visual", "視覚" },
    { "none", "なし" },
    { "custom", "カスタム" },
    { "search", "検索" },
    { "open link", "リンクを開く" },
    { "paste", "貼り付け" },
    { "close terminal?", "端末を閉じますか？" },
    { "a process is still running  [y/N]", "プロセスが実行中です  [y/N]" },
    { "erase all data?", "全データを消去しますか？" },
    { "logs, sessions and history  [y/N]", "ログ・セッション・履歴  [y/N]" },
    { "all data erased", "全データを消去しました" },
    { "arrows + enter, esc closes", "矢印+Enter Escで閉じる" },
};

static int locale_state = -1; /* -1 unknown, 0 non-japanese, 1 japanese */

bool ui_strings_japanese(void)
{
    if (locale_state < 0) {
        const char *locale = getenv("LC_ALL");
        if (locale == NULL || locale[0] == '\0') locale = getenv("LC_MESSAGES");
        if (locale == NULL || locale[0] == '\0') locale = getenv("LANG");
        locale_state = (locale != NULL && locale[0] == 'j' && locale[1] == 'a') ? 1 : 0;
    }
    return locale_state == 1;
}

const char *tr(const char *english)
{
    if (english == NULL || !ui_strings_japanese()) return english;
    for (size_t index = 0; index < sizeof(TRANSLATIONS) / sizeof(TRANSLATIONS[0]); index++) {
        if (strcmp(english, TRANSLATIONS[index].english) == 0) return TRANSLATIONS[index].japanese;
    }
    return english;
}
