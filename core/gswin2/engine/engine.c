#include "ogs2_engine.h"
#include "ogs2_lzss.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

/* === 系统 UI 硬编码集中区（原版 exe 写死，非脚本参数，逆向出处
   docs/fidelity-notes.md）。其余图名/坐标/状态一律脚本 opcode 参数驱动：
   BG/CHARA/SPRITE/MENU_BTN 的图名与坐标、MENU flags、BOOK_SEL 结果变量
   均来自脚本，引擎只做通用图层与状态机。 === */
#define SYSG_WIN_FRAME "SYSG001"  /* 对话框框图；SYSG001M 为窗口按钮像素编号命中图 */
#define SYSG_TITLE_A_SAVE "SYSG100" /* TITLE_A 存档背景 */
#define SYSG_TITLE_A "SYSG101"    /* TITLE_A 读档背景（102 图集/103 章节条） */
#define SYSG_TITLE_A_ATLAS "SYSG102"
#define SYSG_TITLE_A_STRIP "SYSG103"
#define SYSG_TITLE_B "SYSG300"    /* TITLE_B 设置背景（301 图集） */
#define SYSG_TITLE_B_ATLAS "SYSG301"
#define SYSG_CONFIRM "SYSG500" /* 回标题/退出确认框（状态 0xe2/0xe3） */
#define SYSG_BOOK_BG "SYSG610"    /* BOOK_SEL 背景 */
#define SYSG_BOOK_ATLAS "SYSG600" /* BOOK_SEL 图集；chip 矩形表 0x460350 见 book_rects */
#define SYSG_BACKLOG "SYSG012"    /* backlog 图集：滚动条/箭头（伪C 0x4018xx 装载，
                                     FUN_0040cd70/d010/d090 源矩形）；缺图保留深蓝底 */
/* 原版几何：800x600，消息窗口 y=390..600，文本 x=210（EV 背景 150）、
   y=456，字号 18pt=24px em、步进全角24/半角12、行高 26、每行 21 全角、
   每页 4 行（含名字行）、第二流 y=508、阴影 (+2,+2) 0xFF202020。
   出处 docs/fidelity-notes.md 文字几何节。 */
#define MAX_PAKS 32
#define MAX_SCRIPTS 320
#define MAX_CHIPS 64
#define WIN_Y 390
#define WIN_H 210
#define TEXT_X 210
#define TEXT_X_EV 150
#define TEXT_Y 456
#define TEXT_Y2 508

/* 原版贴图模式逐调用点写死（伪C FUN_00428360 分发）：窗口按钮/
   等待光标色键、chip/THUMB 三态（矩形不透明/alpha逐像素/色键）、TITLE_A
   面板/页签不透明而数字色键、TITLE_B 全不透明、背景不透明、
   BOOK 说明条仅全局加算、SYSG400 说明条仅全局 alpha/退出 chip
   不透明。模式表见 docs/logo-ui-modes.md。
   例外是 alpha 类 UI 面（窗口框 SYSG001 mode 0x21、backlog 面板/
   箭头 SYSG012、SYSG500/TITLE_A 确认框与 SYSG400 图块 alpha-test）：
   原版 GRP 加载器 8/24bpp alpha 字节恒 0、32bpp 原样（伪C
   FUN_0042b329/42bd60/42bdc0），本移植解码把 alpha 全零的平面
   丢弃（alpha=NULL）。这类图透明信息不在 alpha 通道里，只剩
   色键 (0,0)（FUN_0042b970）；若仍按 alpha 原语贴，无平面时
   原语的不透明兜底（为 CHARA alpha 全零立绘保留）会把整框
   贴成纯黑矩形、透明失效（真机回归，3b28aae 写死 alpha 后）。
   故 alpha 类 UI 面按数据分流：有 alpha 平面走 alpha 模式，
   无平面走色键。脸图/覆盖层不走此路（alpha 全零不透明已真机
   验证）。 */
static void blit_alpha_or_key(ogs2_fb *fb, const ogs2_image *img,
                              int x, int y)
{
    if (img->alpha)
        ogs2_fb_blit_alpha(fb, img, x, y, 255);
    else
        ogs2_fb_blit_key(fb, img, x, y);
}
static void blit_alpha_or_key_global(ogs2_fb *fb, const ogs2_image *img,
                                     int x, int y, int global_alpha)
{
    if (global_alpha >= 255) {
        blit_alpha_or_key(fb, img, x, y);
    } else if (img->alpha) {
        ogs2_fb_blit_alpha(fb, img, x, y, global_alpha);
    } else {
        ogs2_fb_blit_rect_alpha_key(fb, img, x, y, 0, 0,
                                    img->width, img->height,
                                    global_alpha);
    }
}
static void blit_rect_alpha_or_key(ogs2_fb *fb, const ogs2_image *img,
                                   int dx, int dy, int sx, int sy,
                                   int w, int h)
{
    if (img->alpha)
        ogs2_fb_blit_rect(fb, img, dx, dy, sx, sy, w, h, 1);
    else
        ogs2_fb_blit_rect_key(fb, img, dx, dy, sx, sy, w, h);
}
static void blit_rect_alpha_test_or_key(ogs2_fb *fb,
                                        const ogs2_image *img,
                                        int dx, int dy, int sx, int sy,
                                        int w, int h)
{
    if (img->alpha)
        ogs2_fb_blit_rect_alpha_test(fb, img, dx, dy, sx, sy, w, h);
    else
        ogs2_fb_blit_rect_key(fb, img, dx, dy, sx, sy, w, h);
}
/* 逐像素 alpha×全局（0x121，如 BOOK chip 交叉淡化）：无 alpha
   平面时色键区透出、其余按全局混合，不得整矩形盖黑边。 */
static void blit_rect_alpha_global_or_key(ogs2_fb *fb,
                                          const ogs2_image *img,
                                          int dx, int dy, int sx, int sy,
                                          int w, int h, int global_alpha)
{
    ogs2_fb_blit_rect_alpha_key(fb, img, dx, dy, sx, sy, w, h,
                                global_alpha);
}
/* MENU chip/THUMB 三态（伪C FUN_00415b20/416480）：flags
   0x10000000 矩形不透明(0)、0x20000000 逐像素 alpha(0x21)、
   其余色键(0x10000000)。旧实现把 alpha 模式误作色键，半透明
   像素被不透明拷贝。alpha 模式无平面时色键分流（同上）。 */
static void blit_rect_menu_mode(ogs2_fb *fb, const ogs2_image *img,
                                int dx, int dy, int sx, int sy,
                                int w, int h, int menu_flags)
{
    if (menu_flags & 0x10000000)
        ogs2_fb_blit_rect(fb, img, dx, dy, sx, sy, w, h, 0);
    else if (menu_flags & 0x20000000)
        blit_rect_alpha_or_key(fb, img, dx, dy, sx, sy, w, h);
    else
        ogs2_fb_blit_rect_key(fb, img, dx, dy, sx, sy, w, h);
}

typedef struct pak_slot {
    ogs2_pak_kind kind;
    ogs2_pak pak;
} pak_slot;

typedef struct script_slot {
    char name[33];
    ogs2_scw scw;
    int loaded;
} script_slot;

typedef struct chip {
    int x, y, w, h;
    int src_x[10], src_y[10];
    int states;
    char label[64];
    int drawn;   /* per-chip 初绘（抑制位时只画 hover 过的） */
    int dead;    /* N 不在 [1,3]：占位死 chip，不画不命中 */
    const uint8_t *desc;
    size_t desc_len;
    char desc_buf[256]; /* 读档恢复的说明文自有副本 */
} chip;

/* [effect] 图层三分离（FUN_004065d0/00410010/00410120）：
   surface=sprites[slot].img（SPRITE 直写面，不登记名、不绘制）；
   名字=槽名（bg/chara/slot2/overlay/slot4/mask_name，410120 登记，
   空槽判断看名字不看 surface）；可见层=bg/chara/overlay 副本+
   has 与 visible（BG/CHARA/BG_FADE/ANIM 才提交显示）。 */
typedef struct sprite {
    ogs2_image img; /* surface */
    ogs2_image disp; /* 显示中旧图副本：SPRITE 重载 surface 时
                        原版显示面保留旧图至下次 ANIM/BG 重绘 */
    int has;      /* surface 已加载（SPRITE 只加载不绘制） */
    int has_disp;
    int disp_dst_x, disp_dst_y, disp_src_x, disp_src_y;
    int visible;  /* ANIM 已使其显示（可见层） */
    int alpha;    /* ANIM 全局 alpha 0..255 */
    int blur;     /* ANIM type2/3/5 水平盒模糊半径，alpha+2r=256 */
    int blur_pixel_alpha; /* type5=1 逐像素(0x10021)，type2/3=0 仅全局(0x10001) */
    int global_only; /* ANIM type2/3 mode0x10001：只乘全局 alpha；
                        type5 mode0x10021 清除（逐像素 alpha） */
    int dst_x, dst_y;
    int src_x, src_y;
} sprite;

struct ogs2_engine {
    pak_slot paks[MAX_PAKS];
    int pak_count;
    script_slot scripts[MAX_SCRIPTS];
    int script_count;
    ogs2_vm *vm;
    ogs2_fb fb;
    ogs2_fb prev_fb;      /* EFFECT 转场前的画面快照（场景层，无窗口） */
    ogs2_fb scratch_fb;   /* 矩形转场时保存矩形外像素（源=prev_fb） */
    ogs2_fb target_fb;    /* BG_FADE mode!=0 转场目标面（slot2 预合成） */
    int effect_target_valid; /* target_fb 作活动转场目标/终态保留面 */
    int effect_retain_final; /* 60-69 终态保留显示面（hold6 转 prev） */
    ogs2_fb scene_fb;     /* 上一呈现帧的场景层（窗口/脸图/文本之前捕获；
                             原版 FUN_00411b90 转场前以备份面恢复窗口区，
                             快照不含旧窗口，见 effect_snapshot_display） */
    ogs2_image bg;        /* slot0 可见层（场景面副本） */
    char bg_name[64];     /* slot0 槽名 */
    int bg_dst_x, bg_dst_y, bg_src_x, bg_src_y;
    int has_bg;           /* 可见层有图 */
    ogs2_image chara;     /* slot1 脸图可见层，左下对齐 */
    char chara_name[64];  /* slot1 槽名 */
    int has_chara;
    int chara_visible;
    char slot2_name[64];  /* slot2 槽名（122 登记/BG 清，SPRITE 不写） */
    ogs2_image overlay;   /* slot3 BG_FADE 覆盖可见层 */
    char overlay_name[64]; /* slot3 槽名（空槽判断依据） */
    int has_overlay;      /* 可见层有图（非空槽判断） */
    int overlay_x, overlay_y;
    int overlay_alpha;    /* 首次覆盖（slot3 名空）原版压暗 128，后续 255 */
    char slot4_name[64];  /* slot4 槽名（133 登记/134 清，SPRITE 不写） */
    ogs2_image mask;      /* slot5 掩膜 surface，不直接绘制 */
    int has_mask;         /* surface 有图 */
    char mask_name[64];   /* slot5 槽名 */
    char menu_atlas_name[64];
    sprite sprites[8];    /* SPRITE slot 0..7（原版越界照写，移植开 8） */
    ogs2_image menu_atlas;
    int has_menu_atlas;
    chip chips[MAX_CHIPS];
    int chip_count;
    int32_t menu_flags;
    int hover_chip;
    int menu_cursor; /* 方向光标索引，hover 清除时保留（原版 +0x18） */
    ogs2_textbox box;
    const ogs2_atlas *atlas;
    ogs2_settings settings;
    ogs2_audio *audio;
    ogs2_engine_file_cb file_cb;
    void *file_user;
    uint8_t *msg_copy;      /* 读档恢复的对话框文本自有副本 */
    size_t msg_copy_len;
    uint8_t *name_copy;
    size_t name_copy_len;
    int waiting_msg;
    int waiting_choice;
    int waiting_menu;
    int menu_visible; /* chip 已初绘且未被点选/BG 覆盖 */
    int waiting_book;
    int book_retained;      /* 选中后保留 book 画面至下次 BG */
    int64_t book_fade_until; /* 移出后 BGM0 256 帧淡出停的终点，0 无 */
    int book_hover;
    int book_cursor;        /* 方向光标，hover 清除时保留（原版 chip +0x18，初值0） */
    int book_alpha[6];      /* 悬停交叉淡化 0..256（原版计数 c，±4/帧） */
    int book_desc_alpha[6]; /* 说明文淡入淡出 0..256（±8/帧） */
    int book_accum_ms;      /* BOOK 动画 20ms 步进累积（50fps 原版帧） */
    int book_pulse[6];      /* 稳态光晕脉冲 0..256 ±4/帧 */
    int book_pulse_dir[6];
    int book_wander[6][2];  /* 稳态光晕中心游走 ±8 */
    int book_wander_dir[6][2];
    int book_frame[6];      /* 游走节拍计数 */
    int book_glow_alpha[6]; /* 本步光晕加算 alpha（上升/下降/稳态） */
    uint32_t book_rng;      /* 粒子/抖动随机（LCG，确定性） */
    ogs2_image book_glow;   /* 400x400 光晕面缓存（大256+小32） */
    int has_book_glow;
    struct { int alpha, delay, state, x, y, vy, draw_alpha; }
        book_part[6][16];   /* 每书16粒子，x/y/vy 为 16.16 定点 */
    int waiting_title;      /* 1=TITLE_A 2=TITLE_B（确认框叠在其上） */
    int confirm_kind;       /* SYSG500 确认框：0 无 1 回标题(0xe2) 2 退出(0xe3) */
    int confirm_hover;      /* 0 是 1 否，-1 无 */
    int confirm_cursor;     /* 方向光标 0/1，hover 清除时保留（初值0） */
    int confirm_switch_bright; /* e2/e3 互切：面板矩形快照 alpha160 混回 */
    int confirm_entering;   /* effect83 压暗渐变中，面板未出现 */
    int effect_snapshot_fb; /* 下次转场快照取整帧 fb（含压暗/面板） */
    ogs2_image confirm_img; /* SYSG500 */
    int has_confirm_img;
    int exit_requested;     /* 退出确认是：壳层据此结束（原版 WM_CLOSE） */
    int title_page;         /* TITLE_A 页 0..4，config 持久化（System 尾部） */
    ogs2_settings title_staged; /* TITLE_B 暂存设置，确认才应用 */
    int title_staged_valid;
    int title_confirm_slot; /* TITLE_A 确认框槽位，-1 无 */
    int64_t title_save_stay_until; /* 存后停留 32 帧再退出，0 无 */
    int title_hover;        /* 系统画面悬停编码，-1 无 */
    int title_cursor;       /* 方向光标编码，hover 清除时保留（入场=首编码） */
    ogs2_image title_atlas; /* SYSG102 / SYSG301 */
    int has_title_atlas;
    ogs2_image title_strip; /* SYSG103 章节条 */
    int has_title_strip;
    ogs2_engine_save_info_cb save_info_cb;
    ogs2_engine_save_load_cb save_load_cb;
    ogs2_engine_save_write_cb save_write_cb;
    ogs2_engine_system_write_cb system_write_cb;
    void *save_user;
    int quick_exists_cache;
    int sys_flags_saved; /* G70/G100 已即时落盘位图 */
    int64_t quick_exists_until; /* 快存存在缓存（悬停谓词防逐帧查盘） */
    int window_visible;     /* 消息窗口框显示（WIN_CLR 不关、WIN_HIDE 不关） */
    int book_chips;
    int waiting_pause;
    int32_t wait_ms;          /* WAIT_ALT 相对等待剩余 */
    int wait_click_skip;
    int64_t elapsed_ms;       /* 引擎时钟 */
    int64_t timer_base_ms;    /* TIMER_RST 基准 */
    int64_t wait_until_ms;    /* WAIT 绝对等待终点，-1 无 */
    int effect_type;          /* -1 无特效 */
    int effect_flag;          /* EFFECT flag：1 转场后恢复窗口 */
    int effect_progress;      /* 原版 cur：量程随 type（0..256/160/90/360…） */
    int effect_end;           /* 原版 end */
    int effect_step;          /* 原版 step（带符号） */
    int effect_hold;          /* 终态保留：0无 1停黑 2停白 3停压暗160 4停压暗128 5掩膜终态 6保留旧显示面(prev_fb) 7即时4/5只贴BG面 */
    int effect_rect_x, effect_rect_y; /* 转场 dst 矩形（FUN_00420610 this+0x58） */
    int effect_rect_w, effect_rect_h; /* <=0 = 全帧（EFFECT/84/87 段） */
    int effect_accum_ms;
    int effect_work_cur;      /* 累积型特效已应用到的 cur（target_fb
                                 作显示面工作缓冲，32/37/42/43/68/69） */
    int effect_work_valid;
    int effect_work_jump;     /* 点按跳终帧：原版只以终帧参数画一次，
                                 不补齐中间累积步（FUN_00421600 +0x18） */
    /* ANIM(244) 状态（handler sub_407770 / update sub_40be70） */
    int anim_active;        /* 阻塞 VM 的动画进行中 */
    int anim_type, anim_p2, anim_p3, anim_p4;
    int anim_t, anim_step, anim_end, anim_accum_ms;
    int anim_black_mask;    /* 黑填 rect 的 slot 位图 */
    int anim_snap;          /* prev_fb 作显示面工作缓冲: 1=type1/4累积 2=type5首矩形 */
    int anim_win_visible;   /* ANIM 启动时窗口层在显示面上（终帧恢复窗口区） */
    int bg_alpha;           /* ANIM type1/4/10 的 BG 全局 alpha */
    int bg_black;           /* type10 黑填 BG rect */
    int flicker_active;     /* type1 闪烁层（slot7）后台持续 */
    int flicker_mode;       /* 原版 +0x39420：1后台 2淡出 4淡入，0关 */
    int flicker_t;          /* 原版 +0x39440：BG alpha 0..256 */
    int flicker_frame;      /* 原版 DAT_0046cb98 帧计数，表索引每4帧进1 */
    int flicker_accum_ms;
    char onkey_label[256]; /* 原版 strncpy 0x100 */
    int onkey_active;
    int onkey_kind;
    int32_t onkey_arg;
    /* 模式系统（原版 flags this+8：0x1 skip / 0x10 高速skip / auto） */
    int skip_mode; /* 0 关 1 瞬显等点击 2 MSG不阻塞 */
    int auto_mode;
    int btn_enabled;
    int msg_has_voice;
    int32_t msg_auto_ms;
    int msg_auto_armed; /* auto定时已启动: 点击清auto后定时继续(原版0x6c) */
    int32_t pause_ms; /* PAUSE auto 定时，-1 等点按 */
    char bgm_name[64];
    char se_name[64];
    int desc_mode; /* MENU 说明文 mode0/1 坐标 */
    int waiting_se;
    int waiting_se_chan;
    int waiting_voice;
    int effect_opt2;
    int pending_effect_type; /* -1 无（type0 是合法第二段） */
    int pending_effect_flag;
    int pending_effect_opt3;  /* 第二段速度档（87 原版 idx2） */
    int pending_rect_x, pending_rect_y, pending_rect_w, pending_rect_h;
    int pending_overlay_alpha;
    int pending_precomposite; /* BG_FADE 第二段前 FUN_0040a840 预合成 */
    ogs2_image title_bg;
    int has_title_bg;
    ogs2_image book_atlas;
    int has_book_atlas;
    ogs2_image choice_bg;
    int choice_bg_state;
    ogs2_image choice_glow;
    int choice_glow_state;
    int choice_hover;
    int choice_glow_alpha;
    int choice_glow_arr[6]; /* 逐肢 glow alpha（原版 0xf70+i*8） */
    int choice_glow_step_arr[6]; /* 逐肢 glow 步长（原版 0xf74+i*8，初值 +4） */
    int choice_progress;
    int choice_accum_ms;    /* 入场/退出 20ms 步进累积 */
    int choice_exiting;     /* 退出动画中（VM 阻塞） */
    int choice_exit_progress; /* 0..choice_exit_total */
    int choice_exit_total;  /* 512，skip/字节5关 256 */
    int choice_exit_sel;
    int choice_exit_step;   /* 8 或 256，退出开始时定死（415050 0x730） */
    int choice_cursor;      /* 键盘 cursor，初值 0（下->1 上->末） */
    char menu_default_desc[256]; /* opcode179 默认说明文 */
    size_t menu_default_desc_len;
    int pending_menu_hover0; /* flags0x100000+字节6：转场后 hover=0 */
    char voice_name[64];
    char prev_script[64];   /* 脚本跳转到 TITLE 的统一全重置检测 */
    uint32_t prev_script_gen; /* VM 装载代次：TITLE 内重入亦检测 */
    int win_btn_hover;
    int ptr_x, ptr_y, ptr_valid; /* 最近指针位置（冷却到期重算悬停） */
    int menu_desc_suppressed; /* hover 移出后说明文清空，不回默认（FUN_00416270） */
    int win_btn_state[7];
    int64_t win_btn_cooldown_until; /* 窗口按钮冷却 20 帧(400ms) */
    int sysg400_active;
    ogs2_image sysg400;     /* 鉴赏底图 */
    int has_sysg400;
    ogs2_image sysg401;     /* 鉴赏图块图集 */
    int has_sysg401;
    ogs2_image sysg402;     /* 8bpp 索引命中图（像素-0x21=图块id） */
    int has_sysg402;
    int sysg_unlocked[20];  /* 19 图块 + 全解锁块19 */
    int sysg_hover;         /* 悬停图块 id，-1 无 */
    int sysg_desc_alpha;    /* 说明条淡入 0..256+，+8/帧 */
    int sysg_pulse[20];     /* 悬停脉冲 0..256 ±4/帧 */
    int sysg_pulse_dir[20];
    int sysg_exit_hover;    /* 退出 chip 悬停（src y 614） */
    int sysg_cursor;        /* 方向光标：-2 退出 chip / 图块 id，hover 清除时保留 */
    int sysg_accum_ms;      /* 鉴赏动画 20ms 步进累积 */
    /* backlog 环形 200 条（原版 FUN_00414790/14910：条目 text384/
       voice32/文本索引/语音索引，head 推进环绕覆盖最旧）。
       backlog_next 为下一写入槽，最新条在 next-1。 */
    struct {
        char text[384];
        char voice[32];
        int32_t text_idx;
        int32_t voice_idx;
    } backlog[200];
    int backlog_count;
    int backlog_next;
    int backlog_active;
    int backlog_page; /* 向旧逐条偏移 0..count-3（原版 0x39bc4） */
    int backlog_hover; /* 悬停条目 0..2，-1 无（原版 0x39b98） */
    int backlog_ev;    /* 进入时 EV 背景（条目 x=150，否则 210） */
    int backlog_dedup_next; /* 读档后首条去重（原版 e40/FUN_00414860） */
    int touch_mode;
    int backlog_drag;       /* 滚动条拖动中（原版 FUN_0040ced0/cf60） */
    int backlog_hold_dir;   /* 箭头按住：-1 向旧 +1 向新 0 无 */
    int backlog_hold_accum_ms;
    int backlog_hold_countdown; /* 重复倒计时帧（初值10） */
    int backlog_hold_interval;  /* 重复间隔帧 10->2 加速 */
    int backlog_arrow_state[2]; /* 上/下箭头 0常 1悬停 2按下 */
    int backlog_tap_suppress;   /* press 已滚一格，吞随后 tap */
    int64_t backlog_tap_suppress_until;
    int backlog_drag_y;
    int backlog_drag_page;
    ogs2_image backlog_img; /* SYSG012 */
    int backlog_img_state;  /* 0 未查 1 有图 2 无图 */
    ogs2_image top_img;     /* SYSG006 顶部菜单条 */
    int top_img_state;      /* 0 未查 1 有图 2 无图（降级画条） */
    int top_visible;        /* 原版 this+0x39d4c */
    int top_hover;          /* 0..4，-1 无（原版 0x39d5c） */
    int top_press_item;     /* 按下态项，-1 无（原版 0x39d58） */
    int top_press_ms;       /* 按下态剩余 ms（原版计数 8 帧） */
    int top_pending_cmd;    /* 延迟执行的 command（1/2/3/4/11） */
    int top_key_mode;       /* 按键调出才抢方向/确认（鼠标弹条不抢下层光标） */
    char player_name_n[17]; /* #N 展开（原版 this+0x6a0） */
    char player_name_m[17]; /* #M 展开（原版 this+0x6b0） */
    int window_hidden; /* 右键/Esc 隐藏对话框 */
    int title_save_mode; /* TITLE_A 作存档画面(F1) */
    int ctrl_skip; /* Ctrl 按住快进（原版 flags bit8） */
    int force_unread; /* 小键盘0锁存强制越过未读（flags bit12） */
    int64_t onkey_start_ms;
    int64_t onkey_idle_ms;
    int last_hover_x, last_hover_y; /* ONKEY kind2 鼠标位移判定 */
    int movie_active;
    int32_t movie_x_fp, movie_y_fp; /* 原版 32 位 16.16 定点回绕 */
    int movie_dx, movie_dy, movie_x1, movie_y1;
    int movie_click_skip;
    int movie_accum_ms;
    struct { int x,y,w,h,sx,sy; } thumbs[64];
    int thumb_count;
    char deferred_bgm[2][64];
    int deferred_bgm_chan; /* 原版延迟补播只记最后 BGM 通道（+0x158） */
    uint32_t menu_init_ip; /* MENU_INIT 指令下标，菜单等待存档回退用 */
    char menu_init_script[64];
    char deferred_se[5][64];
    int deferred_se_loop[5];
    /* 原版存档音频槽登记：[kind][chan] 名/loop/衰减/声像/loopPoint。
       kind 序=BGM/SE/VOICE，chan 上限 BGM2/SE5/VOICE5。 */
    char audio_name[3][5][64];
    int audio_loop[3][5];
    int audio_vol[3][5];
    int audio_pan[3][5];
    int32_t audio_loop_point[3][5];
    /* 原版 System.sav 保留区：config 800B 原样（未知字节回写）、
       头未知区 0x330..0x384（长度字段除外回写时重算）、extra 段。
       system_load 读入后保存，system_save 复用；从未读过则用默认
       config 填充、extra 为空。 */
    uint8_t sys_config[800];
    int sys_config_valid;
    uint8_t sys_head_tail[0x384 - 0x330];
    uint8_t *sys_extra;
    size_t sys_extra_len;
    /* 原版 data 结构体模板（0x5AC4）：orig_data_load 读入后保存，
       orig_data_save 以模板为底覆盖已知字段，未知区（标志/窗口
       状态/帧 +0x480 文本/音频槽未知 dword/过期 GOSUB 槽等）
       原样回写，与 sys_config 保留策略一致。回标题/旧档迁移清。 */
    uint8_t *data_struct;
    int done;
    int frame_dirty;          /* 画面状态变化才重合成，静止帧零成本 */
    uint32_t frame_gen;       /* 每合成一帧 +1，壳层据此跳过贴屏 */
    ogs2_image win_img;       /* SYSG001 窗口框图缓存（旧版每帧解码） */
    int win_state;            /* 0 未查 1 有图 2 无图 */
    ogs2_image cursor_img;    /* SYSG013 等待光标图集 */
    int cursor_state;         /* 0 未查 1 有图 2 无图 */
    int cursor_frame;         /* 等待光标当前帧 0..3（变化才脏） */
    uint32_t cursor_ms;       /* 进入等待后的累计 ms（原版计数只在等待时推进、确认复位） */
    ogs2_image win_mask;      /* SYSG001M 窗口按钮像素编号命中图 */
    int win_mask_state;       /* 0 未查 1 有图 2 无图 */
    int slider_drag;          /* TITLE_B 拇指偏移拖动行号，-1 无 */
    int slider_drag_start_x, slider_drag_start_v;
    int slider_hold;          /* 轨道/-/＋按住行号，-1 无 */
    int slider_hold_dir;      /* -1 减 +1 加（轨道按指针侧逐帧定） */
    int slider_hold_track;    /* 1 轨道按住（无预览音）0 -/+ chip */
    int slider_hold_x;        /* 轨道按住最近指针 x */
    int slider_step;          /* 步长 1,1,1,1,2x8,3x8,4... */
    int slider_step_countdown;
    int slider_accum_ms;
    int slider_value[4];      /* 0..256 缓存（主音量100制步进不卡） */
    int slider_tap_suppress;  /* press 已处理，吞随后 tap */
    int64_t slider_tap_suppress_until;
    int window_fade_dir;      /* 窗口淡变：1 淡入 -1 淡出 0 无 */
    int window_fade_alpha;    /* 0..256，±32/20ms 帧 */
    int window_fade_accum_ms;
    int window_fade_block;    /* MSG/opcode150 淡变阻塞 VM */
    int window_shown_once;    /* 首个 MSG 瞬时显示（见 MSG 处理） */
    int win_btn_baked[7];     /* 已烘入框图面的按钮状态，-1 未烘 */
    size_t last_shown;        /* 文字逐字进度，变化才脏 */
    size_t msg_page_start;    /* MSG 分页起始显示字符 */
    size_t msg_page_end;      /* MSG 当前页末（满4行等待清屏） */
    int msg_text_index;       /* 当前 MSG 字符串索引 */
    int msg_opcode;           /* 当前 MSG opcode 103/104（104 强制速度/无光标） */
    /* 已读分表（MSRF.DAT，原版 FUN_00426f80/427180）：每脚本独立
       bitset，name 为大写截断 16B 脚本名，bytes=ceil(字符串总数/8)。
       read_cur 为当前脚本表下标，-1 无。旧全局单表不迁移。 */
    struct read_table {
        char name[17];
        uint32_t bytes;
        uint8_t *bits;
    } *read_tables;
    int read_table_count;
    int read_table_cap;
    int read_cur;
    char read_cur_name[17];
    uint32_t read_cur_strings;
    ogs2_engine_msrf_load_cb msrf_load_cb;
    ogs2_engine_msrf_write_cb msrf_write_cb;
    void *msrf_user;
    /* 上一选择肢快照（原版 Ctrl+R / FUN_0040fc40 case4：选择入口
       快照 +0x1183c，选中时复制到 +0x17300 并写槽102；移植内存
       保存 VM+图层名+窗口/MSG，选中才提交 pending->prev，不写
       槽102 以免与原版结构体快照格式混淆）。 */
    struct prev_choice_snap {
        uint8_t *vm_buf; size_t vm_len;
        char bg_name[64]; int has_bg;
        char chara_name[64]; int has_chara; int chara_visible;
        char overlay_name[64]; int has_overlay; int overlay_alpha;
        int window_visible;
        uint8_t *msg; size_t msg_len; int msg_visible;
        uint8_t *msg_name; size_t msg_name_len;
        int backlog_count; int backlog_next;
    } prev_choice, pending_choice;
    /* CG鉴赏作弊全解锁（长按后门）：G2566 通关标志 + G3000..3164
       CG/H 解锁标志（CGMODE1-9/KAISOU 脚本 IF 实测范围）临时置1，
       原值快照在此，回 TITLE 时恢复；存档序列化时换回原值，
       不写存档。cg_replay=从 KAISOU 进入的 H 回想场景中。 */
    int cg_cheat_active;
    int32_t cg_saved[166];
    int cg_replay;
    /* backlog 回跳快照：每条 MSG 一份（VM 稀疏存档，体积小） */
    struct prev_choice_snap backlog_snap[200];
    uint32_t image_fail_count; /* 图片加载失败计数（不再静默） */
    char image_fail_name[64];  /* 最近失败图名 */
    char status[128];
};

void ogs2_engine_choice_move(ogs2_engine *eng, int dir);
int ogs2_engine_msg_text_x(const ogs2_engine *eng);
static void engine_reset_run(ogs2_engine *eng, int title_flags);
static void book_step(ogs2_engine *eng);
static void book_set_hover(ogs2_engine *eng, int found);
static void book_glow_gen(ogs2_engine *eng);
static void sysg400_step(ogs2_engine *eng);
static void backlog_hold_step(ogs2_engine *eng, uint32_t dt_ms);
static void slider_hold_step(ogs2_engine *eng, uint32_t dt_ms);
static void slider_sync_values(ogs2_engine *eng);
static int title_cursor_codes(const ogs2_engine *eng, int *codes);
static int title_code_rect(const ogs2_engine *eng, int code,
                           int *x, int *y, int *w, int *h);
static void window_fade_step(ogs2_engine *eng, uint32_t dt_ms);
static int open_confirm(ogs2_engine *eng, int kind);
static int sysg400_open_ex(ogs2_engine *eng, int force);
static void cg_cheat_restore(ogs2_engine *eng);
static int cg_jump(ogs2_engine *eng, const char *script, int force_unlock);
static int backlog_rollback(ogs2_engine *eng, int bi);
static void confirm_tap(ogs2_engine *eng, int x, int y);
static void draw_confirm(ogs2_engine *eng);
static int in_rect(int x, int y, int rx, int ry, int rw, int rh);
static int win_btn_hit(ogs2_engine *eng, int x, int y);
static int win_btn_enabled(ogs2_engine *eng, int btn);
static void set_status(ogs2_engine *eng, const char *s)
{
    snprintf(eng->status, sizeof(eng->status), "%s", s);
}

/* G[50] 掩码镜像（条件清）：开 skip 置 bit0、高速(2)另置 bit4；
   关 skip 才清 bit0-3/12-15，高速关另清 bit4-7（原版 0x402510）。
   冷启动/回标题/读档时 skip 本就关则不碰 G50，脚本/System 里的
   bit0-3/12-15 不误清。auto 不碰 G50。 */
static void mirror_g50_on(ogs2_engine *eng, int mode)
{
    int32_t g = 0;
    if (!mode)
        return;
    ogs2_vm_get_var(eng->vm, 8, 50, &g);
    g |= 1;
    if (mode == 2)
        g |= 0x10;
    ogs2_vm_set_var(eng->vm, 8, 50, g);
}
static void mirror_g50_off(ogs2_engine *eng, int prev_mode)
{
    int32_t g = 0;
    if (!prev_mode)
        return; /* 本就关：冷启动不误清 */
    ogs2_vm_get_var(eng->vm, 8, 50, &g);
    g &= ~0xF00F;
    if (prev_mode == 2)
        g &= ~0xF0; /* 高速另清 bit4-7 */
    ogs2_vm_set_var(eng->vm, 8, 50, g);
}
/* 回标题/读档清 config 字节13/15（保留区原样回写时亦为 0）。 */
static void clear_cfg_13_15(ogs2_engine *eng)
{
    if (eng->sys_config_valid) {
        eng->sys_config[13] = 0;
        eng->sys_config[15] = 0;
    }
}
/* 本地时间写 G51-55：月/日/时/分/星期（tm_wday 0=周日）。
   读 System 后与无文件冷启动都写，覆盖存档里的旧时间。 */
static void apply_local_time_g51_55(ogs2_engine *eng)
{
    time_t now = time(NULL);
    struct tm *tp = localtime(&now);
    if (!tp)
        return;
    ogs2_vm_set_var(eng->vm, 8, 51, tp->tm_mon + 1);
    ogs2_vm_set_var(eng->vm, 8, 52, tp->tm_mday);
    ogs2_vm_set_var(eng->vm, 8, 53, tp->tm_hour);
    ogs2_vm_set_var(eng->vm, 8, 54, tp->tm_min);
    ogs2_vm_set_var(eng->vm, 8, 55, tp->tm_wday);
}
/* auto 开关唯一路径（原版 FUN_00402920）：auto_mode + config
   字节13 镜像 + 字节15（关时清、开且字节14 开时置，字节14
   本身不清）+ 窗口按钮1 状态，三处恒同步。auto 不碰 G50。 */
static void set_auto_mode(ogs2_engine *eng, int on)
{
    eng->auto_mode = on != 0;
    if (eng->sys_config_valid) {
        eng->sys_config[13] = eng->auto_mode ? 1 : 0;
        if (!eng->auto_mode)
            eng->sys_config[15] = 0;
        else if (eng->sys_config[14])
            eng->sys_config[15] = 1;
    }
    eng->win_btn_state[1] = eng->auto_mode ? 2 : 0;
}
static void replay_deferred(ogs2_engine *eng);
static void play_ui_se(ogs2_engine *eng, const char *name);
int ogs2_engine_command(ogs2_engine *eng, int cmd);
static void top_update(ogs2_engine *eng, uint32_t dt_ms);
/* 关 skip 的唯一路径：镜像 G50 + 补播延迟音频。 */
static void stop_skip_mode(ogs2_engine *eng)
{
    int prev = eng->skip_mode;
    if (!prev)
        return;
    eng->skip_mode = 0;
    eng->win_btn_state[2] = 0;
    mirror_g50_off(eng, prev);
    replay_deferred(eng);
}
/* 开 skip：setter 本身不互斥清 auto（原版 FUN_00402510；
   互斥只靠 btn/菜单谓词，脚本 SKIP_SET 可与 auto 双开）。 */
static void start_skip_mode(ogs2_engine *eng, int mode)
{
    replay_deferred(eng); /* SKIP_SET 入口先补播延迟音频 */
    eng->skip_mode = mode;
    eng->win_btn_state[2] = mode ? 2 : 0;
    mirror_g50_on(eng, mode);
}
/* ---------- 已读分表 MSRF.DAT（伪C FUN_00426f80 切表/427180 存表/
   4276f0 查/427720 标记）----------
   切表：脚本名大写截断 16B + 字符串总数；同名表尺寸（ceil(总数/8)）
   与文件记录不符时整表丢弃清零（原版 426f80 len!=bytes 分支）。
   存表：头 {u32 条目数, u32 8} + 24B 条目 {name[16], u32 长,
   u32 偏移} + bitset 拼接，偏移相对 bitset 区首（原版读时相对
   seek）。原版每次切表先把旧表写回文件；此处全表驻内存、切表时
   经 write 回调整文件落盘，语义等价。 */
static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static int read_table_find(ogs2_engine *eng, const char *name16)
{
    int i;
    for (i = 0; i < eng->read_table_count; i++)
        if (strncmp(eng->read_tables[i].name, name16, 16) == 0)
            return i;
    return -1;
}
static int read_table_add(ogs2_engine *eng, const char *name16,
                          uint32_t bytes, const uint8_t *bits)
{
    struct read_table *t;
    if (eng->read_table_count >= eng->read_table_cap) {
        int cap = eng->read_table_cap ? eng->read_table_cap * 2 : 16;
        struct read_table *nt = (struct read_table *)realloc(
            eng->read_tables, (size_t)cap * sizeof(*nt));
        if (!nt)
            return -1;
        eng->read_tables = nt;
        eng->read_table_cap = cap;
    }
    t = &eng->read_tables[eng->read_table_count];
    memset(t->name, 0, sizeof(t->name));
    memcpy(t->name, name16, 16);
    t->bytes = bytes;
    t->bits = (uint8_t *)calloc(bytes ? bytes : 1, 1);
    if (!t->bits)
        return -1;
    if (bits && bytes)
        memcpy(t->bits, bits, bytes);
    return eng->read_table_count++;
}
ogs2_err ogs2_engine_msrf_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                               size_t *out_size)
{
    size_t need = 8, pos;
    uint32_t off = 0;
    int i;
    if (!eng || !out_size)
        return OGS2_ERR_INVAL;
    for (i = 0; i < eng->read_table_count; i++)
        need += 24 + eng->read_tables[i].bytes;
    *out_size = need;
    if (!buf)
        return OGS2_OK;
    if (cap < need)
        return OGS2_ERR_RANGE;
    wr32le(buf, (uint32_t)eng->read_table_count);
    wr32le(buf + 4, 8); /* 原版新文件头第二字恒 8（427180） */
    pos = 8;
    for (i = 0; i < eng->read_table_count; i++) {
        struct read_table *t = &eng->read_tables[i];
        memset(buf + pos, 0, 16);
        memcpy(buf + pos, t->name, strlen(t->name) < 16
                                       ? strlen(t->name) : 16);
        wr32le(buf + pos + 16, t->bytes);
        wr32le(buf + pos + 20, off);
        off += t->bytes;
        pos += 24;
    }
    for (i = 0; i < eng->read_table_count; i++) {
        memcpy(buf + pos, eng->read_tables[i].bits,
               eng->read_tables[i].bytes);
        pos += eng->read_tables[i].bytes;
    }
    return OGS2_OK;
}
ogs2_err ogs2_engine_msrf_load(ogs2_engine *eng, const uint8_t *buf,
                               size_t size)
{
    uint32_t count, i;
    size_t bits_base;
    if (!eng || !buf || size < 8)
        return OGS2_ERR_FORMAT;
    count = rd32le(buf);
    if (count > 4096 || size < 8 + (size_t)count * 24)
        return OGS2_ERR_FORMAT;
    bits_base = 8 + (size_t)count * 24;
    /* 先全校验再提交：坏文件不改已有表 */
    for (i = 0; i < count; i++) {
        const uint8_t *e = buf + 8 + (size_t)i * 24;
        uint32_t len = rd32le(e + 16), off = rd32le(e + 20);
        if (len > (1u << 24) || bits_base + off + len > size)
            return OGS2_ERR_FORMAT;
    }
    for (i = 0; i < (uint32_t)eng->read_table_count; i++)
        free(eng->read_tables[i].bits);
    eng->read_table_count = 0;
    eng->read_cur = -1;
    eng->read_cur_name[0] = '\0';
    eng->read_cur_strings = 0;
    for (i = 0; i < count; i++) {
        const uint8_t *e = buf + 8 + (size_t)i * 24;
        char name[17];
        uint32_t len = rd32le(e + 16), off = rd32le(e + 20);
        memset(name, 0, sizeof(name));
        memcpy(name, e, 16);
        if (read_table_find(eng, name) >= 0)
            continue; /* 重名只取首条（原版查找取首个命中） */
        if (read_table_add(eng, name, len, buf + bits_base + off) < 0)
            return OGS2_ERR_NOMEM;
    }
    return OGS2_OK;
}
int ogs2_engine_msrf_flush(ogs2_engine *eng)
{
    size_t size = 0;
    uint8_t *buf;
    int ok;
    if (!eng || !eng->msrf_write_cb)
        return 0;
    if (ogs2_engine_msrf_save(eng, NULL, 0, &size) != OGS2_OK)
        return 0;
    buf = (uint8_t *)malloc(size ? size : 1);
    if (!buf)
        return 0;
    ok = ogs2_engine_msrf_save(eng, buf, size, &size) == OGS2_OK &&
         eng->msrf_write_cb(eng->msrf_user, buf, size);
    free(buf);
    return ok;
}
void ogs2_engine_set_msrf_cb(ogs2_engine *eng,
                             ogs2_engine_msrf_load_cb load_cb,
                             ogs2_engine_msrf_write_cb write_cb, void *user)
{
    const uint8_t *data = NULL;
    size_t size = 0;
    if (!eng)
        return;
    eng->msrf_load_cb = load_cb;
    eng->msrf_write_cb = write_cb;
    eng->msrf_user = user;
    if (load_cb && load_cb(user, &data, &size) && data && size)
        ogs2_engine_msrf_load(eng, data, size); /* 坏文件丢弃，不阻断 */
}
void ogs2_engine_set_player_names(ogs2_engine *eng, const char *name_n,
                                  const char *name_m)
{
    if (!eng)
        return;
    snprintf(eng->player_name_n, sizeof(eng->player_name_n), "%s",
             name_n ? name_n : "");
    snprintf(eng->player_name_m, sizeof(eng->player_name_m), "%s",
             name_m ? name_m : "");
}
/* 脚本切换时切已读表（原版 FUN_00401b20 装载脚本后、字符串总数
   非 0 才切）。同名同总数不重复切。切表前整文件落盘（存旧表）。 */
static void read_switch(ogs2_engine *eng)
{
    const char *sn = ogs2_vm_script_name(eng->vm);
    uint32_t strings = ogs2_vm_string_count(eng->vm);
    char name[17];
    size_t i;
    int idx;
    uint32_t bytes;
    if (!sn || !sn[0] || strings == 0)
        return;
    memset(name, 0, sizeof(name));
    for (i = 0; i < 16 && sn[i]; i++) {
        char c = sn[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        name[i] = c;
    }
    if (eng->read_cur >= 0 && strcmp(name, eng->read_cur_name) == 0 &&
        strings == eng->read_cur_strings)
        return;
    ogs2_engine_msrf_flush(eng); /* 存旧表（原版 426f80 先 427180） */
    bytes = (strings + 7) / 8;
    idx = read_table_find(eng, name);
    if (idx < 0) {
        idx = read_table_add(eng, name, bytes, NULL);
    } else if (eng->read_tables[idx].bytes != bytes) {
        /* 尺寸不符整表丢弃清零（原版 len!=bytes 分支） */
        free(eng->read_tables[idx].bits);
        eng->read_tables[idx].bits =
            (uint8_t *)calloc(bytes ? bytes : 1, 1);
        eng->read_tables[idx].bytes = bytes;
        if (!eng->read_tables[idx].bits)
            idx = -1;
    }
    eng->read_cur = idx;
    snprintf(eng->read_cur_name, sizeof(eng->read_cur_name), "%s", name);
    eng->read_cur_strings = strings;
}
static int read_test(ogs2_engine *eng, int idx)
{
    struct read_table *t;
    if (idx < 0 || eng->read_cur < 0)
        return 0;
    t = &eng->read_tables[eng->read_cur];
    if ((uint32_t)idx >= eng->read_cur_strings ||
        (uint32_t)(idx / 8) >= t->bytes)
        return 0;
    return (t->bits[idx / 8] >> (idx % 8)) & 1;
}
static void read_mark(ogs2_engine *eng, int idx)
{
    struct read_table *t;
    if (idx < 0 || eng->read_cur < 0)
        return;
    t = &eng->read_tables[eng->read_cur];
    if ((uint32_t)idx >= eng->read_cur_strings ||
        (uint32_t)(idx / 8) >= t->bytes)
        return;
    t->bits[idx / 8] |= (uint8_t)(1u << (idx % 8));
}
/* 组B 文字速度：tick 表 0,0,1,2,3（索引=组B值，50fps tick=20ms；
   值0 瞬显）。settings.text_speed 为派生毫秒值，壳层菜单同步改它。 */
static int text_speed_ms(const ogs2_settings *s)
{
    static const int tick[5] = {0, 0, 1, 2, 3};
    int lvl = s->text_speed_level;
    if (lvl < 0) lvl = 0;
    if (lvl > 3) lvl = 3;
    if (lvl == 0) return 0;
    return (tick[lvl] + 1) * 20;
}
/* config 字节5 特效开关（switches[2]）：关=选择肢动画/glow/EFFECT 即时 */
static int effect_enabled(const ogs2_engine *eng)
{
    return eng->settings.switches[2] != 0;
}
/* 窗口淡入淡出（FUN_004116c0/411960/41120f0）：config 字节5
   开时 alpha 0<->256 ±32/帧（20ms），关时瞬时；淡入脸图
   alpha+16 领先，按钮烘在框图面内随框图 alpha。block=1 时
   阻塞 VM/输入（MSG 入场、opcode150 原版状态 0x87）。 */
static void window_fade_start(ogs2_engine *eng, int dir, int block)
{
    if (!effect_enabled(eng)) {
        eng->window_fade_dir = 0;
        eng->window_fade_block = 0;
        eng->window_fade_alpha = dir > 0 ? 256 : 0;
        if (dir < 0 && !eng->window_hidden)
            eng->window_visible = 0;
        return;
    }
    eng->window_fade_dir = dir;
    eng->window_fade_alpha = dir > 0 ? 0 : 256;
    eng->window_fade_accum_ms = 0;
    eng->window_fade_block = block;
    eng->frame_dirty = 1;
}
static void window_fade_step(ogs2_engine *eng, uint32_t dt_ms)
{
    if (!eng->window_fade_dir)
        return;
    eng->window_fade_accum_ms += (int)dt_ms;
    if (eng->window_fade_accum_ms > 270)
        eng->window_fade_accum_ms = 270;
    while (eng->window_fade_accum_ms >= 20 && eng->window_fade_dir) {
        eng->window_fade_accum_ms -= 20;
        eng->window_fade_alpha += 32 * eng->window_fade_dir;
        eng->frame_dirty = 1;
        if (eng->window_fade_alpha >= 256) {
            eng->window_fade_alpha = 256;
            eng->window_fade_dir = 0;
            eng->window_fade_block = 0;
        } else if (eng->window_fade_alpha <= 0) {
            eng->window_fade_alpha = 0;
            eng->window_fade_dir = 0;
            eng->window_fade_block = 0;
            if (!eng->window_hidden)
                eng->window_visible = 0; /* opcode150 淡出终态 */
        }
    }
}
/* 系统画面互切/阻塞清除共用的瞬时态清零：drag/sysg/book/choice/
   menu_flags/exit/waiting_voice 一并清，二次进入不带旧状态。 */
static void clear_transient_ui(ogs2_engine *eng)
{
    int i;
    eng->slider_drag = -1; eng->slider_hold = -1;
    eng->slider_tap_suppress = 0;
    eng->backlog_drag = 0; eng->backlog_drag_y = 0;
    eng->backlog_hold_dir = 0; eng->backlog_tap_suppress = 0;
    eng->backlog_arrow_state[0] = eng->backlog_arrow_state[1] = 0;
    eng->confirm_switch_bright = 0;
    eng->window_fade_dir = 0; eng->window_fade_block = 0;
    eng->backlog_drag_page = 0;
    eng->sysg_hover = -1; eng->sysg_desc_alpha = 0;
    eng->sysg_exit_hover = 0; eng->sysg_accum_ms = 0;
    eng->sysg_cursor = -2; eng->confirm_cursor = 0;
    eng->title_cursor = -1; eng->menu_desc_suppressed = 0;
    for (i = 0; i < 20; i++) {
        eng->sysg_pulse[i] = 0; eng->sysg_pulse_dir[i] = 4;
    }
    eng->book_hover = -1; eng->book_cursor = 0; eng->book_accum_ms = 0;
    eng->book_fade_until = 0;
    for (i = 0; i < 6; i++) {
        eng->book_alpha[i] = eng->book_desc_alpha[i] = 0;
        eng->book_pulse[i] = eng->book_glow_alpha[i] = 0;
        eng->book_pulse_dir[i] = 4; eng->book_frame[i] = 0;
        eng->choice_glow_arr[i] = 0; eng->choice_glow_step_arr[i] = 4;
    }
    eng->choice_hover = -1; eng->choice_cursor = 0;
    eng->choice_exiting = 0; eng->choice_exit_progress = 0;
    eng->choice_exit_sel = 0; eng->choice_accum_ms = 0;
    eng->choice_glow_alpha = 0;
    eng->menu_flags = 0; eng->pending_menu_hover0 = 0;
    eng->exit_requested = 0;
    eng->waiting_voice = 0;
}
/* ONKEY 触发（原版 FUN_00405e00）：跳标签、清特效、VM 解阻塞。
   不清 menu_flags/window_hidden（原版菜单/窗口对象不动，标签
   代码可继续 THUMB/绘制）；系统画面（TITLE/确认/SYSG400/
   backlog）期间原版不跑游戏 update，ONKEY 不触发。 */
static int onkey_can_trigger(const ogs2_engine *eng)
{
    return !eng->waiting_title && !eng->confirm_kind &&
           !eng->sysg400_active && !eng->backlog_active;
}
static void clear_onkey_blocking(ogs2_engine *eng)
{
    eng->waiting_msg = eng->waiting_choice = eng->waiting_menu = 0;
    eng->waiting_book = eng->waiting_pause = 0;
    eng->waiting_se = 0; eng->waiting_voice = 0;
    eng->effect_type = -1;
    eng->pending_effect_type = -1; eng->pending_overlay_alpha = 0;
    eng->anim_active = 0; eng->anim_snap = 0;
    eng->movie_active = 0;
    eng->menu_visible = 0;
    eng->book_retained = 0;
    eng->choice_exiting = 0;
    eng->pending_menu_hover0 = 0;
}

/* 读档/快照恢复共用的瞬时态清零：确认框/暂存/effect 终态/
   flicker/pending effect/MSG auto·voice/desc/窗口按钮/backlog
   悬停/延迟 SE loop/逐字进度/book chip 数/等待子状态/onkey
   计时/快存缓存。恢复的画面不得被读档前的黑白终态、按钮
   active 态或旧 MSG 索引污染。 */
static void clear_load_transient(ogs2_engine *eng)
{
    int i;
    eng->confirm_kind = 0; eng->confirm_hover = -1;
    eng->title_staged_valid = 0; eng->title_hover = -1;
    eng->title_confirm_slot = -1; eng->title_save_stay_until = 0;
    eng->effect_hold = 0; eng->flicker_mode = 0;
    eng->flicker_t = 0; eng->flicker_frame = 0; eng->flicker_accum_ms = 0;
    eng->pending_effect_flag = 0; eng->pending_effect_opt3 = 0;
    eng->effect_flag = 0; eng->effect_progress = 0;
    eng->effect_end = 0; eng->effect_step = 0; eng->effect_accum_ms = 0;
    eng->effect_opt2 = 0;
    eng->msg_has_voice = 0; eng->msg_auto_ms = 0; eng->msg_auto_armed = 0;
    eng->pause_ms = -1;
    eng->desc_mode = 0; eng->menu_default_desc_len = 0;
    eng->menu_default_desc[0] = 0;
    for (i = 0; i < 7; i++) eng->win_btn_state[i] = 0;
    eng->win_btn_hover = 0; eng->win_btn_cooldown_until = 0;
    eng->backlog_hover = -1; eng->backlog_ev = 0;
    memset(eng->deferred_se_loop, 0, sizeof(eng->deferred_se_loop));
    eng->last_shown = 0;
    eng->book_chips = 0;
    eng->wait_click_skip = 0; eng->waiting_se_chan = 0;
    eng->onkey_label[0] = 0; eng->onkey_kind = 0; eng->onkey_arg = 0;
    eng->onkey_start_ms = 0; eng->onkey_idle_ms = 0;
    eng->quick_exists_cache = 0; eng->quick_exists_until = 0;
    eng->choice_progress = 256; eng->choice_exit_total = 512;
    eng->choice_exit_step = 8;
    eng->anim_type = eng->anim_p2 = eng->anim_p3 = eng->anim_p4 = 0;
    eng->anim_t = eng->anim_step = eng->anim_end = 0;
    eng->anim_accum_ms = 0;
    clear_transient_ui(eng);
}

static ogs2_err find_entry(ogs2_engine *eng, ogs2_pak_kind kind,
                           const char *name, ogs2_pak_entry *out)
{
    int pass, i;
    for (pass = 0; pass < 3; pass++) {
        for (i = eng->pak_count - 1; i >= 0; i--) {
            ogs2_pak_kind k = eng->paks[i].kind;
            if (pass == 0 && k != OGS2_PAK_CHS)
                continue;
            if (pass == 1 && k != kind)
                continue;
            if (pass == 2 && k != OGS2_PAK_OTHER)
                continue;
            if (ogs2_pak_find(&eng->paks[i].pak, name, out) == OGS2_OK)
                return OGS2_OK;
        }
    }
    return OGS2_ERR_RANGE;
}

static ogs2_err load_script(void *user, const uint8_t *name, size_t name_len,
                            const ogs2_scw **out_scw)
{
    ogs2_engine *eng = (ogs2_engine *)user;
    char buf[64];
    int i;
    ogs2_pak_entry entry;
    script_slot *slot;
    if (name_len >= sizeof(buf))
        return OGS2_ERR_RANGE;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    for (i = 0; i < eng->script_count; i++) {
        if (eng->scripts[i].loaded &&
            strcmp(eng->scripts[i].name, buf) == 0) {
            *out_scw = &eng->scripts[i].scw;
            return OGS2_OK;
        }
    }
    if (find_entry(eng, OGS2_PAK_SCR, buf, &entry) != OGS2_OK) {
        const uint8_t *data = NULL; size_t size = 0;
        if (!eng->file_cb || !eng->file_cb(eng->file_user, OGS2_PAK_SCR,
                                           buf, &data, &size) || !data)
            return OGS2_ERR_RANGE;
        entry.data = data; entry.size = size;
    }
    if (eng->script_count >= MAX_SCRIPTS)
        return OGS2_ERR_NOMEM;
    slot = &eng->scripts[eng->script_count];
    memset(slot, 0, sizeof(*slot));
    if (name_len >= sizeof(slot->name))
        return OGS2_ERR_RANGE;
    memcpy(slot->name, buf, name_len + 1);
    if (ogs2_scw_load(entry.data, entry.size, &slot->scw) != OGS2_OK)
        return OGS2_ERR_FORMAT;
    slot->loaded = 1;
    eng->script_count++;
    *out_scw = &slot->scw;
    return OGS2_OK;
}

ogs2_engine *ogs2_engine_new(void)
{
    ogs2_engine *eng = (ogs2_engine *)calloc(1, sizeof(*eng));
    ogs2_vm_host host;
    if (!eng)
        return NULL;
    if (ogs2_fb_init(&eng->fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK ||
        ogs2_fb_init(&eng->prev_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK ||
        ogs2_fb_init(&eng->scratch_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK ||
        ogs2_fb_init(&eng->target_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK ||
        ogs2_fb_init(&eng->scene_fb, OGS2_LOGICAL_W, OGS2_LOGICAL_H) != OGS2_OK) {
        ogs2_fb_free(&eng->fb);
        ogs2_fb_free(&eng->prev_fb);
        ogs2_fb_free(&eng->scratch_fb);
        ogs2_fb_free(&eng->target_fb);
        ogs2_fb_free(&eng->scene_fb);
        free(eng);
        return NULL;
    }
    ogs2_settings_default(&eng->settings);
    eng->effect_type = -1;
    eng->pending_effect_type = -1;
    eng->hover_chip = -1;
    eng->menu_cursor = 0;
    eng->choice_hover = -1;
    eng->book_hover = -1;
    eng->sysg_cursor = -2;
    eng->title_confirm_slot = -1;
    eng->confirm_hover = -1;
    eng->title_hover = -1;
    eng->title_cursor = -1;
    eng->slider_drag = -1; eng->slider_hold = -1;
    { int i; for (i = 0; i < 7; i++) eng->win_btn_baked[i] = -1; }
    eng->window_fade_alpha = 256;
    eng->overlay_alpha = 255;
    eng->bg_alpha = 255;
    eng->wait_until_ms = -1;
    eng->chara_visible = 1;
    eng->read_cur = -1;
    eng->backlog_hover = -1;
    eng->sysg_hover = -1;
    eng->msg_text_index = -1;
    eng->last_hover_x = eng->last_hover_y = -1;
    host.user = eng;
    host.load_script = load_script;
    eng->vm = ogs2_vm_new(&host);
    eng->audio = ogs2_audio_new();
    if (!eng->vm || !eng->audio) {
        ogs2_vm_free(eng->vm);
        ogs2_audio_free(eng->audio);
        ogs2_fb_free(&eng->fb);
        ogs2_fb_free(&eng->prev_fb);
        ogs2_fb_free(&eng->scratch_fb);
        ogs2_fb_free(&eng->target_fb);
        ogs2_fb_free(&eng->scene_fb);
        free(eng);
        return NULL;
    }
    /* 无 System.sav 冷启动默认：G60=1 + 本地时间 G51-55；
       有文件时 system_load 覆盖 G60 并重写时间。 */
    ogs2_vm_set_var(eng->vm, 8, 60, 1);
    apply_local_time_g51_55(eng);
    ogs2_engine_apply_volume(eng); /* 音频默认值与 settings 对齐 */
    set_status(eng, "[engine] no game data");
    return eng;
}

void ogs2_engine_free(ogs2_engine *eng)
{
    int i;
    if (!eng)
        return;
    for (i = 0; i < eng->pak_count; i++)
        ogs2_pak_close(&eng->paks[i].pak);
    for (i = 0; i < eng->script_count; i++)
        if (eng->scripts[i].loaded)
            ogs2_scw_free(&eng->scripts[i].scw);
    ogs2_vm_free(eng->vm);
    ogs2_audio_free(eng->audio);
    free(eng->msg_copy);
    free(eng->name_copy);
    free(eng->prev_choice.vm_buf); free(eng->prev_choice.msg);
    free(eng->prev_choice.msg_name);
    free(eng->pending_choice.vm_buf); free(eng->pending_choice.msg);
    free(eng->pending_choice.msg_name);
    for (i = 0; i < 200; i++) {
        free(eng->backlog_snap[i].vm_buf);
        free(eng->backlog_snap[i].msg);
        free(eng->backlog_snap[i].msg_name);
    }
    free(eng->sys_extra);
    free(eng->data_struct);
    ogs2_image_free(&eng->bg);
    ogs2_image_free(&eng->chara);
    ogs2_image_free(&eng->overlay);
    ogs2_image_free(&eng->mask);
    ogs2_image_free(&eng->menu_atlas);
    ogs2_image_free(&eng->title_bg);
    ogs2_image_free(&eng->book_atlas);
    ogs2_image_free(&eng->choice_bg);
    ogs2_image_free(&eng->choice_glow);
    ogs2_image_free(&eng->sysg400);
    ogs2_image_free(&eng->sysg401);
    ogs2_image_free(&eng->sysg402);
    ogs2_image_free(&eng->book_glow);
    ogs2_image_free(&eng->backlog_img);
    ogs2_image_free(&eng->top_img);
    ogs2_engine_msrf_flush(eng); /* 原版析构存表（427180） */
    for (i = 0; i < eng->read_table_count; i++)
        free(eng->read_tables[i].bits);
    free(eng->read_tables);
    ogs2_image_free(&eng->confirm_img);
    ogs2_image_free(&eng->title_atlas);
    ogs2_image_free(&eng->title_strip);
    ogs2_image_free(&eng->win_img);
    ogs2_image_free(&eng->cursor_img);
    ogs2_image_free(&eng->win_mask);
    for (i = 0; i < 8; i++) {
        ogs2_image_free(&eng->sprites[i].img);
        ogs2_image_free(&eng->sprites[i].disp);
    }
    ogs2_fb_free(&eng->fb);
    ogs2_fb_free(&eng->prev_fb);
    ogs2_fb_free(&eng->scratch_fb);
    ogs2_fb_free(&eng->target_fb);
    ogs2_fb_free(&eng->scene_fb);
    free(eng);
}

ogs2_err ogs2_engine_add_pak(ogs2_engine *eng, ogs2_pak_kind kind,
                             const uint8_t *data, size_t size)
{
    ogs2_err err;
    if (!eng || eng->pak_count >= MAX_PAKS)
        return OGS2_ERR_INVAL;
    err = ogs2_pak_open(data, size, &eng->paks[eng->pak_count].pak);
    if (err != OGS2_OK)
        return err;
    eng->paks[eng->pak_count].kind = kind;
    eng->pak_count++;
    return OGS2_OK;
}

ogs2_err ogs2_engine_add_pak_file(ogs2_engine *eng, ogs2_pak_kind kind,
                                  ogs2_pak_read_at read_at, void *user,
                                  size_t size)
{
    ogs2_err err;
    if (!eng || eng->pak_count >= MAX_PAKS)
        return OGS2_ERR_INVAL;
    err = ogs2_pak_open_file(read_at, user, size,
                             &eng->paks[eng->pak_count].pak);
    if (err != OGS2_OK)
        return err;
    eng->paks[eng->pak_count].kind = kind;
    eng->pak_count++;
    return OGS2_OK;
}

void ogs2_engine_set_file_cb(ogs2_engine *eng, ogs2_engine_file_cb cb,
                             void *user)
{
    eng->file_cb = cb;
    eng->file_user = user;
}

ogs2_audio *ogs2_engine_audio(ogs2_engine *eng)
{
    return eng->audio;
}

void ogs2_engine_apply_volume(ogs2_engine *eng)
{
    ogs2_settings *s;
    if (!eng || !eng->audio)
        return;
    s = &eng->settings;
    ogs2_audio_set_master_volume(eng->audio, s->volume);
    /* 原版 config 偏移直传（FUN_0041ca10：滑杆-256；通道层
       3*cfg-脚本vol）。启用开关在 PLAY 处判（原版开关
       24 BGM/25 SE/26 VOICE），不在音量上清零。 */
    ogs2_audio_set_cfg_volume(eng->audio, OGS2_AUDIO_BGM, s->bgm_volume - 256);
    ogs2_audio_set_cfg_volume(eng->audio, OGS2_AUDIO_SE, s->se_volume - 256);
    ogs2_audio_set_cfg_volume(eng->audio, OGS2_AUDIO_VOICE,
                              s->voice_volume - 256);
}

void ogs2_engine_set_save_cb(ogs2_engine *eng,
                             ogs2_engine_save_info_cb info_cb,
                             ogs2_engine_save_load_cb load_cb, void *user)
{
    if (!eng)
        return;
    eng->save_info_cb = info_cb;
    eng->save_load_cb = load_cb;
    eng->save_user = user;
}

void ogs2_engine_set_save_write_cb(ogs2_engine *eng,
                                   ogs2_engine_save_write_cb write_cb)
{
    if (eng)
        eng->save_write_cb = write_cb;
}

void ogs2_engine_set_system_write_cb(ogs2_engine *eng,
                                     ogs2_engine_system_write_cb write_cb)
{
    if (eng)
        eng->system_write_cb = write_cb;
}

void ogs2_engine_set_atlas(ogs2_engine *eng, const ogs2_atlas *atlas)
{
    eng->atlas = atlas;
}

ogs2_settings *ogs2_engine_settings(ogs2_engine *eng)
{
    return &eng->settings;
}

/* 预装载脚本校验（入缓存）：start/回标题失败时不毁当前状态。 */
static int script_preload_ok(ogs2_engine *eng, const char *name)
{
    const ogs2_scw *scw = NULL;
    size_t len = strlen(name);
    if (len > 16)
        len = 16; /* 同 VM load_named 截断 */
    return load_script(eng, (const uint8_t *)name, len,
                       &scw) == OGS2_OK && scw != NULL;
}
static void sync_prev_script(ogs2_engine *eng)
{
    snprintf(eng->prev_script, sizeof(eng->prev_script), "%s",
             ogs2_vm_script_name(eng->vm));
    eng->prev_script_gen = ogs2_vm_script_gen(eng->vm);
}

ogs2_err ogs2_engine_start_script(ogs2_engine *eng, const char *name)
{
    if (!eng || !name)
        return OGS2_ERR_INVAL;
    if (!script_preload_ok(eng, name))
        return OGS2_ERR_RANGE; /* 失败不 reset、不毁当前运行 */
    engine_reset_run(eng, strcmp(name, "TITLE") == 0 ? 1 : 0);
    if (ogs2_vm_start(eng->vm, name) == OGS2_OK) {
        sync_prev_script(eng);
        read_switch(eng);
        set_status(eng, "running");
        return OGS2_OK;
    }
    return OGS2_ERR_RANGE;
}

const char *ogs2_engine_script_name(const ogs2_engine *eng)
{
    return eng ? ogs2_vm_script_name(eng->vm) : "";
}

uint32_t ogs2_engine_menu_count(const ogs2_engine *eng)
{
    return eng && eng->waiting_menu ? (uint32_t)eng->chip_count : 0;
}

void ogs2_engine_menu_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h)
{
    if (!eng) {
        *x = *y = *w = *h = 0;
        return;
    }
    ogs2_engine_menu_chip_rect(eng, index, x, y, w, h);
}

ogs2_err ogs2_engine_start(ogs2_engine *eng)
{
    static const char *names[] = { "TITLE", "MAINLOOP", "START", "MAIN" }; /* 原版入口 TITLE */
    size_t i;
    int p;
    if (!eng)
        return OGS2_ERR_INVAL;
    /* 先校验入口可装载再 reset：全失败不毁当前状态。入口为
       TITLE 时按原版装载 TITLE 复位清 cfg13/15（冷启动残留
       cfg13=1 不得禁用窗口按钮）；G50 仍条件清不误清。 */
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!script_preload_ok(eng, names[i]))
            continue;
        engine_reset_run(eng, strcmp(names[i], "TITLE") == 0 ? 1 : 0);
        if (ogs2_vm_start(eng->vm, names[i]) == OGS2_OK) {
            sync_prev_script(eng);
            read_switch(eng);
            set_status(eng, "running");
            return OGS2_OK;
        }
        return OGS2_ERR_RANGE;
    }
    for (p = eng->pak_count - 1; p >= 0; p--) {
        ogs2_pak_entry entry;
        if (eng->paks[p].kind != OGS2_PAK_SCR &&
            eng->paks[p].kind != OGS2_PAK_OTHER)
            continue;
        if (ogs2_pak_entry_at(&eng->paks[p].pak, 0, &entry) == OGS2_OK &&
            script_preload_ok(eng, entry.name)) {
            engine_reset_run(eng,
                             strcmp(entry.name, "TITLE") == 0 ? 1 : 0);
            if (ogs2_vm_start(eng->vm, entry.name) == OGS2_OK) {
                sync_prev_script(eng);
                read_switch(eng);
                set_status(eng, "running (first script)");
                return OGS2_OK;
            }
            return OGS2_ERR_RANGE;
        }
    }
    set_status(eng, "[pak] SCR pak not found: copy game data to Documents/game/");
    return OGS2_ERR_RANGE;
}

/* 按名加载 GRP 到 dst；成功返回 1。BLACK/WHITE 是普通图名（原版无特殊分支）。 */
static int load_image(ogs2_engine *eng, ogs2_image *dst,
                      const uint8_t *name, size_t name_len, char *name_out)
{
    char buf[64];
    ogs2_pak_entry entry;
    ogs2_image img;
    if (!name)
        return 0;
    /* 冷门长名：原版槽名 strncpy 16 字节、装载按截断名查包
       （FUN_00410120/00424870）；移植名缓冲 64，超长截断查包
       而非整条拒绝（旧实现 >=64 直接失败且不登记）。 */
    if (name_len >= sizeof(buf))
        name_len = sizeof(buf) - 1;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    if (find_entry(eng, OGS2_PAK_GRP, buf, &entry) != OGS2_OK) {
        const uint8_t *data = NULL; size_t size = 0;
        if (eng->file_cb && eng->file_cb(eng->file_user, OGS2_PAK_GRP,
                                         buf, &data, &size) && data) {
            entry.data = data; entry.size = size;
        } else {
        eng->image_fail_count++;
        snprintf(eng->image_fail_name, sizeof(eng->image_fail_name),
                 "%s", buf);
        return 0;
        }
    }
    memset(&img, 0, sizeof(img));
    if (ogs2_grp_decode(entry.data, entry.size, &img) != OGS2_OK) {
        eng->image_fail_count++;
        snprintf(eng->image_fail_name, sizeof(eng->image_fail_name),
                 "%s", buf);
        return 0;
    }
    ogs2_image_free(dst);
    *dst = img;
    if (name_out)
        snprintf(name_out, 64, "%s", buf);
    return 1;
}

/* 存档恢复用：按名装图并更新 has 标志（BLACK 按普通图名处理）。 */
static void set_image(ogs2_engine *eng, ogs2_image *dst, int *has,
                      char *name_store, const uint8_t *name, size_t name_len)
{
    if (load_image(eng, dst, name, name_len, name_store))
        *has = 1;
    else {
        ogs2_image_free(dst);
        *has = 0;
        name_store[0] = '\0';
    }
}

/* 图像克隆（surface 与可见层各持一份，单块 px+alpha+index 布局
   与 ogs2_grp_decode 一致，ogs2_image_free 只释放 px）。 */
static int image_clone(ogs2_image *dst, const ogs2_image *src)
{
    size_t pixels, extra = 0;
    uint16_t *px;
    if (!src->px || src->width <= 0 || src->height <= 0)
        return 0;
    pixels = (size_t)src->width * (size_t)src->height;
    if (src->alpha) extra += pixels;
    if (src->index) extra += pixels;
    px = (uint16_t *)malloc(pixels * 2 + extra);
    if (!px)
        return 0;
    memcpy(px, src->px, pixels * 2);
    ogs2_image_free(dst);
    *dst = *src;
    dst->px = px;
    dst->alpha = src->alpha ? (uint8_t *)(px + pixels) : NULL;
    if (src->alpha)
        memcpy(dst->alpha, src->alpha, pixels);
    dst->index = src->index
        ? (uint8_t *)(px + pixels) + (src->alpha ? pixels : 0) : NULL;
    if (src->index)
        memcpy(dst->index, src->index, pixels);
    return 1;
}
/* 可见层图同步到 slot surface（BG/CHARA/BG_FADE/MASK 登记加载时
   原版同一 surface；SPRITE 只改 surface 不反向同步可见层）。 */
static void surface_sync(ogs2_engine *eng, int slot, const ogs2_image *img)
{
    if (slot < 0 || slot >= 8)
        return;
    eng->sprites[slot].has = image_clone(&eng->sprites[slot].img, img);
}
/* MASK 掩膜字节平面（FUN_004071b0/00410010 + worker 0x433c90）：
   120 强制 8bpp(type1)、121 强制 32bpp(type2)。worker 每像素读
   掩膜面 1 字节、行步长=面 pitch-width（0x430c50 确证），故
   32bpp 面读到的是每行前 width 字节的 BGRA 字节流（首 width/4
   像素的 B,G,R,A 循环），不是灰度。移植把该字节流物化为 index
   平面供 mask_blend 直接查表；RGB 经 565 量化，低位近似。
   8bpp 文件强制 32bpp 时调色板 RGB 入字节流、alpha=0；
   24/32bpp 文件强制 8bpp 的索引化公式未确证，不物化（走灰度）。 */
static void mask_apply_bpp(ogs2_image *img, int eff_bpp)
{
    size_t pixels;
    uint16_t *px;
    uint8_t *alpha = NULL, *index;
    int x, y, bytes;
    if (!img->px || img->width <= 0 || img->height <= 0 ||
        eff_bpp <= 8)
        return;
    pixels = (size_t)img->width * (size_t)img->height;
    px = (uint16_t *)malloc(pixels * 2 +
                            (img->alpha ? pixels : 0) + pixels);
    if (!px)
        return;
    memcpy(px, img->px, pixels * 2);
    if (img->alpha) {
        alpha = (uint8_t *)(px + pixels);
        memcpy(alpha, img->alpha, pixels);
    }
    index = (uint8_t *)(px + pixels) + (img->alpha ? pixels : 0);
    bytes = eff_bpp / 8;
    for (y = 0; y < img->height; y++) {
        for (x = 0; x < img->width; x++) {
            size_t si = (size_t)y * (size_t)img->width +
                        (size_t)(x / bytes);
            uint16_t v = img->px[si];
            int chan = x % bytes;
            index[(size_t)y * (size_t)img->width + x] =
                chan == 0 ? (uint8_t)((v & 31) << 3) :
                chan == 1 ? (uint8_t)(((v >> 5) & 63) << 2) :
                chan == 2 ? (uint8_t)(((v >> 11) & 31) << 3) :
                            (img->alpha ? img->alpha[si] : 0);
        }
    }
    free(img->px);
    img->px = px;
    img->alpha = alpha;
    img->index = index;
    img->src_bpp = eff_bpp;
}
static void sprite_clear_disp(sprite *s)
{
    ogs2_image_free(&s->disp);
    s->has_disp = 0;
}

/* 槽名镜像到 S 变量（FUN_00410120 登记时 FUN_004019e0
   strncpy(S[slot], name, 0x80)，slot0..5；加载失败不登记、
   镜像不改，清除登记镜像空串）。脚本可读 S0..S5。 */
static void mirror_slot_name(ogs2_engine *eng, int slot, const char *name)
{
    if (eng->vm && slot >= 0 && slot <= 5 && name)
        ogs2_vm_set_str_var(eng->vm, slot, (const uint8_t *)name,
                            strlen(name));
}

static void msg_page_setup(ogs2_engine *eng);
static void msg_recompute_total(ogs2_engine *eng);
/* 上一选择肢快照：pending 在选择入口拍，选中提交为 prev。 */
static void snap_clear(struct prev_choice_snap *sn)
{
    free(sn->vm_buf); free(sn->msg); free(sn->msg_name);
    memset(sn, 0, sizeof(*sn));
}
static void snap_take(ogs2_engine *eng, struct prev_choice_snap *sn)
{
    size_t need = 0;
    snap_clear(sn);
    if (ogs2_vm_save(eng->vm, NULL, 0, &need) != OGS2_OK || !need)
        return;
    sn->vm_buf = (uint8_t *)malloc(need);
    if (!sn->vm_buf ||
        ogs2_vm_save(eng->vm, sn->vm_buf, need, &sn->vm_len) != OGS2_OK) {
        snap_clear(sn);
        return;
    }
    snprintf(sn->bg_name, sizeof(sn->bg_name), "%s", eng->bg_name);
    sn->has_bg = eng->has_bg;
    snprintf(sn->chara_name, sizeof(sn->chara_name), "%s",
             eng->chara_name);
    sn->has_chara = eng->has_chara;
    sn->chara_visible = eng->chara_visible;
    snprintf(sn->overlay_name, sizeof(sn->overlay_name), "%s",
             eng->overlay_name);
    sn->has_overlay = eng->has_overlay;
    sn->overlay_alpha = eng->overlay_alpha;
    sn->window_visible = eng->window_visible;
    sn->backlog_count = eng->backlog_count;
    sn->backlog_next = eng->backlog_next;
    if (eng->box.text && eng->box.text_len) {
        sn->msg = (uint8_t *)malloc(eng->box.text_len);
        if (sn->msg) {
            memcpy(sn->msg, eng->box.text, eng->box.text_len);
            sn->msg_len = eng->box.text_len;
            sn->msg_visible = eng->box.visible;
        }
    }
    if (eng->box.name && eng->box.name_len) {
        sn->msg_name = (uint8_t *)malloc(eng->box.name_len);
        if (sn->msg_name) {
            memcpy(sn->msg_name, eng->box.name, eng->box.name_len);
            sn->msg_name_len = eng->box.name_len;
        }
    }
}
static int snap_restore_ex(ogs2_engine *eng, struct prev_choice_snap *sn,
                           int to_choice)
{
    if (!sn->vm_buf ||
        ogs2_vm_load(eng->vm, sn->vm_buf, sn->vm_len) != OGS2_OK)
        return 0;
    if (sn->has_bg && sn->bg_name[0])
        set_image(eng, &eng->bg, &eng->has_bg, eng->bg_name,
                  (const uint8_t *)sn->bg_name, strlen(sn->bg_name));
    else { eng->has_bg = 0; eng->bg_name[0] = 0; }
    if (sn->has_chara && sn->chara_name[0])
        set_image(eng, &eng->chara, &eng->has_chara, eng->chara_name,
                  (const uint8_t *)sn->chara_name,
                  strlen(sn->chara_name));
    else { eng->has_chara = 0; eng->chara_name[0] = 0; }
    eng->chara_visible = sn->chara_visible;
    if (sn->has_overlay && sn->overlay_name[0]) {
        set_image(eng, &eng->overlay, &eng->has_overlay,
                  eng->overlay_name,
                  (const uint8_t *)sn->overlay_name,
                  strlen(sn->overlay_name));
        if (eng->has_overlay)
            ogs2_image_add_edge_alpha(&eng->overlay);
    } else { eng->has_overlay = 0; eng->overlay_name[0] = 0; }
    eng->overlay_alpha = sn->overlay_alpha;
    if (eng->has_bg) surface_sync(eng, 0, &eng->bg);
    if (eng->has_chara) surface_sync(eng, 1, &eng->chara);
    if (eng->has_overlay) {
        surface_sync(eng, 3, &eng->overlay);
        eng->sprites[3].dst_x = eng->overlay_x;
        eng->sprites[3].dst_y = eng->overlay_y;
        eng->sprites[3].src_x = 0;
        eng->sprites[3].src_y = 0;
    }
    eng->window_visible = sn->window_visible;
    eng->backlog_count = sn->backlog_count;
    eng->backlog_next = sn->backlog_next;
    free(eng->msg_copy); eng->msg_copy = NULL; eng->msg_copy_len = 0;
    if (sn->msg && sn->msg_len) {
        eng->msg_copy = (uint8_t *)malloc(sn->msg_len);
        if (eng->msg_copy) {
            memcpy(eng->msg_copy, sn->msg, sn->msg_len);
            eng->msg_copy_len = sn->msg_len;
            ogs2_textbox_set(&eng->box, eng->msg_copy, sn->msg_len,
                             eng->settings.encoding);
            free(eng->name_copy); eng->name_copy = NULL;
            eng->name_copy_len = 0;
            if (sn->msg_name && sn->msg_name_len) {
                eng->name_copy = (uint8_t *)malloc(sn->msg_name_len);
                if (eng->name_copy) {
                    memcpy(eng->name_copy, sn->msg_name,
                           sn->msg_name_len);
                    eng->name_copy_len = sn->msg_name_len;
                    eng->box.name = eng->name_copy;
                    eng->box.name_len = sn->msg_name_len;
                }
            }
            eng->msg_opcode = 103;
            msg_recompute_total(eng);
            msg_page_setup(eng);
            eng->box.shown_chars = eng->box.total_chars;
            eng->box.visible = sn->msg_visible;
        }
    } else {
        ogs2_textbox_clear(&eng->box);
        eng->box.visible = 0;
    }
    eng->waiting_msg = to_choice ? 0 : 1;
    eng->waiting_choice = to_choice ? 1 : 0;
    eng->choice_hover = -1; eng->choice_cursor = 0;
    eng->choice_progress = 256; eng->choice_exiting = 0;
    eng->waiting_menu = 0; eng->menu_visible = 0;
    eng->waiting_book = 0; eng->book_retained = 0;
    eng->waiting_title = 0; eng->title_save_mode = 0;
    eng->confirm_kind = 0; eng->confirm_hover = -1;
    eng->backlog_active = 0; eng->window_hidden = 0;
    eng->sysg400_active = 0; eng->effect_type = -1;
    eng->pending_effect_type = -1;
    eng->waiting_pause = 0; eng->waiting_se = 0;
    eng->anim_active = 0; eng->anim_snap = 0; eng->movie_active = 0;
    /* 快照脚本可能异于当前：同步 prev/代次防 update 误判 TITLE
       重入全重置；切已读表、恢复 MSG 索引未知不标记。瞬时态
       （effect 终态/按钮/确认/暂存）一并清。 */
    sync_prev_script(eng);
    read_switch(eng);
    eng->msg_text_index = -1;
    {
        int keep_waiting_choice = eng->waiting_choice;
        int keep_waiting_msg = eng->waiting_msg;
        clear_load_transient(eng);
        eng->waiting_choice = keep_waiting_choice;
        eng->waiting_msg = keep_waiting_msg;
        eng->choice_hover = -1; eng->choice_cursor = 0;
        eng->choice_progress = 256; eng->choice_exiting = 0;
    }
    set_auto_mode(eng, 0); stop_skip_mode(eng);
    eng->done = 0;
    eng->frame_dirty = 1;
    return 1;
}

static int snap_restore(ogs2_engine *eng, struct prev_choice_snap *sn)
{
    return snap_restore_ex(eng, sn, 1);
}
/* backlog 回跳：恢复该条 MSG 时刻的 VM/图层，停在该句等待推进。
   快照 backlog_count/next 为该条加入前的值，恢复后截断其后条目。 */
static int backlog_rollback(ogs2_engine *eng, int bi)
{
    if (bi < 0 || bi >= 200 || !eng->backlog_snap[bi].vm_buf)
        return 0;
    if (!snap_restore_ex(eng, &eng->backlog_snap[bi], 0))
        return 0;
    eng->backlog_active = 0;
    eng->backlog_hover = -1;
    play_ui_se(eng, "SSE003");
    eng->frame_dirty = 1;
    return 1;
}
/* CG鉴赏（原版 OMAKE：TITLE 菜单通关 G2566 后出现，进 CGMODE1，
   内含 CG 页与 KAISOU 回想 H；SYSG400 是道具 ITEM 界面，不是鉴赏）。
   force_unlock=长按后门：临时全解锁 G2566+G3000..3164，不写存档，
   回 TITLE 恢复原值。 */
static void cg_cheat_restore(ogs2_engine *eng)
{
    int i;
    if (!eng->cg_cheat_active)
        return;
    ogs2_vm_set_var(eng->vm, 8, 2566, eng->cg_saved[0]);
    for (i = 0; i < 165; i++)
        ogs2_vm_set_var(eng->vm, 8, 3000 + i, eng->cg_saved[1 + i]);
    eng->cg_cheat_active = 0;
}
static int cg_jump(ogs2_engine *eng, const char *script, int force_unlock)
{
    int i;
    if (eng->done || !script_preload_ok(eng, script))
        return 0;
    if (force_unlock && !eng->cg_cheat_active) {
        ogs2_vm_get_var(eng->vm, 8, 2566, &eng->cg_saved[0]);
        for (i = 0; i < 165; i++)
            ogs2_vm_get_var(eng->vm, 8, 3000 + i, &eng->cg_saved[1 + i]);
        eng->cg_cheat_active = 1;
    }
    if (force_unlock) {
        ogs2_vm_set_var(eng->vm, 8, 2566, 1);
        for (i = 0; i < 165; i++)
            ogs2_vm_set_var(eng->vm, 8, 3000 + i, 1);
    }
    eng->backlog_active = 0;
    eng->sysg400_active = 0;
    eng->cg_replay = 0;
    engine_reset_run(eng, 1);
    if (ogs2_vm_start(eng->vm, script) != OGS2_OK) {
        cg_cheat_restore(eng);
        return 0;
    }
    sync_prev_script(eng);
    read_switch(eng);
    eng->frame_dirty = 1;
    return 1;
}
/* 回标题/重启：清全部瞬时状态与图层（保留 G 变量/settings/pak/脚本缓存）。
   title_flags bit0=回标题（cfg13/15=0）、bit1=确认路径（btn_enabled=0）；
   冷启动传 0，不误清 cfg 与 G50。 */
static void engine_reset_run(ogs2_engine *eng, int title_flags)
{
    int i;
    int prev_skip = eng->skip_mode;
    ogs2_audio_stop_all(eng->audio);
    eng->done = 0; eng->waiting_msg = eng->waiting_choice = 0;
    eng->waiting_menu = eng->menu_visible = eng->waiting_book = 0;
    eng->book_retained = 0; eng->book_fade_until = 0; eng->book_hover = -1;
    eng->waiting_title = eng->title_save_mode = 0;
    eng->confirm_kind = 0; eng->confirm_hover = -1;
    eng->title_save_stay_until = 0;
    eng->waiting_pause = eng->waiting_se = 0;
    eng->backlog_active = eng->window_hidden = eng->window_visible = 0;
    eng->top_visible = 0; eng->top_hover = -1;
    eng->top_press_item = -1; eng->top_press_ms = 0;
    eng->top_pending_cmd = 0; eng->top_key_mode = 0;
    /* 原版回 TITLE 清 backlog（FUN_00414760）；已读分表保留 */
    memset(eng->backlog, 0, sizeof(eng->backlog));
    eng->backlog_count = 0; eng->backlog_next = 0;
    for (i = 0; i < 200; i++)
        snap_clear(&eng->backlog_snap[i]);
    free(eng->data_struct); eng->data_struct = NULL;
    eng->backlog_page = 0; eng->backlog_hover = -1;
    eng->backlog_dedup_next = 0; eng->msg_text_index = -1;
    ogs2_textbox_clear(&eng->box); /* 台词 */
    eng->effect_type = -1; eng->pending_effect_type = -1;
    eng->pending_overlay_alpha = 0; eng->overlay_alpha = 255;
    eng->anim_active = eng->movie_active = eng->onkey_active = 0;
    eng->flicker_active = 0; eng->flicker_mode = 0;
    eng->effect_hold = 0; eng->anim_black_mask = 0; eng->anim_snap = 0;
    eng->bg_alpha = 255; eng->bg_black = 0;
    eng->wait_ms = 0; eng->wait_until_ms = -1;
    eng->chip_count = 0; eng->hover_chip = -1; eng->menu_cursor = 0;
    eng->thumb_count = 0;
    snap_clear(&eng->prev_choice); snap_clear(&eng->pending_choice);
    eng->menu_default_desc_len = 0; eng->pending_menu_hover0 = 0;
    eng->has_menu_atlas = 0; eng->menu_atlas_name[0] = 0;
    ogs2_image_free(&eng->menu_atlas);
    eng->has_bg = eng->has_chara = eng->has_overlay = eng->has_mask = 0;
    eng->bg_name[0] = eng->chara_name[0] = eng->overlay_name[0] = 0;
    eng->slot2_name[0] = eng->slot4_name[0] = 0;
    eng->mask_name[0] = 0;
    eng->sysg400_active = 0; eng->skip_mode = 0; eng->cg_replay = 0;
    set_auto_mode(eng, 0); /* cfg13/15 镜像随 auto 关清（原版
                              reset 调 FUN_00402920(0)）；冷启动
                              sys_config 未读入时不写保留区，
                              入口 TITLE 另由 title_flags 清 */
    eng->win_btn_state[2] = 0;
    eng->timer_base_ms = eng->elapsed_ms; /* TIMER 基准重置 */
    if (title_flags & 1)
        clear_cfg_13_15(eng);
    if (title_flags & 2)
        eng->btn_enabled = 0;
    eng->bgm_name[0] = eng->se_name[0] = eng->voice_name[0] = 0;
    memset(eng->audio_name, 0, sizeof(eng->audio_name));
    memset(eng->audio_loop, 0, sizeof(eng->audio_loop));
    memset(eng->deferred_bgm, 0, sizeof(eng->deferred_bgm));
    memset(eng->deferred_se, 0, sizeof(eng->deferred_se));
    memset(eng->audio_vol, 0, sizeof(eng->audio_vol));
    memset(eng->audio_pan, 0, sizeof(eng->audio_pan));
    memset(eng->audio_loop_point, 0, sizeof(eng->audio_loop_point));
    /* 图层坐标/脸图可见/MSG 子状态/等待子状态回新建默认值，
       二次进入不带旧坐标与旧 auto 计时。 */
    eng->chara_visible = 1;
    eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
    eng->overlay_x = eng->overlay_y = 0;
    free(eng->msg_copy); eng->msg_copy = NULL; eng->msg_copy_len = 0;
    free(eng->name_copy); eng->name_copy = NULL; eng->name_copy_len = 0;
    clear_load_transient(eng);
    eng->title_staged_valid = 0;
    eng->choice_exiting = 0; eng->choice_hover = -1;
    eng->msg_page_start = eng->msg_page_end = 0;
    eng->win_btn_cooldown_until = 0; eng->win_btn_hover = 0;
    eng->ctrl_skip = 0; eng->force_unread = 0; eng->title_confirm_slot = -1;
    eng->title_hover = -1; eng->title_staged_valid = 0;
    eng->ptr_valid = 0;
    for (i = 0; i < 8; i++) {
        eng->sprites[i].has = eng->sprites[i].visible = 0;
        ogs2_image_free(&eng->sprites[i].disp);
        eng->sprites[i].has_disp = 0;
        eng->sprites[i].alpha = 255; eng->sprites[i].blur = 0;
        eng->sprites[i].dst_x = eng->sprites[i].dst_y = 0;
        eng->sprites[i].src_x = eng->sprites[i].src_y = 0;
    }
    for (i = 0; i < 7; i++) eng->win_btn_state[i] = 0;
    eng->box.visible = 0;
    ogs2_fb_clear(&eng->fb, 0);
    ogs2_fb_clear(&eng->prev_fb, 0);
    ogs2_fb_clear(&eng->scene_fb, 0);
    clear_transient_ui(eng); /* drag/sysg/book/choice/menu_flags/exit/voice */
    ogs2_vm_set_var(eng->vm, 8, 500, 0);
    mirror_g50_off(eng, prev_skip); /* 条件清：冷启动 prev=0 不碰 */
    eng->frame_dirty = 1;
}
/* BGM 脚本 pan x10 入混音器（FUN_00423da0）：冷门极端 pan
   先饱和到混音器钳制域 +-10000，禁止 pan*10 有符号溢出。 */
static int bgm_pan_x10(int pan)
{
    int64_t v = (int64_t)pan * 10;
    return v < -10000 ? -10000 : v > 10000 ? 10000 : (int)v;
}
/* 按类别+名字找音频字节：CHS 包 > 同类包 > 散文件回调。 */
static void play_audio_chan(ogs2_engine *eng, ogs2_audio_kind kind, int chan,
                            const uint8_t *name, size_t name_len, int loop,
                            int vol_atten, int pan, int32_t loop_point)
{
    char buf[64];
    ogs2_pak_entry entry;
    ogs2_pak_kind pk = kind == OGS2_AUDIO_BGM ? OGS2_PAK_BGM
                       : kind == OGS2_AUDIO_SE ? OGS2_PAK_SE
                                               : OGS2_PAK_VOICE;
    /* 通道上限原版登记/播放双查（BGM 0/1、SE/VOICE 0..4，
       FUN_0040e260/e6a0/e910 与通道层）：越界不登记不播。
       BGM 登记 FUN_0040e260 本身无范围查、靠播放层
       FUN_0040e5f0 查 0/1，移植入口查为安全偏差。 */
    if (!name || chan < 0 || chan >= (kind == OGS2_AUDIO_BGM ? 2 : 5))
        return;
    /* 冷门长名同 load_image：原版槽名截 16 后按截断名播放
       （FUN_0040e7c0 读槽名），移植截 63。 */
    if (name_len >= sizeof(buf))
        name_len = sizeof(buf) - 1;
    memcpy(buf, name, name_len);
    buf[name_len] = '\0';
    if (kind == OGS2_AUDIO_BGM)
        snprintf(eng->bgm_name, sizeof(eng->bgm_name), "%s", buf);
    else if (kind == OGS2_AUDIO_SE)
        snprintf(eng->se_name, sizeof(eng->se_name), "%s", buf);
    else
        snprintf(eng->voice_name, sizeof(eng->voice_name), "%s", buf);
    {
        snprintf(eng->audio_name[kind][chan],
                 sizeof(eng->audio_name[kind][chan]), "%s", buf);
        eng->audio_loop[kind][chan] = loop != 0;
        eng->audio_vol[kind][chan] = vol_atten;
        eng->audio_pan[kind][chan] = pan; /* 脚本单位（BGM 未乘 10） */
        eng->audio_loop_point[kind][chan] = loop_point;
    }
    if (buf[0] == '\0') {
        /* 冷门空名 PLAY：原版照登记空槽（loop/vol/pan/lp 入槽，
           FUN_0040e6a0/e910/e260），播放层查名空直接 return
           （FUN_0040e5f0/e7c0/e9f0），不停旧声、不延迟补播。
           旧实现入口拒绝，旧登记残留存档。 */
        if (kind == OGS2_AUDIO_BGM)
            eng->deferred_bgm[chan][0] = '\0';
        else if (kind == OGS2_AUDIO_SE)
            eng->deferred_se[chan][0] = '\0';
        return;
    }
    /* 原版 PLAY 先判启用开关（24/25/26），关则只登记槽不播、
       也不停该通道旧声（FUN_00423dc0/424050/424250） */
    if ((kind == OGS2_AUDIO_BGM && !eng->settings.bgm_enabled) ||
        (kind == OGS2_AUDIO_SE && !eng->settings.se_enabled) ||
        (kind == OGS2_AUDIO_VOICE && !eng->settings.voice_enabled))
        return;
    /* skip 高速(0x10)：BGM/SE 只登记延迟补播；语音只登记不播
       且不补播（FUN_00408130 置 +0x154，补播 FUN_004028c0
       只处理 BGM/SE）。旧实现语音在高速 skip 误播。 */
    if (eng->skip_mode == 2) {
        if (kind == OGS2_AUDIO_BGM) {
            snprintf(eng->deferred_bgm[chan], 64, "%s", buf);
            eng->deferred_bgm_chan = chan; /* 只补播最后通道 */
        } else if (kind == OGS2_AUDIO_SE) {
            snprintf(eng->deferred_se[chan], 64, "%s", buf);
            eng->deferred_se_loop[chan] = loop;
        }
        return;
    }
    if (eng->skip_mode == 1 &&
        kind == OGS2_AUDIO_SE && !loop)
        return; /* 0x1111 一次性 SE 不播 */
    {   /* 可听声像：BGM 脚本 pan x10（FUN_00423da0），SE/VOICE
           直传。旧 pak 路径漏乘 10、散文件路径乘了，两路不一致。
           loopPoint 仅流通道（BGM/SE0-1）生效，静态通道
           （SE>=2/VOICE）原版不设（FUN_00424050/424250），
           槽登记仍保留脚本值供存档回写。 */
        int audible_pan = kind == OGS2_AUDIO_BGM ? bgm_pan_x10(pan) : pan;
        int32_t audible_lp =
            (kind == OGS2_AUDIO_BGM ||
             (kind == OGS2_AUDIO_SE && chan < 2)) ? loop_point : 0;
        if (find_entry(eng, pk, buf, &entry) == OGS2_OK) {
            ogs2_audio_play_chan(eng->audio, kind, chan, entry.data,
                                 entry.size, loop, vol_atten,
                                 audible_pan, audible_lp);
            return;
        }
        if (eng->file_cb) {
            const uint8_t *data = NULL;
            size_t size = 0;
            if (eng->file_cb(eng->file_user, pk, buf, &data, &size) &&
                data && size > 0) {
                ogs2_audio_play_chan(eng->audio, kind, chan, data, size,
                                     loop, vol_atten, audible_pan,
                                     audible_lp);
                return;
            }
        }
    }
    eng->image_fail_count++;
    snprintf(eng->image_fail_name, sizeof(eng->image_fail_name), "%s", buf);
}

static void play_audio(ogs2_engine *eng, ogs2_audio_kind kind,
                       const uint8_t *name, size_t name_len, int loop)
{
    play_audio_chan(eng, kind, 0, name, name_len, loop, 0, 0, 0);
}

/* UI 音：独立通道 5，绕 skip 抑制（关 skip 的 SSE002 必响）；
   但受 cfg25 SE 开关控制（原版 FUN_00424050 入口查 0x19）。 */
static void play_ui_kind(ogs2_engine *eng, ogs2_audio_kind kind,
                         const char *name);
static void play_ui_se(ogs2_engine *eng, const char *name)
{
    play_ui_kind(eng, OGS2_AUDIO_SE, name);
}
/* UI 音按类别判开关/音量：普通 SSE 走 SE（cfg25，FUN_00424050
   通道 8）；滑杆预览 BGM SSE004 判 cfg24+BGM 音量、语音
   SYSTEM002 判 cfg26+语音音量、SE SSE004 判 cfg25
   （FUN_00417c30）。旧实现预览全走 SE 开关/音量。 */
static void play_ui_kind(ogs2_engine *eng, ogs2_audio_kind kind,
                         const char *name)
{
    ogs2_pak_entry entry;
    if ((kind == OGS2_AUDIO_BGM && !eng->settings.bgm_enabled) ||
        (kind == OGS2_AUDIO_SE && !eng->settings.se_enabled) ||
        (kind == OGS2_AUDIO_VOICE && !eng->settings.voice_enabled))
        return;
    if (find_entry(eng, OGS2_PAK_SE, name, &entry) == OGS2_OK) {
        ogs2_audio_play_preview(eng->audio, kind, entry.data, entry.size);
        return;
    }
    if (eng->file_cb) {
        const uint8_t *data = NULL;
        size_t size = 0;
        if (eng->file_cb(eng->file_user, OGS2_PAK_SE, name,
                         &data, &size) && data && size > 0)
            ogs2_audio_play_preview(eng->audio, kind, data, size);
    }
}

static void replay_deferred(ogs2_engine *eng)
{
    int i;
    for (i = 0; i < 2; i++)
        if (i != eng->deferred_bgm_chan)
            eng->deferred_bgm[i][0] = '\0'; /* 只补播最后通道 */
    for (i = 0; i < 2; i++)
        if (eng->deferred_bgm[i][0]) {
            char name[64];
            snprintf(name, sizeof(name), "%s", eng->deferred_bgm[i]);
            eng->deferred_bgm[i][0] = '\0';
            /* 原版补播走槽登记值（FUN_0040e5f0），不重置 vol/pan/lp */
            play_audio_chan(eng, OGS2_AUDIO_BGM, i,
                            (const uint8_t *)name, strlen(name),
                            eng->audio_loop[OGS2_AUDIO_BGM][i],
                            eng->audio_vol[OGS2_AUDIO_BGM][i],
                            eng->audio_pan[OGS2_AUDIO_BGM][i],
                            eng->audio_loop_point[OGS2_AUDIO_BGM][i]);
        }
    for (i = 0; i < 5; i++)
        if (eng->deferred_se[i][0] && !eng->deferred_se_loop[i])
            eng->deferred_se[i][0] = '\0'; /* 一次性不补播，清登记 */
    for (i = 0; i < 5; i++)
        if (eng->deferred_se[i][0] && eng->deferred_se_loop[i]) {
            char name[64];
            snprintf(name, sizeof(name), "%s", eng->deferred_se[i]);
            eng->deferred_se[i][0] = '\0';
            play_audio_chan(eng, OGS2_AUDIO_SE, i,
                            (const uint8_t *)name, strlen(name), 1,
                            eng->audio_vol[OGS2_AUDIO_SE][i],
                            eng->audio_pan[OGS2_AUDIO_SE][i],
                            eng->audio_loop_point[OGS2_AUDIO_SE][i]);
        }
}

/* EFFECT 量程/步长表（原版 FUN_00420690，40fps）：cur/end/step。
   base=速度表 DAT_00460704[idx]，.rdata 实读 [1,2,4,8]
   （idx0..3，FUN_004205d0 钳 0..3、负数取 idx0）；脚本 opt3
   仅 ==2/3 时改 idx（FUN_00420690 param3），其余 idx=1
   base=2，内部 84/87 段 idx2 base=4、确认框 83 idx3 base=8。
   固定步长 type 不缩放，22/23 改 end 50/40/34。返回 0=即时/
   未知（原版 return 0/4 不启动动画）。 */
static int effect_range_for(int type, int opt3, int *cur, int *end,
                            int *step)
{
    int base = 2 * (opt3 == 2 ? 2 : opt3 == 3 ? 4 : 1);
    *cur = 0; *end = 256; *step = 2 * base;
    switch (type) {
    case 10: case 14:            /* 黑/白 -> 新画面，慢 */
        *cur = 256; *end = 0; *step = -2 * base; return 1;
    case 12: case 16:            /* 黑/白 -> 新画面，快 */
        *cur = 256; *end = 0; *step = -4 * base; return 1;
    case 11: case 15:            /* 旧显示 -> 黑/白，慢 */
        *step = 2 * base; return 1;
    case 13: case 17:            /* 旧显示 -> 黑/白，快 */
        *step = 4 * base; return 1;
    case 18: case 20: case 26: case 49: case 51: case 53: case 55:
        *step = 4 * base; return 1;   /* 快档交叉（18/20 快于 19/21） */
    case 19: case 21: case 24: case 48: case 50: case 52: case 54:
        *step = 2 * base; return 1;   /* 慢档交叉（48-55 偶慢奇快，
                                         与 18/19 组方向相反，伪C
                                         case 0x30-0x37 逐个核对） */
    case 25: case 27:            /* 反向交叉 256->0 */
        *cur = 256; *end = 0;
        *step = (type == 25 ? -2 : -4) * base; return 1;
    case 22: case 23:            /* 0->50/40/34 步长1（opt3 定 end） */
        *end = opt3 == 3 ? 34 : opt3 == 2 ? 40 : 50; *step = 1;
        return 1;
    case 28:                     /* 128->0 步长-2，64帧 */
        *cur = 128; *end = 0; *step = -2; return 1;
    case 29:                     /* 0->128 步长2，64帧 */
        *end = 128; *step = 2; return 1;
    case 30: case 32:            /* 128->0 步长-4，32帧 */
        *cur = 128; *end = 0; *step = -4; return 1;
    case 31:                     /* 0->128 步长4，32帧 */
        *end = 128; *step = 4; return 1;
    case 33: case 35: case 37:   /* 64->0 步长-2，32帧（35/37 先快照） */
        *cur = 64; *end = 0; *step = -2; return 1;
    case 34: case 36:            /* 0->64 步长2，32帧（36 先快照） */
        *end = 64; *step = 2; return 1;
    case 38: case 40: case 42:   /* 模糊 256->0 步长-2，128帧 */
        *cur = 256; *end = 0; *step = -2; return 1;
    case 39: case 41:            /* 模糊 0->256 步长2，128帧 */
        *step = 2; return 1;
    case 43: case 69:            /* 0->256 步长4，64帧（先快照；
                                    伪C case 0x2b/0x45。注意 0x44/0x45
                                    是十进制 68/69，44/45 无 case 走
                                    default return 4，旧移植误读十六进制
                                    给 44/45 补了量程，冷门审计纠正） */
        *step = 4; return 1;
    case 60: case 62: case 64: case 66:
        *cur = 256; *end = 0; *step = -2 * base; return 1;
    case 61: case 63: case 65: case 67:
        *step = 2 * base; return 1;
    case 68:                     /* 256->0 步长-4，64帧 */
        *cur = 256; *end = 0; *step = -4; return 1;
    case 82: case 83:            /* 压暗 0->160 步长4*base（默认8，20帧） */
        *end = 160; *step = 4 * base; return 1;
    case 84:                     /* 压暗 0->128 步长4*base（默认8，16帧） */
        *end = 128; *step = 4 * base; return 1;
    case 85: case 86:            /* 解除压暗 160->0 步长-4*base */
        *cur = 160; *end = 0; *step = -4 * base; return 1;
    case 87:                     /* 解除压暗 128->0 步长-4*base（默认-8，
                                    16帧；旧 -16 读错，伪C case 0x57
                                    step=base*-4） */
        *cur = 128; *end = 0; *step = -4 * base; return 1;
    case 88:                     /* 旧显示 -> 黑，慢 */
        *cur = 256; *end = 0; *step = -2 * base; return 1;
    case 89:                     /* 旧显示 -> 黑，快 */
        *cur = 256; *end = 0; *step = -4 * base; return 1;
    case 90:                     /* 90->0 步长-1，90帧 */
        *cur = 90; *end = 0; *step = -1; return 1;
    case 91:                     /* 0->90 步长1，90帧 */
        *end = 90; *step = 1; return 1;
    /* 92/93 启动有量程（92 掩膜 0->256 步长2、93 360->0 步长-9），
       但 update 函数表 PTR_LAB_00460738[92/93]=0x421690 空 finish：
       首帧 update 即清 active 不绘制，显示面不变。移植按即时
       preserve 处理（bypass 时 LAB_00421375 通用贴新画面）。 */
    case 100: case 101: case 102: /* 震动振幅32：update handler
        0x421ba0 每帧 cur--（启动函数不设 step），共32帧 */
        *cur = 32; *end = 0; *step = -1; return 1;
    case 103: case 104: case 105: /* 震动振幅64，同 handler cur--，64帧 */
        *cur = 64; *end = 0; *step = -1; return 1;
    case 106:                    /* 震动振幅128：handler 0x423040
                                     每帧 cur--，128帧（波纹近似） */
        *cur = 128; *end = 0; *step = -1; return 1;
    default:
        return 0; /* 0-9/44-47/56-59/70-81/92-99/未知：即时
                       （原版 default return 4 报错，移植安全即时） */
    }
}

static int effect_is_shake(int type)
{
    return type >= 100 && type <= 106;
}

/* 累积型：handler 每帧在保留的显示面上再贴一层、不恢复快照
   （32 模糊 alpha、37 马赛克 alpha、42 径向 alpha、43 缩放
   alpha32、68/69 缩放加算，update handler 汇编确证）。移植以
   target_fb 作工作缓冲逐 cur 应用，渲染重合成不重复贴。 */
static int effect_is_cumulative(int type)
{
    return type == 32 || type == 37 || type == 42 || type == 43 ||
           type == 68 || type == 69;
}

/* 终态显示面 != 新场景、原版保留至下次重绘的类型：23/91 黑、
   24-27 加算终态、29 模糊128、34 马赛克64、39 径向、累积型、
   60-69。终帧转 hold6 保留（effect_finish_partial_preserve）。 */
static int effect_retains_final(int type)
{
    return type == 23 || (type >= 24 && type <= 27) || type == 29 ||
           type == 34 || type == 39 || type == 91 ||
           (type >= 60 && type <= 69) || effect_is_cumulative(type);
}

/* 终态保留：11/13/88/89 停黑、15/17 停白、82/83 停压暗160、
   84 停压暗128、20/21/92 掩膜终态；其余终态为新画面全亮不保留。
   BG/新 EFFECT 时清除。hold 只作用于 effect_rect（原版填色/贴图
   均限 FUN_00420610 的 dst 矩形 this+0x58）。 */
static int effect_hold_for(int type)
{
    if (type == 11 || type == 13 || type == 88 || type == 89) return 1;
    if (type == 15 || type == 17) return 2;
    if (type == 82 || type == 83) return 3;
    if (type == 84) return 4;
    if (type == 20 || type == 21) return 5;
    return 0;
}

/* 非 bypass 即时 preserve：2/3 不贴、92/93 空 handler 不绘制、
   未知 type default return 4 不绘制，显示面原样保留（hold6）。
   bypass 时 92/93/未知(<100) 走 LAB 通用贴新画面，不在此列。 */
static int effect_instant_preserves(int type)
{
    if (type == 2 || type == 3 || type == 92 || type == 93)
        return 1;
    if (type >= 0 && type <= 7)
        return 0;
    return type < 100 &&
           !(type >= 10 && type <= 43) &&
           !(type >= 48 && type <= 55) &&
           !(type >= 60 && type <= 69) &&
           !(type >= 82 && type <= 91);
}

/* bypass 保留旧显示面（FUN_00420690 LAB_00421375）：88/89 与
   >=100 不贴新画面、不填色直接 return，显示面原样保留。其余
   type 在 dst 矩形内落终态（11/13 填黑、15/17 填白、82/83
   alpha160 贴、84 alpha128 贴、掩膜类不透明贴无暗角）。 */
static int effect_bypass_preserves(int type)
{
    return type == 88 || type == 89 || type >= 100;
}

static int effect_rect_partial(const ogs2_engine *eng,
                               int *x0, int *y0, int *x1, int *y1);

/* 快照旧显示面场景层：原版转场前 FUN_00411b90 以窗口备份面
   (FUN_00411590 保存) 恢复窗口区，再把显示面 DAT+0x1bc 拷到
   快照面 DAT+0x2c4，旧窗口/脸图/文本不参与混合；flag=1 时
   窗口在转场帧上重绘 (FUN_00411350)。移植以 scene_fb（上一
   呈现帧窗口层之前捕获）为快照源；BG 只换可见层未呈现时
   scene_fb 仍是旧场景。keep_prev=1 时 prev_fb 已是保留场景
   (hold6)，不覆盖。 */
static void effect_snapshot_display(ogs2_engine *eng, int keep_prev)
{
    if (keep_prev)
        return;
    if (eng->effect_snapshot_fb) {
        eng->effect_snapshot_fb = 0;
        memcpy(eng->prev_fb.px, eng->fb.px,
               (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
        return;
    }
    if (eng->frame_gen == 0)
        ogs2_fb_clear(&eng->prev_fb, 0); /* 尚无显示帧：原版显示面为空 */
    else
        memcpy(eng->prev_fb.px, eng->scene_fb.px,
               (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
}

/* 部分矩形转场终态转保留面 (hold6)：原版 dst 矩形外显示面从未
   被贴，终态后仍是转场前像素（如 BG_FADE 84 压暗后第二段只转
   slot3 矩形，矩形外压暗保留），直至 BG/新 EFFECT/ANIM 重绘。
   active=1（自然播完/点按跳终帧）：effect_type/progress=end
   尚在，先以终帧进度合成（矩形内终态混合、矩形外 prev_fb），
   再清 type 转保留；active=0（bypass）：effect_hold 已落终态
   合成。pending 第二段未起时不转（第二段快照取本段终帧
   scene_fb），只清 type 落 hold。 */
static void effect_finish_partial_preserve(ogs2_engine *eng, int type,
                                           int active)
{
    int x0, y0, x1, y1;
    if (effect_is_shake(type) ||
        !effect_rect_partial(eng, &x0, &y0, &x1, &y1) ||
        eng->pending_effect_type >= 0) {
        /* 终帧先合成再清 type：scene_fb 落终态场景，后续同
           update 内 BG+EFFECT/第二段快照取终帧而非上一呈现帧
           （原版显示面即终帧，FUN_00421600 绘制后才解阻塞）。
           bypass(active=0) hold 已落终态，同样合成落 scene。 */
        eng->frame_dirty = 1;
        (void)ogs2_engine_frame(eng);
        if (active) {
            eng->effect_type = -1;
            eng->effect_hold = effect_hold_for(type);
            /* 60-69/BG_FADE mode!=0 终态即显示面本身（原版转场后
               显示面保留至下次重绘），转 hold6 以终帧场景为保留面；
               停黑/停白/压暗/掩膜终态仍按 hold 语义合成。 */
            if ((eng->effect_retain_final || eng->effect_target_valid) &&
                eng->effect_hold == 0 && eng->pending_effect_type < 0) {
                memcpy(eng->prev_fb.px, eng->scene_fb.px,
                       (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                           sizeof(uint16_t));
                eng->effect_hold = 6;
            }
            eng->effect_retain_final = 0;
            eng->effect_target_valid = 0;
        }
        eng->frame_dirty = 1;
        return;
    }
    /* bypass hold0（type0/掩膜）终帧合成无矩形外恢复，终态场景
       手工合成：矩形内取终帧 scene_fb，矩形外取转场前 prev_fb */
    memcpy(eng->scratch_fb.px, eng->prev_fb.px,
           (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
    eng->frame_dirty = 1;
    (void)ogs2_engine_frame(eng);
    memcpy(eng->prev_fb.px, eng->scene_fb.px,
           (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
    memcpy(eng->prev_fb.px, eng->scratch_fb.px,
           (size_t)y0 * OGS2_LOGICAL_W * sizeof(uint16_t));
    {
        int y;
        for (y = y0; y < y1; y++) {
            memcpy(eng->prev_fb.px + y * OGS2_LOGICAL_W,
                   eng->scratch_fb.px + y * OGS2_LOGICAL_W,
                   (size_t)x0 * sizeof(uint16_t));
            memcpy(eng->prev_fb.px + y * OGS2_LOGICAL_W + x1,
                   eng->scratch_fb.px + y * OGS2_LOGICAL_W + x1,
                   (size_t)(OGS2_LOGICAL_W - x1) * sizeof(uint16_t));
        }
    }
    memcpy(eng->prev_fb.px + y1 * OGS2_LOGICAL_W,
           eng->scratch_fb.px + y1 * OGS2_LOGICAL_W,
           (size_t)(OGS2_LOGICAL_H - y1) * OGS2_LOGICAL_W *
               sizeof(uint16_t));
    eng->effect_type = -1;
    eng->effect_hold = 6;
    eng->frame_dirty = 1;
}

static void start_effect_rect(ogs2_engine *eng, int type, int flag,
                              int opt2, int opt3,
                              int rx, int ry, int rw, int rh);

/* 累积器饱和加：dt 是 uint32_t，先转 int64 求和再钳到债务
   cap，禁止 (int)dt 转换/有符号加法先溢出（事后 cap 救不回）。
   accum 不变量非负，负值钳 0。anim/effect/flicker/sysg 共用。 */
static int accum_add_cap(int accum, uint32_t dt_ms, int cap)
{
    int64_t v = (int64_t)accum + (int64_t)dt_ms;
    if (v > cap)
        return cap;
    if (v < 0)
        return 0;
    return (int)v;
}

/* FUN_0040a840 预合成：temp=场景面 slot3 矩形，slot3 以逐像素
   alpha(mode 0x4000000) 合到 temp，结果写回 slot3 surface。
   移植在 BG_FADE 两段式第二段前以 scene_fb（84 压暗终帧场景）
   为底把 overlay 合成不透明图并同步 slot3 surface；第二段
   转场目标即预合成图，半透明像素底是压暗场景而非全亮 BG。
   非空槽单段目标本就是 BG+sprite+overlay，不走此路。 */
static void overlay_precomposite(ogs2_engine *eng)
{
    int x, y;
    if (!eng->has_overlay || !eng->overlay.px)
        return;
    for (y = 0; y < eng->overlay.height; y++) {
        for (x = 0; x < eng->overlay.width; x++) {
            size_t i = (size_t)y * (size_t)eng->overlay.width + x;
            int a = eng->overlay.alpha ? eng->overlay.alpha[i] : 255;
            /* 脚本坐标可为 INT_MAX/INT_MIN：int64 相加再判范围，
               禁止 int 加法先溢出 UB 后检查救不回 */
            int64_t bx = (int64_t)eng->overlay_x + x;
            int64_t by = (int64_t)eng->overlay_y + y;
            uint16_t base = 0, src = eng->overlay.px[i];
            int r, g, b;
            if (a >= 255)
                continue;
            if (bx >= 0 && bx < OGS2_LOGICAL_W &&
                by >= 0 && by < OGS2_LOGICAL_H)
                base = eng->scene_fb.px[(int)by * OGS2_LOGICAL_W +
                                        (int)bx];
            r = (((src >> 11) & 31) * a +
                 ((base >> 11) & 31) * (255 - a)) / 255;
            g = (((src >> 5) & 63) * a +
                 ((base >> 5) & 63) * (255 - a)) / 255;
            b = ((src & 31) * a + (base & 31) * (255 - a)) / 255;
            eng->overlay.px[i] =
                (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    if (eng->overlay.alpha)
        memset(eng->overlay.alpha, 255,
               (size_t)eng->overlay.width * eng->overlay.height);
    surface_sync(eng, 3, &eng->overlay);
}

/* 两段式第二段启动：调用方须已把第一段终帧合成（scene_fb=
   第一段终态场景）。统一 pending 字段消费+预合成，避免
   update/tap/bypass 三处各写一份漂移。 */
static void start_pending_effect(ogs2_engine *eng)
{
    int pt = eng->pending_effect_type;
    int pf = eng->pending_effect_flag;
    int po = eng->pending_effect_opt3;
    int prx = eng->pending_rect_x, pry = eng->pending_rect_y;
    int prw = eng->pending_rect_w, prh = eng->pending_rect_h;
    int precomp = eng->pending_precomposite;
    eng->pending_effect_type = -1;
    eng->pending_effect_opt3 = -1;
    eng->pending_precomposite = 0;
    if (eng->pending_overlay_alpha)
        eng->overlay_alpha = eng->pending_overlay_alpha;
    eng->pending_overlay_alpha = 0;
    if (precomp)
        overlay_precomposite(eng);
    start_effect_rect(eng, pt, pf, 0, po, prx, pry, prw, prh);
}

/* 开始转场：快照旧显示面（prev_fb=fb 现有像素，不先合成新画面；
   原版各 snapshot case 把显示面 DAT+0x1bc 拷到 DAT+0x2c4）。
   已有特效进行中再起返回 2 不启动（FUN_00420690 首行）。
   flag=1 转场后恢复窗口，其余隐藏窗口并清文字（FUN_004075e0）。
   rect 为 dst 矩形（FUN_00420610）：EFFECT/84/87 段全帧
   （w/h<=0），BG_FADE/EFFECT2 脚本段只转 slot3 矩形
   （FUN_00409bb0 7122 / FUN_0040a210 7266 传 +0x40c）。 */
static void start_effect_rect(ogs2_engine *eng, int type, int flag,
                              int opt2, int opt3,
                              int rx, int ry, int rw, int rh)
{
    int cur, end, step;
    int was_hold6;
    if (eng->effect_type >= 0)
        return; /* 原版 return 2：不启动、不改窗口/终态 */
    was_hold6 = eng->effect_hold == 6;
    eng->effect_flag = flag;
    eng->effect_opt2 = opt2;
    eng->effect_hold = 0;
    eng->effect_rect_x = rx; eng->effect_rect_y = ry;
    eng->effect_rect_w = rw; eng->effect_rect_h = rh;
    if (!effect_enabled(eng) || eng->skip_mode || eng->ctrl_skip ||
        !effect_range_for(type, opt3, &cur, &end, &step)) {
        /* 即时 type2-7（FUN_00420690 case0-7）：非 bypass 时
           2/3 no-op 不贴新画面、4/5 只贴 slot0 BG 面（4 不透明/
           5 逐像素 alpha，dst 全帧，hold7 只合成 BG 不画
           sprite/overlay）；bypass（skip/特效关）时 2-6 统一
           贴新画面（LAB_00421375 通用分支），与即时语义不同。
           6 贴场景面与保留式合成等价，7 贴 slot8 面未模拟。 */
        int instant_preserve = effect_enabled(eng) && !eng->skip_mode &&
                               !eng->ctrl_skip &&
                               effect_instant_preserves(type);
        eng->effect_retain_final = 0;
        if (eng->effect_target_valid &&
            eng->pending_effect_type < 0 && !instant_preserve &&
            !effect_bypass_preserves(type) &&
            !(effect_enabled(eng) && !eng->skip_mode &&
              !eng->ctrl_skip && (type == 4 || type == 5))) {
            /* BG_FADE mode!=0 bypass/即时贴新：终态即 slot2 预合成
               目标面，保留显示（原版 LAB 贴目标面到显示面） */
            memcpy(eng->prev_fb.px, eng->target_fb.px,
                   (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                       sizeof(uint16_t));
            eng->effect_type = -1;
            eng->effect_hold = 6;
            eng->effect_target_valid = 0;
            if (flag == 1)
                eng->window_visible = 1;
            else if (flag >= 0) {
                eng->window_visible = 0;
                ogs2_textbox_clear(&eng->box);
            }
            eng->frame_dirty = 1;
            (void)ogs2_engine_frame(eng);
            return;
        }
        if (instant_preserve || effect_bypass_preserves(type))
            eng->effect_target_valid = 0;
        /* 字节5关/skip/Ctrl/即时 type：入口瞬时 bypass，落终态 */
        eng->effect_type = -1;
        if (eng->pending_effect_type >= 0) {
            /* [effect] 两段式 bypass: 原版第一段 bypass 后仍做第二段
               (BG_FADE 7052->7123, EFFECT2 7268->7276), 同步落第二段终态 */
            /* 先把第一段 bypass 终态合成一帧（如 BG_FADE 84 压暗），
               第二段快照取其场景层 scene_fb，矩形外保留压暗 */
            if (effect_bypass_preserves(type) || instant_preserve) {
                effect_snapshot_display(eng, was_hold6);
                eng->effect_hold = 6;
            } else {
                effect_snapshot_display(eng, was_hold6);
                eng->effect_hold =
                    (type == 20 || type == 21)
                        ? 0 : effect_hold_for(type);
            }
            eng->frame_dirty = 1;
            (void)ogs2_engine_frame(eng);
            start_pending_effect(eng);
            return;
        }
        /* bypass 终态的矩形外/掩膜混合都以旧场景 prev_fb 为源，
           先快照（hold6 保留面已是旧场景则不覆盖） */
        effect_snapshot_display(eng, was_hold6);
        if (effect_bypass_preserves(type) || instant_preserve) {
            /* [effect] bypass 88/89/>=100 与即时2/3: 不贴新画面,
               快照旧显示面保留合成 (hold6), 直至 BG/新
               EFFECT/ANIM 清除。 */
            eng->effect_hold = 6;
        } else {
            /* bypass 掩膜类直接不透明贴新画面，无暗角终态；
               自然播完/点按跳终帧才保留。 */
            eng->effect_hold = (type == 20 || type == 21)
                                   ? 0
                                   : effect_hold_for(type);
        }
        if (flag == 1)
            eng->window_visible = 1; /* 即时 type flag=1 恢复窗口 */
        else if (flag >= 0) {
            eng->window_visible = 0;
            ogs2_textbox_clear(&eng->box);
        }
        if (!effect_bypass_preserves(type) && !instant_preserve) {
            if (effect_enabled(eng) && !eng->skip_mode &&
                !eng->ctrl_skip && (type == 4 || type == 5)) {
                eng->effect_hold = 7; /* 只贴 BG 面 */
                /* 同步合成一帧落 scene_fb：同 update 紧接
                   BG+EFFECT 时快照须取即时终态（纯 BG），
                   不得带出转场前 sprite/overlay 旧场景 */
                eng->frame_dirty = 1;
                (void)ogs2_engine_frame(eng);
            } else
                effect_finish_partial_preserve(eng, type, 0);
        }
        eng->frame_dirty = 1;
        return;
    }
    /* 冷启动尚无显示帧：原版显示面为空，快照取黑
       (effect_snapshot_display 内 frame_gen==0 清黑)，不得先
       合成新目标画面作旧面——那样首个 crossfade 变新到新。 */
    effect_snapshot_display(eng, was_hold6);
    eng->anim_snap = 0; /* prev_fb 改作转场快照 */
    eng->effect_type = type;
    eng->effect_retain_final = effect_retains_final(type);
    eng->effect_work_valid = 0;
    eng->effect_work_jump = 0;
    if (effect_is_cumulative(type) && !eng->effect_target_valid) {
        /* 工作缓冲起点=转场前显示面（快照 prev_fb） */
        memcpy(eng->target_fb.px, eng->prev_fb.px,
               (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                   sizeof(uint16_t));
        eng->effect_work_cur = cur;
        eng->effect_work_valid = 1;
    }
    /* 首帧即推进一帧 (与 ANIM anim_start 同): 原版 update handler
       先 cur+=step 再绘制, cur 初值不单独停一帧; 旧实现首帧停在
       初值且再等满 25ms, 全程多一帧。 */
    eng->effect_progress = cur + step;
    eng->effect_end = end;
    eng->effect_step = step;
    eng->effect_accum_ms = 0;
    if (flag != 1 && flag >= 0) {
        eng->window_visible = 0;
        ogs2_textbox_clear(&eng->box);
    }
    eng->frame_dirty = 1;
}

static void start_effect_opt(ogs2_engine *eng, int type, int flag,
                             int opt2, int opt3)
{
    start_effect_rect(eng, type, flag, opt2, opt3, 0, 0, 0, 0);
}

static void start_effect(ogs2_engine *eng, int type, int flag)
{
    start_effect_opt(eng, type, flag, 0, -1);
}

/* 系统画面进出转场（原版 effect18 交叉淡化）：TITLE_A/B/鉴赏
   idx2 步长16 约400ms，确认框否回游戏 idx3 步长32 约200ms。
   此前移植整屏硬切，是按钮点击后太直愣的主因。 */
static void system_transition(ogs2_engine *eng, int opt3)
{
    start_effect_opt(eng, 18, -1, 0, opt3);
}
static void close_title_transition(ogs2_engine *eng)
{
    eng->waiting_title = 0;
    eng->title_save_mode = 0;
    eng->title_hover = -1;
    eng->slider_drag = -1;
    eng->frame_dirty = 1;
    system_transition(eng, 2);
}

/* 脚本 EFFECT 类 flag 冷门归一化：原版只有 flag==1 恢复窗口
   （+0x38=(flag==1)，FUN_004075e0/00409bb0/0040a210），其余
   含负数/>=2 一律隐藏窗口+清文本（FUN_004120c0(1)），与
   flag==0 仅差窗口备份一步（保留式合成无备份面，等价）。
   旧实现 flag<0 当内部哨兵不改窗口，脚本 flag=-1 误保留。
   force_type0：EFFECT/MENU_RUN handler type==0 或 skip 位
   0x1111 时强制 flag=0（FUN_004075e0）；Ctrl 为移植 skip
   适配同理。force_disabled：BG_FADE mode0 脚本段 skip 或
   特效关（FUN_00416910(5)==0）强制 flag=0（FUN_00409bb0）。
   EFFECT2/BG_FADE mode!=0 无此强制（mode!=0 的 +0x38 为
   陈旧值，移植以 flag==1 近似，见台账）。 */
static int effect_flag_script(ogs2_engine *eng, int type, int flag,
                              int force_type0, int force_disabled)
{
    if (flag != 1)
        return 0;
    if (force_type0 && (type == 0 || eng->skip_mode || eng->ctrl_skip))
        return 0;
    if (force_disabled &&
        (eng->skip_mode || eng->ctrl_skip || !effect_enabled(eng)))
        return 0;
    return 1;
}

/* 脚本省略参数（arg_present 位为 0）取原版默认值，不读 args 里的 0。
   CHARA visible 全脚本恒省略=默认显示，旧代码读成 0 使立绘全消失。 */
static int32_t arg_or(const ogs2_vm_event *ev, int idx, int32_t def)
{
    return (idx >= 0 && idx < 32 && (ev->arg_present & (1u << idx)))
               ? ev->args[idx] : def;
}

/* 原版省略截断：首个省略后其后参数全取默认。 */
static int32_t arg_seq(const ogs2_vm_event *ev, int idx, int32_t def)
{
    int i;
    for (i = 0; i <= idx; i++)
        if (i >= 32 || !(ev->arg_present & (1u << i)))
            return def;
    return ev->args[idx];
}

static int clamp255(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* ANIM type1 闪烁 alpha 表（原版 DAT_0045f2a0，FUN_00402fd0）：
   slot7 加色贴图，表索引每 4 帧进 1、6 项循环。 */
static const int flicker_table[6] = {8, 24, 16, 8, 24, 16};

static int flicker_alpha_now(const ogs2_engine *eng)
{
    return flicker_table[(eng->flicker_frame >> 2) % 6];
}

/* ANIM 每帧按相位 t 设置各 slot alpha+模糊半径（原版
   FUN_0040be70：alpha+2r=256，r=(256-alpha)/2 钳制 >=0）。 */
static void anim_apply(ogs2_engine *eng)
{
    int t = eng->anim_t, i, drawn_mask = 0;
    eng->anim_black_mask = 0;
    eng->bg_black = 0;
    switch (eng->anim_type) {
    case 1:
        /* 闪烁淡出/淡入（FUN_00402fd0）：BG alpha=t；淡出 t>=96、
           淡入 t>=160 时叠闪烁表值/2。 */
        eng->bg_alpha = clamp255(t);
        eng->flicker_t = t;
        if (eng->sprites[7].has) {
            int show = (eng->anim_p2 == 2 && t >= 96) ||
                       (eng->anim_p2 == 4 && t >= 160);
            eng->sprites[7].visible = show;
            eng->sprites[7].alpha = show ? flicker_alpha_now(eng) / 2 : 0;
            eng->sprites[7].blur = 0;
        }
        break;
    case 4:
    case 10:
        /* type10 原版径向波纹（FUN_0040be70 case10: 黑填 slot0
           矩形 + mode0x400001 alpha=t 振幅(256-t)/16 频率6）,
           合成在 BG 绘制处。 */
        eng->bg_alpha = clamp255(t);
        eng->bg_black = eng->anim_type == 10;
        break;
    case 2: {
        int maxn = eng->anim_p3 > eng->anim_p4 ? eng->anim_p3 : eng->anim_p4;
        for (i = 0; i < maxn && i < 3; i++)
            eng->anim_black_mask |= 1 << (1 + i);
        for (i = 0; i < eng->anim_p3 && 1 + i < 8; i++) {
            int a_in = 256 - (t + 48 * i);
            int a_out = t + 48 * i;
            int a = (eng->anim_p2 == 0 || eng->anim_p2 == 2) ? a_in : a_out;
            if (eng->anim_p2 == 4)
                continue;
            eng->sprites[1 + i].visible = 1; drawn_mask |= 1 << (1 + i);
            eng->sprites[1 + i].global_only = 1; /* mode 0x10001 */
            eng->sprites[1 + i].alpha = clamp255(a);
            eng->sprites[1 + i].blur = (256 - a) / 2 > 0 ? (256 - a) / 2 : 0;
            eng->sprites[1 + i].blur_pixel_alpha = 0; /* type2 0x10001 */
        }
        for (i = 0; i < eng->anim_p4 && 4 + i < 8; i++) {
            int a_in = 256 - (t + 48 * i);
            int a_out = t + 48 * i;
            int a;
            if (eng->anim_p2 == 1)
                a = a_in;
            else if (eng->anim_p2 == 2 || eng->anim_p2 == 4)
                a = a_out;
            else
                continue;
            eng->sprites[4 + i].visible = 1; drawn_mask |= 1 << (4 + i);
            eng->sprites[4 + i].global_only = 1; /* mode 0x10001 */
            eng->sprites[4 + i].alpha = clamp255(a);
            eng->sprites[4 + i].blur = (256 - a) / 2 > 0 ? (256 - a) / 2 : 0;
            eng->sprites[4 + i].blur_pixel_alpha = 0;
        }
        break;
    }
    case 3:
    case 5:
        /* 冷门 p3/p4 极端值：只遍历落入 slot 0..7 的下标
           （i=slot-p3 用 int64），旧实现 i<p4 全程循环 +
           p3+i 溢出，p4=INT_MAX 每帧挂死。alpha 同理 int64。 */
        if (eng->anim_p2 != 0 && eng->anim_p2 != 1) {
            if (eng->anim_type == 3)
                for (i = 0; i < 8; i++) {
                    int64_t idx = (int64_t)i - eng->anim_p3;
                    if (idx >= 0 && idx < eng->anim_p4)
                        eng->anim_black_mask |= 1 << i;
                }
            break; /* 原版 p2 非 0/1 只黑填不贴图 */
        }
        for (i = 0; i < 8; i++) {
            int slot = i;
            int64_t idx = (int64_t)slot - eng->anim_p3;
            int64_t a64;
            int a;
            if (idx < 0 || idx >= eng->anim_p4)
                continue;
            if (eng->anim_type == 3)
                eng->anim_black_mask |= 1 << slot;
            a64 = eng->anim_p2 == 0 ? 256 - (t + 48 * idx)
                                    : t + 48 * idx;
            a = a64 < -512 ? -512 : a64 > 512 ? 512 : (int)a64;
            eng->sprites[slot].visible = 1; drawn_mask |= 1 << slot;
            /* type3 mode0x10001 只全局 alpha（黑填上淡入）；
               type5 mode0x10021 逐像素 alpha（BG 上保形） */
            eng->sprites[slot].global_only = eng->anim_type == 3;
            eng->sprites[slot].alpha = clamp255(a);
            eng->sprites[slot].blur = (256 - a) / 2 > 0 ? (256 - a) / 2 : 0;
            eng->sprites[slot].blur_pixel_alpha =
                eng->anim_type == 5; /* type3 0x10001 / type5 0x10021 */
        }
        break;
    default:
        break;
    }
    /* [anim] 黑填矩形内本帧未绘制的旧 sprite 隐藏, 否则合成器画回盖黑填
       (原版 FUN_0040be70 黑填后只画选中组) */
    for (i = 0; i < 8; i++) {
        if (drawn_mask & (1 << i))
            sprite_clear_disp(&eng->sprites[i]);
        if ((eng->anim_black_mask & (1 << i)) && !(drawn_mask & (1 << i))) {
            eng->sprites[i].visible = 0;
            sprite_clear_disp(&eng->sprites[i]);
        }
    }
    eng->frame_dirty = 1;
}

/* ANIM 显示面工作缓冲步进 (prev_fb): 原版 ANIM 直接在保留的显示面
   上逐帧贴图, 不清除重合成。
   type1/4 (FUN_00402fd0/0040be70 case4): 每帧以全局 alpha=t 把 BG
   (slot0 面) 贴到显示面 slot0 矩形, 累积混合 D=t/256*BG+(1-t/256)D
   (查表式 FUN_00435e60 case0 确证), 不是黑底线性 alpha。淡入
   t 递增有效 alpha 远快于线性; t 递减首帧即近不透明贴 BG 后保持。
   type1 阈值后 slot7 加色同样逐帧累积, 且矩形用 slot0 的 dst/src
   矩形 (FUN_00402fd0 local_38/param+0x1a8), 不是 slot7 自身矩形。
   type5 (case5): 每帧只以 BG 恢复首个 slot 矩形 (dst=src=该矩形,
   只恢复一个, 原版如此), 其余 slot 在旧显示面上累积贴 sprite。
   每推进一帧只调用一次; 帧合成只拷贝工作缓冲不重复贴。 */
static void anim_snap_step(ogs2_engine *eng)
{
    int i;
    if (!eng->anim_snap)
        return;
    if (eng->anim_snap == 1) {
        /* 原版贴 slot0 surface（DAT+0x3c4）到 slot0 dst 矩形
           (+0x1a8)：type1 src=(0,0,面宽,面高)（FUN_00402fd0
           local_38），type4 src=slot0 src 矩形 (+0x198，
           FUN_0040be70 case4)；SPRITE(0) 改面/矩形后以 slot0
           为准，非 BG 可见层 bg_*。slot7 闪烁加色同用 slot0
           dst 矩形与 (0,0,面宽,面高) src。 */
        sprite *s0 = &eng->sprites[0];
        if (s0->has)
            ogs2_fb_blit_rect_global_alpha(&eng->prev_fb, &s0->img,
                s0->dst_x, s0->dst_y,
                eng->anim_type == 1 ? 0 : s0->src_x,
                eng->anim_type == 1 ? 0 : s0->src_y,
                s0->img.width, s0->img.height, clamp255(eng->anim_t));
        else if (eng->has_bg)
            ogs2_fb_blit_rect_global_alpha(&eng->prev_fb, &eng->bg,
                eng->bg_dst_x, eng->bg_dst_y,
                eng->bg_src_x, eng->bg_src_y,
                OGS2_LOGICAL_W, OGS2_LOGICAL_H, clamp255(eng->anim_t));
        if (eng->anim_type == 1 && eng->sprites[7].has &&
            eng->sprites[7].visible) {
            if (s0->has)
                ogs2_fb_blit_rect_global_add(&eng->prev_fb,
                    &eng->sprites[7].img, s0->dst_x, s0->dst_y,
                    0, 0, s0->img.width, s0->img.height,
                    eng->sprites[7].alpha);
            else
                ogs2_fb_blit_rect_global_add(&eng->prev_fb,
                    &eng->sprites[7].img, eng->bg_dst_x, eng->bg_dst_y,
                    0, 0, OGS2_LOGICAL_W, OGS2_LOGICAL_H,
                    eng->sprites[7].alpha);
        }
        return;
    }
    /* type5: 只恢复首矩形 */
    if (eng->has_bg && eng->anim_p3 >= 0 && eng->anim_p3 < 8 &&
        eng->sprites[eng->anim_p3].has) {
        sprite *s0 = &eng->sprites[eng->anim_p3];
        ogs2_fb_blit_rect_global_alpha(&eng->prev_fb,
            eng->sprites[0].has ? &eng->sprites[0].img : &eng->bg,
            s0->dst_x, s0->dst_y, s0->dst_x, s0->dst_y,
            s0->img.width, s0->img.height, 255);
    }
    if (eng->anim_p2 != 0 && eng->anim_p2 != 1)
        return; /* 原版 p2 非 0/1 只恢复首矩形不贴 sprite */
    for (i = 0; i < 8; i++) {
        int slot = i;
        int64_t idx = (int64_t)slot - eng->anim_p3;
        sprite *sp;
        if (idx < 0 || idx >= eng->anim_p4)
            continue;
        sp = &eng->sprites[slot];
        if (!sp->has || !sp->visible)
            continue;
        if (sp->blur > 0 && sp->global_only)
            ogs2_fb_blit_rect_blur_global_alpha(&eng->prev_fb, &sp->img,
                sp->dst_x, sp->dst_y, sp->src_x, sp->src_y,
                sp->img.width, sp->img.height, sp->alpha, sp->blur);
        else if (sp->blur > 0)
            ogs2_fb_blit_rect_blur_alpha(&eng->prev_fb, &sp->img,
                sp->dst_x, sp->dst_y, sp->src_x, sp->src_y,
                sp->img.width, sp->img.height, sp->alpha, sp->blur);
        else if (sp->global_only)
            ogs2_fb_blit_rect_global_alpha(&eng->prev_fb, &sp->img,
                sp->dst_x, sp->dst_y, sp->src_x, sp->src_y,
                sp->img.width, sp->img.height, sp->alpha);
        else
            ogs2_fb_blit_rect_alpha(&eng->prev_fb, &sp->img,
                sp->dst_x, sp->dst_y, sp->src_x, sp->src_y,
                sp->img.width, sp->img.height, sp->alpha);
    }
}

static void anim_start(ogs2_engine *eng, int type, int p2, int p3, int p4)
{
    if (type == -1) {
        eng->anim_snap = 0;
        eng->flicker_active = 0;
        eng->flicker_mode = 0;
        if (eng->sprites[7].has)
            eng->sprites[7].visible = 0;
        eng->frame_dirty = 1;
        return;
    }
    if (type != 1 && type != 2 && type != 3 && type != 4 &&
        type != 5 && type != 10)
        return; /* 原版 handler 对 0/6-9/11+ 直接 return 不改状态
                   （FUN_00407770），不清 hold/闪烁 */
    if (type >= 2) {
        eng->effect_hold = 0;
        eng->effect_target_valid = 0;
        eng->effect_retain_final = 0;
    } /* [anim] ANIM 直接画在显示面上, 终态保留不盖它 */
    eng->anim_win_visible = eng->window_visible || eng->waiting_msg ||
                            eng->box.text != NULL;
    eng->anim_type = type;
    eng->anim_p2 = p2;
    eng->anim_p3 = p3;
    eng->anim_p4 = p4;
    eng->anim_accum_ms = 0;
    eng->anim_active = 1;
    eng->anim_snap = 0;
    switch (type) {
    case 1:
        /* 原版 p2 是位掩码（FUN_00402fd0）：&2 淡出（优先）、
           &1 后台闪烁、&4 淡入；handler 仅 p2==2/4 阻塞。
           真 SCR type1 p2 只出现 0/2/4，0=停闪烁须隐藏 slot7
           （旧代码只停 active，保留式合成下 slot7 残留）。 */
        eng->flicker_mode = p2;
        eng->flicker_active = (p2 & 7) != 0;
        if (p2 == 2) {
            eng->anim_t = 256; eng->anim_step = -4; eng->anim_end = 0;
        } else if (p2 == 4) {
            eng->anim_t = 0; eng->anim_step = 4; eng->anim_end = 256;
        } else {
            /* p2&1 且无 &2：直呼后台闪烁（原版不设阻塞位）：
               BG 全亮 + slot7 加色表值。p2=0 停闪烁隐藏 slot7；
               其余组合（如 3/6/7）原版以陈旧 t 淡出，不模拟，
               按后台/停处理。 */
            eng->anim_active = 0;
            if ((p2 & 1) && !(p2 & 2))
                eng->effect_hold = 0; /* 后台闪烁保留式重合成 BG+slot7 */
            if ((p2 & 1) && !(p2 & 2)) {
                eng->bg_alpha = 255;
                if (eng->sprites[7].has) {
                    eng->sprites[7].visible = 1;
                    eng->sprites[7].alpha = flicker_alpha_now(eng);
                    eng->sprites[7].blur = 0;
                }
            } else if (p2 == 0 && eng->sprites[7].has) {
                eng->sprites[7].visible = 0;
            }
            eng->frame_dirty = 1;
            return;
        }
        break;
    case 2: {
        int maxn = p3 > p4 ? p3 : p4;
        eng->anim_t = 256;
        eng->anim_step = -4;
        eng->anim_end = maxn <= 1 ? 0 : maxn == 2 ? -48 : -96;
        break;
    }
    case 3:
    case 5: {
        int64_t end64 = -48 * (int64_t)p4;
        eng->anim_t = 256;
        eng->anim_step = -4;
        /* 冷门 p4 极端：原版 32 位回绕，移植饱和防 -48*p4
           溢出 UB（时长差异仅 p4 超约 4470 万时） */
        eng->anim_end = end64 < -2147483647 ? -2147483647
                        : end64 > 2147483647 ? 2147483647
                                             : (int)end64;
        break;
    }
    case 4:
        if (p2 == 0) {
            eng->anim_t = 256; eng->anim_step = -2; eng->anim_end = 0;
        } else {
            eng->anim_t = 0; eng->anim_step = 2; eng->anim_end = 256;
        }
        break;
    case 10:
        if (p2 == 0) {
            eng->anim_t = 0; eng->anim_step = 2; eng->anim_end = 256;
        } else {
            eng->anim_t = 256; eng->anim_step = -2; eng->anim_end = 0;
        }
        break;
    default:
        eng->anim_active = 0;
        return;
    }
    /* type1(阻塞)/4/5 以当前显示面为工作缓冲起点: fb 现有像素即
       旧显示面 (刚换的 BG 只入 slot0 面未上显示面, 不先重合成,
       否则快照会变成新 BG 全亮)。尚无帧时先合成一帧。 */
    {
        int snap = (type == 1 || type == 4) ? 1 : type == 5 ? 2 : 0;
        if (snap) {
            if (eng->frame_gen == 0)
                /* 冷启动显示面为空：工作缓冲取黑，不得先合成
                   新 BG 作旧面（淡入会变全亮无渐变） */
                ogs2_fb_clear(&eng->prev_fb, 0);
            else
                memcpy(eng->prev_fb.px, eng->fb.px,
                       (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                           sizeof(uint16_t));
        }
        eng->anim_snap = snap;
    }
    /* 原版执行当帧推进第一帧 */
    eng->anim_t += eng->anim_step;
    eng->flicker_frame++;
    anim_apply(eng);
    anim_snap_step(eng);
}

/* 推进 ANIM；返回 1 表示仍阻塞 VM。50fps 帧基准，点按不可跳过。 */
static int anim_advance(ogs2_engine *eng, uint32_t dt_ms)
{
    if (!eng->anim_active)
        return 0;
    /* 逐帧推进: 原版限帧器 (FUN_004297a0) 维护绝对 schedule,
       晚到不 sleep 逐帧追赶, excess>~250ms 才 forgiven。
       移植每 update 只推一步并呈现该步, 债务保留到后续
       display frame 逐帧追赶 (cap ~270ms), 不在一帧内连跳
       多步, 也不把滞后债务丢弃拉长总时长。饱和加防 dt 溢出。 */
    eng->anim_accum_ms = accum_add_cap(eng->anim_accum_ms, dt_ms, 270);
    if (eng->anim_accum_ms >= 20) {
        int lag_skip;
        eng->anim_accum_ms -= 20;
        eng->anim_t += eng->anim_step;
        eng->flicker_frame++;
        /* 滞后 >3 周期 (FUN_004298d0 lag 标志): type4/10 本帧
           只推 t 不绘制 (FUN_0040be70 case4/10), 其余 type 清
           lag 标志照常绘制。 */
        lag_skip = dt_ms > 60 &&
                   (eng->anim_type == 4 || eng->anim_type == 10);
        if ((eng->anim_step < 0 && eng->anim_t <= eng->anim_end) ||
            (eng->anim_step > 0 && eng->anim_t >= eng->anim_end)) {
            eng->anim_t = eng->anim_end;
            anim_apply(eng);
            if (!lag_skip)
                anim_snap_step(eng);
            eng->anim_active = 0;
            if (eng->anim_snap &&
                !(eng->anim_type == 1 && eng->anim_p2 == 2)) {
                /* 终帧累积结果即原版显示面，不清快照回保留式合成
                   （否则 type4 淡出终态 bg_alpha=0 跳黑、type1 淡入
                   闪烁累积消失、type5 矩形外跳新场景）：转 hold6
                   保留 prev_fb，窗口/文本在其上重绘。窗口区先以
                   启动时场景 scene_fb 恢复（原版窗口重绘前
                   FUN_00411b90 备份恢复，旧窗口/文本不残留）。
                   type1 淡出转后台闪烁除外：原版每步不透明重贴
                   BG+slot7 加色，保留式合成即其行为。
                   lag_skip 终帧原版只推 t 不绘制（FUN_0040be70
                   case4 终帧亦查 FUN_004298d0 返回），保留面即
                   未绘制的上一累积帧，该帧不跳终态。 */
                if (eng->anim_win_visible && eng->frame_gen > 0)
                    memcpy(eng->prev_fb.px +
                               (size_t)WIN_Y * OGS2_LOGICAL_W,
                           eng->scene_fb.px +
                               (size_t)WIN_Y * OGS2_LOGICAL_W,
                           (size_t)(OGS2_LOGICAL_H - WIN_Y) *
                               OGS2_LOGICAL_W * sizeof(uint16_t));
                eng->effect_hold = 6;
                /* scene_fb 落 ANIM 终态场景: 紧接 BG(清 hold6)+
                   EFFECT 时快照取终态, 不回跳 ANIM 前场景 */
                memcpy(eng->scene_fb.px, eng->prev_fb.px,
                       (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                           sizeof(uint16_t));
            } else if (lag_skip && eng->anim_type == 10) {
                /* type10 lag 终帧同样不绘制：保留上一呈现场景，
                   不以终态 alpha 黑填/全亮跳变 */
                if (eng->frame_gen > 0)
                    memcpy(eng->prev_fb.px, eng->scene_fb.px,
                           (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                               sizeof(uint16_t));
                eng->effect_hold = 6;
            }
            eng->anim_snap = 0;
            if (eng->anim_type == 1 && eng->anim_p2 == 2) {
                /* 淡出后转后台闪烁：原版 BG 不透明重贴 + 表值全量 */
                eng->flicker_mode = 1;
                eng->flicker_active = 1;
                eng->bg_alpha = 255;
                if (eng->sprites[7].has) {
                    eng->sprites[7].visible = 1;
                    eng->sprites[7].alpha = flicker_alpha_now(eng);
                }
            }
            if (eng->anim_type == 1 && eng->anim_p2 == 4) {
                eng->flicker_active = 0;
                eng->flicker_mode = 0;
                eng->bg_alpha = 255;
                if (eng->sprites[7].has)
                    eng->sprites[7].visible = 0;
            }
        } else if (!lag_skip) {
            anim_apply(eng);
            anim_snap_step(eng);
        }
    }
    return eng->anim_active;
}

/* 系统画面互切互清：slider 拖动/TITLE_A 确认槽/存后停留/TITLE_B
   暂存任一入口都清掉另外画面的残留，二次进入不串状态。
   载图先入临时图、成功才提交 has 与 thumb：失败不写 has_*、
   不清 thumb、不动当前画面。 */
static void clear_title_transient(ogs2_engine *eng)
{
    eng->slider_drag = -1; eng->slider_hold = -1;
    eng->slider_tap_suppress = 0;
    eng->title_confirm_slot = -1;
    eng->title_save_stay_until = 0;
    eng->title_staged_valid = 0;
}
static int open_title_a(ogs2_engine *eng, int save_mode)
{
    const char *bg = save_mode ? SYSG_TITLE_A_SAVE : SYSG_TITLE_A;
    ogs2_image img_bg, img_atlas, img_strip;
    int has_strip;
    memset(&img_bg, 0, sizeof(img_bg));
    memset(&img_atlas, 0, sizeof(img_atlas));
    memset(&img_strip, 0, sizeof(img_strip));
    if (!load_image(eng, &img_bg, (const uint8_t *)bg, 7, NULL) ||
        !load_image(eng, &img_atlas,
                    (const uint8_t *)SYSG_TITLE_A_ATLAS, 7, NULL)) {
        ogs2_image_free(&img_bg);
        ogs2_image_free(&img_atlas);
        return 0; /* 失败：has 与 thumb/当前画面全不动 */
    }
    has_strip = load_image(eng, &img_strip,
                           (const uint8_t *)SYSG_TITLE_A_STRIP, 7, NULL);
    if (!has_strip) { /* 原版 100/101/103/102 任一失败不进入 */
        ogs2_image_free(&img_bg);
        ogs2_image_free(&img_atlas);
        ogs2_image_free(&img_strip);
        return 0;
    }
    ogs2_image_free(&eng->title_bg); eng->title_bg = img_bg;
    eng->has_title_bg = 1;
    ogs2_image_free(&eng->title_atlas); eng->title_atlas = img_atlas;
    eng->has_title_atlas = 1;
    if (has_strip) {
        ogs2_image_free(&eng->title_strip);
        eng->title_strip = img_strip;
        eng->has_title_strip = 1;
    }
    eng->thumb_count = 0; /* 成功才清 thumb；menu_visible 保留 */
    clear_title_transient(eng);
    eng->title_save_mode = save_mode;
    if (eng->title_page < 0 || eng->title_page > 4)
        eng->title_page = 0; /* 页码 config 持久化，不重置 */
    eng->title_hover = -1;
    eng->win_btn_hover = 0;
    eng->waiting_title = 1; eng->frame_dirty = 1;
    system_transition(eng, 2); /* 入场 effect18 idx2 */
    { int codes[32]; /* chip 光标初值0=首槽位（读档首已有档） */
      eng->title_cursor = title_cursor_codes(eng, codes) ? codes[0] : 100; }
    return 1;
}
static int open_title_b(ogs2_engine *eng)
{
    ogs2_image img_bg, img_atlas;
    memset(&img_bg, 0, sizeof(img_bg));
    memset(&img_atlas, 0, sizeof(img_atlas));
    if (!load_image(eng, &img_bg, (const uint8_t *)SYSG_TITLE_B, 7,
                    NULL) ||
        !load_image(eng, &img_atlas,
                    (const uint8_t *)SYSG_TITLE_B_ATLAS, 7, NULL)) {
        ogs2_image_free(&img_bg);
        ogs2_image_free(&img_atlas);
        return 0;
    }
    ogs2_image_free(&eng->title_bg); eng->title_bg = img_bg;
    eng->has_title_bg = 1;
    ogs2_image_free(&eng->title_atlas); eng->title_atlas = img_atlas;
    eng->has_title_atlas = 1;
    eng->thumb_count = 0;
    clear_title_transient(eng);
    eng->title_save_mode = 0; eng->title_hover = -1;
    eng->title_cursor = 70; /* chip 光标初值0=主音量- */
    slider_sync_values(eng);
    eng->win_btn_hover = 0;
    /* 设置暂存-确认：开关/单选/五开关先入暂存，确认才应用，
       右键取消不应用；滑杆实时改 settings 不入暂存。 */
    eng->title_staged = eng->settings;
    eng->title_staged_valid = 1;
    eng->waiting_title = 2; eng->frame_dirty = 1;
    system_transition(eng, 2); /* 入场 effect18 idx2 */
    return 1;
}
static void apply_title_b(ogs2_engine *eng)
{
    ogs2_settings *s = &eng->settings;
    ogs2_settings *t = &eng->title_staged;
    if (!eng->title_staged_valid)
        return;
    {
        int bgm_re = !s->bgm_enabled && t->bgm_enabled;
        int se_re = !s->se_enabled && t->se_enabled;
        s->bgm_enabled = t->bgm_enabled;
        s->voice_enabled = t->voice_enabled;
        s->se_enabled = t->se_enabled;
        /* fullscreen 点按即时生效，不入暂存 */
        s->auto_speed_level = t->auto_speed_level < 1 ? 1
            : t->auto_speed_level > 3 ? 3 : t->auto_speed_level;
    s->text_speed_level = t->text_speed_level;
    memcpy(s->switches, t->switches, sizeof(s->switches));
        s->text_speed = text_speed_ms(s); /* level 单源派生 */
        if (!s->bgm_enabled) ogs2_audio_stop(eng->audio, OGS2_AUDIO_BGM, 0);
        if (!s->voice_enabled) ogs2_audio_stop(eng->audio, OGS2_AUDIO_VOICE, 0);
        if (!s->se_enabled) ogs2_audio_stop(eng->audio, OGS2_AUDIO_SE, 0);
        ogs2_engine_apply_volume(eng);
        /* 提交重新启用 BGM/SE：原版 FUN_0041cd50 重播全部
           名非空+loop 槽（40edf0/40ee30），语音重启用不重播 */
        if (bgm_re) {
            int i;
            for (i = 0; i < 2; i++)
                if (eng->audio_name[OGS2_AUDIO_BGM][i][0] &&
                    eng->audio_loop[OGS2_AUDIO_BGM][i])
                    play_audio_chan(eng, OGS2_AUDIO_BGM, i,
                        (const uint8_t *)eng->audio_name[OGS2_AUDIO_BGM][i],
                        strlen(eng->audio_name[OGS2_AUDIO_BGM][i]), 1,
                        eng->audio_vol[OGS2_AUDIO_BGM][i],
                        eng->audio_pan[OGS2_AUDIO_BGM][i],
                        eng->audio_loop_point[OGS2_AUDIO_BGM][i]);
        }
        if (se_re) {
            int i;
            for (i = 0; i < 5; i++)
                if (eng->audio_name[OGS2_AUDIO_SE][i][0] &&
                    eng->audio_loop[OGS2_AUDIO_SE][i])
                    play_audio_chan(eng, OGS2_AUDIO_SE, i,
                        (const uint8_t *)eng->audio_name[OGS2_AUDIO_SE][i],
                        strlen(eng->audio_name[OGS2_AUDIO_SE][i]), 1,
                        eng->audio_vol[OGS2_AUDIO_SE][i],
                        eng->audio_pan[OGS2_AUDIO_SE][i],
                        eng->audio_loop_point[OGS2_AUDIO_SE][i]);
        }
    }
    eng->title_staged_valid = 0;
}
/* SYSG500 确认框（伪C FUN_00419c70 回标题 0xe2 / FUN_0041a240 退出
   0xe3，绘制 FUN_0041a010/41a5e0，更新 FUN_00419f20/41a4f0）：
   面板 dst(216,160) src(0,0,368,196)；文字条回标题 src(0,250,228,27)
   dst(289,214)、退出 src(0,277,248,26) dst(281,214)；是/否按钮
   dst(316,290,60x27)/(418,290,70x27)，源 x=0/72、y=306 普通/330 悬停
   （与 TITLE_A 确认框同矩形，SYSG102 内嵌同图 x+600）。
   是：回标题 SSE001 后回 TITLE（原版 FUN_0040f530 SYSG900 转场，
   此处 reset+TITLE 近似，见 docs/ui-menu-save-audit.md）；退出无 SE，
   置 exit_requested+done 由壳层结束（原版 vtable 0x40e/WM_CLOSE）。
   否/右键：SSE002 关框，底层系统画面保留（原版 FUN_00417760 返回
   上一画面）。框外左键无动作。返回 1 已开、0 已在该框、-1 缺图
   （原版载图失败不进入；移植降级由调用方立即执行，触屏不卡死）。 */
static int open_confirm(ogs2_engine *eng, int kind)
{
    ogs2_image img;
    if (eng->confirm_kind == kind)
        return 0;
    memset(&img, 0, sizeof(img));
    if (!load_image(eng, &img, (const uint8_t *)SYSG_CONFIRM, 7, NULL))
        return -1; /* 失败不写 has_confirm_img */
    ogs2_image_free(&eng->confirm_img);
    eng->confirm_img = img;
    eng->has_confirm_img = 1;
    clear_title_transient(eng); /* 互清 slider/确认槽/stay/staged */
    /* e2/e3 互切不重压暗：面板矩形从未压暗快照 alpha160 混回
       显示面再画新面板，面板区背景更亮（FUN_00419c70/41a240） */
    eng->confirm_switch_bright = eng->confirm_kind != 0;
    eng->confirm_kind = kind;
    eng->confirm_hover = -1;
    eng->confirm_cursor = 0;
    eng->win_btn_hover = 0;
    eng->frame_dirty = 1;
    if (!eng->confirm_switch_bright) {
        /* 入场 effect83 idx3 步长32 约125ms 压暗后才出面板 */
        start_effect_opt(eng, 83, -1, 0, 3);
        eng->confirm_entering = eng->effect_type == 83;
    }
    return 1;
}
/* 确认否：重新进入上一画面并重置其瞬时态（TITLE_A 清确认槽/
   stay、TITLE_B 重新暂存+清 slider），不留确认框打开前的残留。 */
static void confirm_no(ogs2_engine *eng)
{
    int prev_title = eng->waiting_title;
    int save_mode = eng->title_save_mode;
    if (!prev_title)
        (void)ogs2_engine_frame(eng); /* 快照压暗+面板整帧供淡回 */
    eng->confirm_kind = 0;
    eng->confirm_entering = 0;
    eng->confirm_switch_bright = 0;
    eng->confirm_hover = -1;
    if (prev_title == 1) {
        if (!open_title_a(eng, save_mode)) {
            clear_title_transient(eng);
            eng->title_hover = -1;
        }
    } else if (prev_title == 2) {
        if (!open_title_b(eng)) {
            clear_title_transient(eng);
            eng->title_hover = -1;
        }
    } else {
        clear_title_transient(eng);
        eng->effect_snapshot_fb = 1;
        system_transition(eng, 3); /* 否回游戏 effect18 idx3 */
    }
    eng->frame_dirty = 1;
}
static void confirm_tap(ogs2_engine *eng, int x, int y)
{
    if (in_rect(x, y, 418, 290, 70, 27)) { /* 否 */
        eng->confirm_cursor = 1;
        play_ui_se(eng, "SSE002");
        confirm_no(eng);
        return;
    }
    if (!in_rect(x, y, 316, 290, 60, 27))
        return; /* 框外无动作 */
    eng->confirm_cursor = 0;
    if (eng->confirm_kind == 1) { /* 是：回标题 */
        if (!script_preload_ok(eng, "TITLE")) {
            set_status(eng, "[scw] TITLE not found");
            return; /* 装载失败不毁当前运行 */
        }
        eng->confirm_kind = 0;
        eng->confirm_hover = -1;
        eng->waiting_title = 0;
        eng->title_save_mode = 0;
        eng->title_staged_valid = 0;
        engine_reset_run(eng, 3); /* 回标题确认路径：cfg13/15+btn 清 */
        if (ogs2_vm_start(eng->vm, "TITLE") == OGS2_OK) {
            sync_prev_script(eng);
            read_switch(eng);
        }
        play_ui_se(eng, "SSE001"); /* reset 后播，免被 stop_all 杀 */
    } else { /* 是：退出 */
        eng->confirm_kind = 0;
        eng->confirm_hover = -1;
        eng->exit_requested = 1;
        ogs2_audio_stop_all(eng->audio);
        eng->done = 1;
        set_status(eng, "ended");
    }
    eng->frame_dirty = 1;
}
static void draw_confirm(ogs2_engine *eng)
{
    if (!eng->confirm_kind || !eng->has_confirm_img ||
        eng->confirm_entering)
        return; /* 压暗渐变完才出面板（原版） */
    /* 压暗在 ogs2_engine_frame 场景层后、窗口层前完成：
       原版对比图 SYSG001 金框/按钮/等待光标保持亮色，只有
       背景与正文灰显；整帧压暗会把金框峰值压到约 90（原版
       约 235）。 */
    /* SYSG500 面板/文字条 mode 0x20 与 chip 0x21 同走 alpha
       worker FUN_00429620（FUN_00428360 分发），是逐像素 alpha
       混合不是 alpha-test：alpha-test 把文字阴影副本也贴成
       纯白造成重影、按钮不透明贴成黑底白方块（对比图确证）。
       无 alpha 平面时色键分流（见文件头说明）。 */
    if (eng->confirm_switch_bright) {
        int xx, yy;
        for (yy = 160; yy < 356; yy++)
            for (xx = 216; xx < 584; xx++) {
                uint16_t src = eng->scene_fb.px[yy * OGS2_LOGICAL_W + xx];
                uint16_t dst = eng->fb.px[yy * OGS2_LOGICAL_W + xx];
                int r = (((src >> 11) & 31) * 160 +
                         ((dst >> 11) & 31) * 96) / 256;
                int g = (((src >> 5) & 63) * 160 +
                         ((dst >> 5) & 63) * 96) / 256;
                int b = ((src & 31) * 160 + (dst & 31) * 96) / 256;
                eng->fb.px[yy * OGS2_LOGICAL_W + xx] =
                    (uint16_t)((r << 11) | (g << 5) | b);
            }
    }
    blit_rect_alpha_or_key(&eng->fb, &eng->confirm_img, 216, 160,
                           0, 0, 368, 196);
    if (eng->confirm_kind == 1)
        blit_rect_alpha_or_key(&eng->fb, &eng->confirm_img, 289, 214,
                               0, 250, 228, 27);
    else
        blit_rect_alpha_or_key(&eng->fb, &eng->confirm_img, 281, 214,
                               0, 277, 248, 26);
    blit_rect_alpha_or_key(&eng->fb, &eng->confirm_img, 316, 290,
                           0, eng->confirm_hover == 0 ? 330 : 306, 60, 27);
    blit_rect_alpha_or_key(&eng->fb, &eng->confirm_img, 418, 290,
                           72, eng->confirm_hover == 1 ? 330 : 306, 70, 27);
}

static void movie_finish(ogs2_engine *eng)
{
    eng->bg_src_x = eng->movie_x1;
    eng->bg_src_y = eng->movie_y1;
    eng->movie_active = 0;
    eng->frame_dirty = 1;
}

/* MOVIE 定点推进（FUN_0040afa0）：cur/dx/dy 均 32 位回绕，
   方向判 dx 高 16 位符号（short +0x96），终点比较 cur 高
   16 位 short 与 x1 short。冷门坐标 >32767 按 int16 截断，
   dx=0x0000FFFF 这类小正增量方向为正、dx=-1 方向为负。
   任一轴到达即结束；dx=dy=0 永不自动结束（靠 clickSkip）。 */
static void movie_advance(ogs2_engine *eng, uint32_t dt_ms)
{
    int64_t elapsed = (int64_t)eng->movie_accum_ms + dt_ms;
    int64_t ticks = elapsed / 20;
    int src_x, src_y;
    eng->movie_accum_ms = (int)(elapsed % 20);
    if (!ticks)
        return;
    eng->movie_x_fp = (int32_t)((uint32_t)eng->movie_x_fp +
                                (uint32_t)(ticks * eng->movie_dx));
    eng->movie_y_fp = (int32_t)((uint32_t)eng->movie_y_fp +
                                (uint32_t)(ticks * eng->movie_dy));
    src_x = (int16_t)(eng->movie_x_fp >> 16);
    src_y = (int16_t)(eng->movie_y_fp >> 16);
    if ((eng->movie_dx != 0 &&
         ((int16_t)(eng->movie_dx >> 16) < 0
              ? src_x <= eng->movie_x1 : src_x >= eng->movie_x1)) ||
        (eng->movie_dy != 0 &&
         ((int16_t)(eng->movie_dy >> 16) < 0
              ? src_y <= eng->movie_y1 : src_y >= eng->movie_y1))) {
        movie_finish(eng);
    } else if (src_x != eng->bg_src_x || src_y != eng->bg_src_y) {
        eng->bg_src_x = src_x;
        eng->bg_src_y = src_y;
        eng->frame_dirty = 1;
    }
}

/* STOP/WAIT 完成登记空槽（原版 FUN_0040e6a0/e910 空名+loop/pan/
   vol/lp 清零；BGM_STOP 例外 loop=1）。旧 WAIT 完成只停声不清
   登记，存档/重开开关会复活已等完的 loop SE。 */
static void clear_audio_slot(ogs2_engine *eng, ogs2_audio_kind kind,
                             int chan, int loop)
{
    if (chan < 0 || chan >= (kind == OGS2_AUDIO_BGM ? 2 : 5))
        return;
    eng->audio_name[kind][chan][0] = 0;
    eng->audio_loop[kind][chan] = loop;
    eng->audio_vol[kind][chan] = 0;
    eng->audio_pan[kind][chan] = 0;
    eng->audio_loop_point[kind][chan] = 0;
    if (kind == OGS2_AUDIO_SE)
        eng->deferred_se[chan][0] = 0;
}
/* BG_FADE 加载失败清 slot3 结构（FUN_00409bb0 清 0xcc 后
   FUN_00410010 失败 return 0）：可见覆盖+surface+可见态+
   displayed copy 一并清，S3 镜像按原版不改（未登记）。 */
static void clear_slot3_overlay(ogs2_engine *eng)
{
    eng->has_overlay = 0;
    eng->overlay_name[0] = 0;
    ogs2_image_free(&eng->overlay);
    ogs2_image_free(&eng->sprites[3].img);
    eng->sprites[3].has = 0;
    eng->sprites[3].visible = 0;
    sprite_clear_disp(&eng->sprites[3]);
}
/* 脚本 SE 通道 0..4；chan=5 是移植 UI 独立通道，冷门脚本
   chan=5 不得停/淡/等 UI 音（原版 FUN_0040e780/e800 查 <5） */
static int se_script_chan(int chan) { return chan >= 0 && chan < 5; }

static void handle_stub(ogs2_engine *eng, const ogs2_vm_event *ev)
{
    switch (ev->opcode) {
    case 118: { /* BG: name,dstX,dstY,srcX,srcY；加载成功后才清 slot2/3 */
        ogs2_image img;
        char name[64];
        memset(&img, 0, sizeof(img));
        if (load_image(eng, &img, ev->text, ev->text_len, name)) {
            eng->menu_visible = 0; /* 选中保留的 chip/book 至此清除 */
            eng->book_retained = 0;
            /* 原版 BG 只清 slot2/3 名字（FUN_00410120 递归），
               sprite 表面图全部保留，后续 ANIM 可直接复用旧图
               （真 SCR 同脚本 BG 后复用 20 处）。保留式合成下
               只隐藏不释放：新 BG 不透明覆盖旧 sprite 视觉，
               ANIM 再显示时图还在。slot2/3 名字按原版清空。 */
            { int si; for (si = 0; si < 8; si++) {
                eng->sprites[si].visible = 0;
                sprite_clear_disp(&eng->sprites[si]);
            } }
            eng->slot2_name[0] = 0; /* 410120(0) 递归清 slot2/3 名 */
            eng->has_overlay = 0;   /* 可见覆盖层清，slot3 surface 保留 */
            eng->overlay_name[0] = 0;
            ogs2_image_free(&eng->overlay);
            eng->thumb_count = 0;
            eng->bg_alpha = 255;
            eng->bg_black = 0;
            eng->anim_black_mask = 0; /* ANIM 黑填只属旧场景 */
            eng->anim_snap = 0;
            eng->effect_hold = 0; /* BG 清终态保留 */
            eng->effect_target_valid = 0;
            eng->effect_retain_final = 0;
            ogs2_image_free(&eng->bg);
            eng->bg = img;
            snprintf(eng->bg_name, sizeof(eng->bg_name), "%s", name);
            mirror_slot_name(eng, 0, eng->bg_name);
            mirror_slot_name(eng, 2, "");
            mirror_slot_name(eng, 3, "");
            eng->has_bg = 1;
            eng->bg_dst_x = arg_seq(ev, 1, 0);
            eng->bg_dst_y = arg_seq(ev, 2, 0);
            eng->bg_src_x = arg_seq(ev, 3, 0);
            eng->bg_src_y = arg_seq(ev, 4, 0);
            /* slot0 surface 与可见 BG 同图同矩形（ANIM type3/4/5/10
               画 surface，旧 sprite 残留会盖错图） */
            surface_sync(eng, 0, &eng->bg);
            eng->sprites[0].dst_x = eng->bg_dst_x;
            eng->sprites[0].dst_y = eng->bg_dst_y;
            eng->sprites[0].src_x = eng->bg_src_x;
            eng->sprites[0].src_y = eng->bg_src_y;
        }
        break;
    }
    case 119: { /* SPRITE: slot,name,dstX,dstY,srcX,srcY。
                   FUN_004065d0 直写 slot surface+矩形，不经
                   410100/410120：不登记槽名、不绘制。别名槽
                   0/1/3 的可见层（BG/脸图/覆盖）不动，立即可见
                   是旧移植 bug；slot5 掩膜无可见层，surface
                   同步到 mask 供 EFFECT 掩膜混合（名字不动）。 */
        int slot = ev->args[0];
        sprite *sp = slot >= 0 && slot < 8 ? &eng->sprites[slot] : NULL;
        int was_visible = sp && sp->visible && sp->has;
        int disp_new = 0;
        if (was_visible && !sp->has_disp) {
            /* 显示中重载: 原版只换 surface, 显示面保留旧图
               至下次 ANIM/BG 重绘; 移植存 displayed copy。
               已有副本时保留原副本与坐标不重克隆：此时 img
               是上次重载后尚未显示的图 (A 显示中载 B 再载 C,
               disp 须仍是 A, 不得换成 B)。 */
            sp->has_disp = image_clone(&sp->disp, &sp->img);
            disp_new = sp->has_disp;
            if (disp_new) {
                sp->disp_dst_x = sp->dst_x; sp->disp_dst_y = sp->dst_y;
                sp->disp_src_x = sp->src_x; sp->disp_src_y = sp->src_y;
            }
        }
        if (sp && load_image(eng, &sp->img, ev->text,
                             ev->text_len, NULL)) {
            sp->has = 1;
            if (!was_visible || !sp->has_disp) {
                sp->visible = 0;
                sp->alpha = 255;
                sp->blur = 0;
                sp->global_only = 0;
                sprite_clear_disp(sp);
            }
            sp->dst_x = arg_seq(ev, 2, 0);
            sp->dst_y = arg_seq(ev, 3, 0);
            sp->src_x = arg_seq(ev, 4, 0);
            sp->src_y = arg_seq(ev, 5, 0);
            if (slot == 5) {
                eng->has_mask =
                    image_clone(&eng->mask, &eng->sprites[5].img);
                if (eng->has_mask)
                    mask_apply_bpp(&eng->mask,
                                   eng->mask.src_bpp);
            }
        } else if (disp_new) {
            /* 加载失败只清本次新建副本 (surface/显示不动);
               既有副本是仍在显示的旧图, 失败不得丢图 */
            sprite_clear_disp(sp);
        }
        break;
    }
    case 244: /* ANIM: type,p2,p3,p4（省略=0；阻塞动画，点按不可跳） */
        anim_start(eng, arg_seq(ev, 0, 0), arg_seq(ev, 1, 0),
                   arg_seq(ev, 2, 0), arg_seq(ev, 3, 0));
        break;
    case 120: case 121: /* MASK: name，slot5 掩膜源，不绘制。
                           120 强制 8bpp、121 强制 32bpp
                           (FUN_004071b0)，121 字节流语义见
                           mask_apply_bpp */
        if (load_image(eng, &eng->mask, ev->text, ev->text_len,
                       eng->mask_name)) {
            mask_apply_bpp(&eng->mask,
                           ev->opcode == 121 ? 32 : 8);
            mirror_slot_name(eng, 5, eng->mask_name);
            eng->has_mask = 1;
            surface_sync(eng, 5, &eng->mask);
        }
        break;
    case 126: /* EFFECT: type,flag,opt2软边,opt3速度档。高速
                   skip 位 0x10 时 handler FUN_004075e0 直接 return，
                   不启动转场也不改窗口（与普通 skip bypass 落终态
                   不同）；移植 skip_mode2 入口未接（原版置位调用点
                   伪C/汇编均未找到），守卫先行对齐。 */
        if (eng->skip_mode == 2)
            break;
        start_effect_opt(eng, arg_seq(ev, 0, 0),
                         effect_flag_script(eng, arg_seq(ev, 0, 0),
                                            arg_seq(ev, 1, 0), 1, 0),
                         arg_seq(ev, 2, 0),
                         (ev->arg_present & 8) ? ev->args[3] : -1);
        break;
    case 128: { /* BG_FADE: name,type,flag,x,y,mode。mode!=0 原版
                   恒重载 slot3（同名也重载）、场景面 alpha128 贴
                   BG、slot2 预合成（场景不透明+覆盖层不透明贴
                   x,y）再以 slot0 BG dst 矩形转场；本移植单段
                   覆盖层 alpha255 压 BG，矩形已对齐 BG 矩形，
                   预合成源差异（旧场景透出）未模拟。 */
        char buf[64];
        int was_empty = eng->overlay_name[0] == 0; /* 409bb0: slot3 名空 */
        int mode = arg_seq(ev, 5, 0);
        int type = arg_seq(ev, 1, 0); /* 原版 local 默认 0，非 19 */
        int flag = effect_flag_script(eng, type, arg_seq(ev, 2, 0),
                                      0, mode == 0);
        if (!ev->text)
            break;
        if (ev->text_len >= sizeof(buf)) {
            /* 冷门长名：与槽名（原版 16 字节）必异名，清 slot3
               后装载失败不转场；旧实现直接 break 保留旧覆盖。 */
            clear_slot3_overlay(eng);
            break;
        }
        memcpy(buf, ev->text, ev->text_len);
        buf[ev->text_len] = 0;
        if (buf[0] == '\0' && mode == 0 && was_empty &&
            strcmp(eng->bg_name, "BLACK") != 0) {
            /* 冷门空名+空槽+BG 非 BLACK：原版两段式分支先清
               slot3 装载空名失败 return，不起 84 段；旧实现
               同名跳过装载误起两段转场。BG==BLACK 时原版走
               同名路径照常转场（下行），不拦。 */
            clear_slot3_overlay(eng);
            break;
        }
        if (mode != 0 || strcmp(buf, eng->overlay_name) != 0) {
            /* mode0 异名才重载（409bb0 同名不重载），mode!=0 恒
               重载；登记名+surface+可见层。加载失败原版清 slot3
               结构后 return 0 不转场（S3 镜像不改），旧实现仍
               全帧转场。 */
            if (load_image(eng, &eng->overlay, ev->text, ev->text_len,
                           eng->overlay_name)) {
                mirror_slot_name(eng, 3, eng->overlay_name);
                eng->has_overlay = 1;
                surface_sync(eng, 3, &eng->overlay);
            } else {
                clear_slot3_overlay(eng);
                break;
            }
        } else if (eng->sprites[3].has) {
            /* 同名不重载：预合成源是当前 slot3 surface（可能已被
               SPRITE 换过），可见覆盖层在此刻才取 surface */
            eng->has_overlay =
                image_clone(&eng->overlay, &eng->sprites[3].img);
        }
        if (eng->has_overlay) {
            /* LBG 覆盖层椭圆四边渐隐（原版对比图确证） */
            ogs2_image_add_edge_alpha(&eng->overlay);
            eng->overlay_x = arg_seq(ev, 3, 0);
            eng->overlay_y = arg_seq(ev, 4, 0);
            eng->overlay_alpha = 255; /* 终态全 alpha */
            /* 原版 BG_FADE 同步写 slot3 dst 矩形 +0x40c=(x,y,x+w,y+h)
               与 src 矩形 +0x3fc=(0,0,w,h)（FUN_00409bb0 7115-7121），
               EFFECT2/ANIM 后续取 slot3 矩形而非可见层坐标 */
            eng->sprites[3].dst_x = eng->overlay_x;
            eng->sprites[3].dst_y = eng->overlay_y;
            eng->sprites[3].src_x = 0;
            eng->sprites[3].src_y = 0;
        }
        if (mode != 0 && eng->has_overlay) {
            /* mode!=0 目标面（FUN_00409bb0 else 分支确证）：
               场景面以 alpha128 贴 slot0 BG 面，slot3 预合成
               (FUN_0040a840: 覆盖层逐像素 alpha 合到场景矩形)
               后不透明贴到 slot2 面，转场源面=slot2。移植物化
               target_fb=旧场景+alpha128 BG+覆盖层，活动转场
               以它为新面、终态保留。旧实现单段全亮 BG+覆盖层，
               场景内 sprite/脸图不减半，与原版不符。 */
            /* 场景面以当前保留合成为准（原版 BG handler 已把新 BG
               不透明贴入场景面，未呈现也算）；覆盖层暂隐避免双贴 */
            eng->overlay_alpha = 0;
            eng->frame_dirty = 1;
            (void)ogs2_engine_frame(eng);
            eng->overlay_alpha = 255;
            if (eng->frame_gen == 0)
                ogs2_fb_clear(&eng->target_fb, 0);
            else
                memcpy(eng->target_fb.px, eng->scene_fb.px,
                       (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H *
                           sizeof(uint16_t));
            if (eng->sprites[0].has)
                ogs2_fb_blit_rect_global_alpha(
                    &eng->target_fb, &eng->sprites[0].img,
                    eng->bg_dst_x, eng->bg_dst_y,
                    eng->bg_src_x, eng->bg_src_y,
                    OGS2_LOGICAL_W, OGS2_LOGICAL_H, 128);
            else if (eng->has_bg)
                ogs2_fb_blit_rect_global_alpha(
                    &eng->target_fb, &eng->bg,
                    eng->bg_dst_x, eng->bg_dst_y,
                    eng->bg_src_x, eng->bg_src_y,
                    OGS2_LOGICAL_W, OGS2_LOGICAL_H, 128);
            ogs2_fb_blit_rect_alpha(&eng->target_fb, &eng->overlay,
                                    eng->overlay_x, eng->overlay_y,
                                    0, 0, eng->overlay.width,
                                    eng->overlay.height, 255);
            eng->effect_target_valid = 1;
        }
        /* mode0 脚本段只转 slot3 矩形（FUN_00409bb0 7122:
           dst=+0x40c x/y/w/h, src=+0x3fc）；84 段全帧。mode!=0
           dst=+0x1a8 slot0 BG dst 矩形、src=+0x198（7193），
           BG 矩形尺寸恒 800x600（FUN_004064a0 写死），矩形外
           覆盖层区外也转到 BG+覆盖预合成面。 */
        {
            int rx = mode != 0 ? eng->bg_dst_x
                     : eng->has_overlay ? eng->overlay_x : 0;
            int ry = mode != 0 ? eng->bg_dst_y
                     : eng->has_overlay ? eng->overlay_y : 0;
            int rw = mode != 0 ? OGS2_LOGICAL_W
                     : eng->has_overlay ? eng->overlay.width : 0;
            int rh = mode != 0 ? OGS2_LOGICAL_H
                     : eng->has_overlay ? eng->overlay.height : 0;
            if (mode == 0 && was_empty &&
                strcmp(eng->bg_name, "BLACK") != 0) {
                /* 两段式：先 type84 压暗，再脚本 type 转场 */
                eng->pending_effect_type = type;
                eng->pending_effect_flag = flag;
                eng->pending_effect_opt3 = -1;
                eng->pending_rect_x = rx; eng->pending_rect_y = ry;
                eng->pending_rect_w = rw; eng->pending_rect_h = rh;
                eng->pending_overlay_alpha = 255;
                eng->pending_precomposite = 1;
                /* 第一段只有旧场景压暗, overlay 尚未上屏
                   (FUN_00409bb0 84 段后才预合成+贴): alpha0
                   防目标场景合成里 overlay 半透明 ghost */
                eng->overlay_alpha = 0;
                /* 原版 BG_FADE 两段式第一段 type84 速度档 idx2
                   （FUN_00420690 param6=2），非默认 idx1 */
                start_effect_opt(eng, 84, 1, 0, 2);
            } else {
                start_effect_rect(eng, type, flag, 0, -1, rx, ry, rw, rh);
            }
        }
        break;
    }
    case 129: { /* EFFECT2: slot3 名空 no-op（40a210 查名字，
                   SPRITE 换 surface 不算非空）；非空清名+可见
                   覆盖，surface 保留供 ANIM 复用+两段转场 */
        int rx, ry, rw, rh;
        if (eng->overlay_name[0] == 0)
            break;
        /* 第一段只转 slot3 矩形（FUN_0040a210 7266: dst=src=
           +0x40c, 源面 slot0 BG）；第二段 87 全帧
           （FUN_0040a760 7477 传 BG 全矩形）。矩形取 slot3
           surface 矩形：BG_FADE 后 SPRITE(3) 改坐标/图时原版
           +0x40c 随之更新（FUN_004065d0），可见层 overlay_x/y
           不动，两者不一致时以 slot3 为准。 */
        if (eng->sprites[3].has) {
            rx = eng->sprites[3].dst_x; ry = eng->sprites[3].dst_y;
            rw = eng->sprites[3].img.width;
            rh = eng->sprites[3].img.height;
        } else {
            rx = eng->overlay_x; ry = eng->overlay_y;
            rw = eng->overlay.width; rh = eng->overlay.height;
        }
        eng->has_overlay = 0;
        eng->overlay_name[0] = 0;
        mirror_slot_name(eng, 3, "");
        ogs2_image_free(&eng->overlay);
        eng->pending_precomposite = 0;
        eng->pending_effect_type = 87;
        eng->pending_effect_flag = 1;
        eng->pending_effect_opt3 = 2; /* 原版 EFFECT2 第二段 idx2 */
        eng->pending_rect_x = 0; eng->pending_rect_y = 0;
        eng->pending_rect_w = 0; eng->pending_rect_h = 0;
        start_effect_rect(eng, arg_seq(ev, 0, 0),
                          effect_flag_script(eng, arg_seq(ev, 0, 0),
                                             arg_seq(ev, 1, 0), 0, 0),
                          0, -1, rx, ry, rw, rh);
        break;
    }
    case 243: { /* EFFECT2 slot2 版（FUN_0040a5f0，与 129 同构）：
                   slot2 名空 no-op；非空清名+隐藏 slot2 可见层，
                   surface 保留供 ANIM；第一段 type/flag 只转
                   slot2 矩形，第二段 type87 全帧。高速 skip
                   （flags 0x10）只清名不转场（129 无此分支）。 */
        int rx, ry, rw, rh;
        if (eng->slot2_name[0] == 0)
            break;
        if (eng->sprites[2].has) {
            rx = eng->sprites[2].dst_x; ry = eng->sprites[2].dst_y;
            rw = eng->sprites[2].img.width;
            rh = eng->sprites[2].img.height;
        } else {
            rx = 0; ry = 0; rw = 800; rh = 600;
        }
        eng->slot2_name[0] = 0;
        mirror_slot_name(eng, 2, "");
        eng->sprites[2].visible = 0;
        sprite_clear_disp(&eng->sprites[2]);
        if (eng->skip_mode == 2)
            break;
        eng->pending_effect_type = 87;
        eng->pending_effect_flag = 1;
        eng->pending_effect_opt3 = 2;
        eng->pending_rect_x = 0; eng->pending_rect_y = 0;
        eng->pending_rect_w = 0; eng->pending_rect_h = 0;
        start_effect_rect(eng, arg_seq(ev, 0, 0), arg_seq(ev, 1, 0),
                          0, -1, rx, ry, rw, rh);
        break;
    }
    case 131: { /* CHARA: name,visible=1；同名不重载不更新 visible */
        char buf[64];
        if (!ev->text)
            break;
        if (ev->text_len >= sizeof(buf)) {
            /* 冷门长名：与槽名必异名，原版清 slot1 结构后装载
               失败（FUN_0040a900），S1 镜像不改；旧实现 break
               保留旧脸图。 */
            eng->has_chara = 0;
            eng->chara_name[0] = 0;
            ogs2_image_free(&eng->chara);
            break;
        }
        memcpy(buf, ev->text, ev->text_len);
        buf[ev->text_len] = '\0';
        if (strcmp(buf, eng->chara_name) == 0)
            break; /* 原版同名直接return（40a900 查槽名），不更新visible */
        if (load_image(eng, &eng->chara, ev->text, ev->text_len,
                       eng->chara_name)) {
            mirror_slot_name(eng, 1, eng->chara_name);
            eng->has_chara = 1;
            surface_sync(eng, 1, &eng->chara);
            eng->chara_visible = arg_or(ev, 1, 1) != 0;
        } else {
            eng->has_chara = 0; /* 原版异名先清 slot1 再加载 */
            eng->chara_name[0] = 0;
            ogs2_image_free(&eng->chara);
        }
        break;
    }
    case 132: /* WIN_HIDE: slot1 名非空才撤脸图+清名（原版
                   dispatch 查 this+0x244）；名空 no-op，SPRITE
                   surface 保留供 ANIM，不隐藏对话框 */
        if (eng->chara_name[0]) {
            eng->has_chara = 0;
            eng->chara_name[0] = '\0';
            mirror_slot_name(eng, 1, "");
            ogs2_image_free(&eng->chara);
        }
        break;
    case 86: /* 清 backlog（dispatch 0x56：FUN_00414760 释放
                历史缓冲并清计数/头；同 TITLE 装载时调用） */
        eng->backlog_count = 0;
        eng->backlog_next = 0;
        eng->backlog_page = 0;
        eng->backlog_hover = -1;
        break;
    case 134: /* 清 slot4 名（dispatch 0x86：FUN_00410120(4,0,"")；
                 surface 保留供 ANIM，同 132） */
        eng->slot4_name[0] = '\0';
        mirror_slot_name(eng, 4, "");
        eng->sprites[4].visible = 0;
        sprite_clear_disp(&eng->sprites[4]);
        break;
    case 150: { /* 窗口显隐（FUN_0040aa20）：arg!=0 显示、
                   ==0 隐藏，均走淡变并阻塞 VM（状态0x87） */
        int arg = arg_seq(ev, 0, 0);
        if (arg && !eng->window_visible) {
            eng->window_visible = 1;
            eng->window_hidden = 0;
            window_fade_start(eng, 1, 1);
        } else if (!arg && eng->window_visible) {
            window_fade_start(eng, -1, 1);
        }
        break;
    }
    case 151: /* WIN_CLR: 清文本，不显示窗口；选择呈现中 no-op */
        if (!eng->waiting_choice)
            ogs2_textbox_clear(&eng->box);
        break;
    case 157: { /* BGM_PLAY name,chan,loop,pan,vol,loopPoint（pan 脚本单位，混音器处 x10） */
        int chan = arg_seq(ev, 1, 0);
        play_audio_chan(eng, OGS2_AUDIO_BGM, chan, ev->text, ev->text_len,
                        arg_seq(ev, 2, 1), arg_seq(ev, 4, 0),
                        arg_seq(ev, 3, 0), arg_seq(ev, 5, 0));
        break;
    }
    case 156: { /* BGM_STOP chan：原版 FUN_0040e650 名非空才停+登记空槽(loop=1,pan/vol/lp=0) */
        int chan = arg_seq(ev, 0, 0);
        /* 原版 handler FUN_0040e3f0 先清延迟补播标志（不分通道） */
        eng->deferred_bgm[0][0] = eng->deferred_bgm[1][0] = 0;
        if (chan >= 0 && chan < 2 && eng->audio_name[OGS2_AUDIO_BGM][chan][0]) {
            ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_BGM, chan);
            clear_audio_slot(eng, OGS2_AUDIO_BGM, chan, 1);
        }
        if (chan == 0) eng->bgm_name[0] = 0;
        break;
    }
    case 160: { /* SE_PLAY name,chan,loop,pan,vol,loopPoint（与 BGM 同序，FUN_00407d90->40e6a0/40e7c0 确证） */
        int chan = arg_seq(ev, 1, 0);
        play_audio_chan(eng, OGS2_AUDIO_SE, chan, ev->text, ev->text_len,
                        arg_seq(ev, 2, 0), arg_seq(ev, 4, 0),
                        arg_seq(ev, 3, 0), arg_seq(ev, 5, 0));
        break;
    }
    case 158: { /* SE_STOP chan：原版 FUN_0040e780 恒停+登记空槽 */
        int chan = arg_seq(ev, 0, 0);
        if (se_script_chan(chan))
            ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_SE, chan);
        clear_audio_slot(eng, OGS2_AUDIO_SE, chan, 0); /* loop 亦清 */
        break;
    }
    case 159: /* SE_WAIT chan：点按/skip/播完都停该通道（原版） */
        eng->waiting_se_chan = arg_seq(ev, 0, 0);
        if (eng->skip_mode) { /* 主循环立即完成：停+清槽 */
            if (se_script_chan(eng->waiting_se_chan))
                ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_SE,
                                     eng->waiting_se_chan);
            clear_audio_slot(eng, OGS2_AUDIO_SE,
                             eng->waiting_se_chan, 0);
        } else {
            eng->waiting_se = 1;
        }
        break;
    case 168: case 169: { /* SE_PAN/VOL_FADE（flag4 声像/flag2 音量） */
        int chan = arg_seq(ev, 0, 0), target = arg_seq(ev, 1, 0);
        int is_pan = ev->opcode == 168;
        if (eng->skip_mode) {
            /* skip（&0x11）原版 FUN_0040e720：只登记目标、另一
               字段清零、loop 保留，不调 setter 改可听值 */
            if (chan >= 0 && chan < 5) {
                eng->audio_pan[OGS2_AUDIO_SE][chan] = is_pan ? target : 0;
                eng->audio_vol[OGS2_AUDIO_SE][chan] = is_pan ? 0 : target;
                ogs2_audio_set_chan_slot(eng->audio, OGS2_AUDIO_SE, chan,
                    eng->audio_pan[OGS2_AUDIO_SE][chan],
                    eng->audio_vol[OGS2_AUDIO_SE][chan]);
            }
        } else {
            if (se_script_chan(chan))
                ogs2_audio_fade_chan(eng->audio, OGS2_AUDIO_SE, chan,
                                     is_pan, target,
                                     arg_seq(ev, 2, 1000));
            if (chan >= 0 && chan < 5) {
                if (is_pan) eng->audio_pan[OGS2_AUDIO_SE][chan] = target;
                else eng->audio_vol[OGS2_AUDIO_SE][chan] = target;
            }
        }
        break;
    }
    case 170: /* BGM_PAN_FADE（脚本单位，混音器 x10；槽登记脚本值） */
        ogs2_audio_fade_chan(eng->audio, OGS2_AUDIO_BGM, arg_seq(ev, 0, 0), 1,
                             bgm_pan_x10(arg_seq(ev, 1, 0)), arg_seq(ev, 2, 1000));
        if (arg_seq(ev, 0, 0) >= 0 && arg_seq(ev, 0, 0) < 2)
            eng->audio_pan[OGS2_AUDIO_BGM][arg_seq(ev, 0, 0)] = arg_seq(ev, 1, 0);
        break;
    case 171: /* BGM_VOL_FADE */
        ogs2_audio_fade_chan(eng->audio, OGS2_AUDIO_BGM, arg_seq(ev, 0, 0), 0,
                             arg_seq(ev, 1, 0), arg_seq(ev, 2, 1000));
        if (arg_seq(ev, 0, 0) >= 0 && arg_seq(ev, 0, 0) < 2)
            eng->audio_vol[OGS2_AUDIO_BGM][arg_seq(ev, 0, 0)] = arg_seq(ev, 1, 0);
        break;
    case 163: { /* VOICE_PLAY name,chan,loop,pan,vol,loopPoint（同序） */
        play_audio_chan(eng, OGS2_AUDIO_VOICE, arg_seq(ev, 1, 0),
                        ev->text, ev->text_len, arg_seq(ev, 2, 0),
                        arg_seq(ev, 4, 0), arg_seq(ev, 3, 0),
                        arg_seq(ev, 5, 0));
        break;
    }
    case 162: /* VOICE_WAIT chan */
        eng->waiting_se_chan = arg_seq(ev, 0, 0);
        if (eng->skip_mode) {
            ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_VOICE, eng->waiting_se_chan);
            clear_audio_slot(eng, OGS2_AUDIO_VOICE,
                             eng->waiting_se_chan, 0);
        } else { eng->waiting_se = 1; eng->waiting_voice = 1; }
        break;
    case 161: { /* VOICE_STOP chan：原版 FUN_0040ea40 登记空槽+停 */
        int chan = arg_seq(ev, 0, 0);
        ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_VOICE, chan);
        clear_audio_slot(eng, OGS2_AUDIO_VOICE, chan, 0);
        break;
    }
    case 180: case 181:
        /* VOICE 淡变原版 bug 双重：handler FUN_00408130 误判 0xa8，
           180/181 都走 flag2 音量分支；更新 FUN_0040eb90 语音槽
           又调用 SE 音量 setter。净效果=SE 同索引通道音量淡变，
           槽登记落在语音槽。照抄不修正。 */
        if (eng->skip_mode) {
            /* skip 分支 FUN_0040e990 同 bug：恒 pan=0/vol=目标
               登记语音槽，不改可听值 */
            int chan = arg_seq(ev, 0, 0);
            if (chan >= 0 && chan < 5) {
                eng->audio_pan[OGS2_AUDIO_VOICE][chan] = 0;
                eng->audio_vol[OGS2_AUDIO_VOICE][chan] = arg_seq(ev, 1, 0);
                ogs2_audio_set_chan_slot(eng->audio, OGS2_AUDIO_VOICE,
                    chan, 0, arg_seq(ev, 1, 0));
            }
        } else {
            if (se_script_chan(arg_seq(ev, 0, 0)))
                ogs2_audio_fade_chan(eng->audio, OGS2_AUDIO_SE,
                                     arg_seq(ev, 0, 0), 0,
                                     arg_seq(ev, 1, 0),
                                     arg_seq(ev, 2, 1000));
            if (arg_seq(ev, 0, 0) >= 0 && arg_seq(ev, 0, 0) < 5)
                eng->audio_vol[OGS2_AUDIO_VOICE][arg_seq(ev, 0, 0)] =
                    arg_seq(ev, 1, 0);
        }
        break;
    case 172: /* MENU_INIT: flags，清旧 chip；不清图集（原版） */
        {   /* 记录 INIT 位置：菜单等待中存档回退此处重新收集
               chip（原版结构体无菜单状态，同选择肢回退策略） */
            ogs2_vm_frame_state fr[OGS2_VM_STATE_FRAMES];
            uint32_t fc = 0;
            if (ogs2_vm_export_state(eng->vm, NULL, NULL, NULL, fr,
                                     &fc) == OGS2_OK && fc > 0 &&
                fr[fc - 1].ip > 0) {
                eng->menu_init_ip = fr[fc - 1].ip - 1;
                snprintf(eng->menu_init_script,
                         sizeof(eng->menu_init_script), "%s",
                         fr[fc - 1].name);
            }
        }
        eng->menu_flags = arg_or(ev, 0, 0);
        eng->chip_count = 0;
        eng->menu_visible = 0;
        /* hover/cursor 保留（二次 MENU_INIT 不清，MENU_FREE 才清） */
        eng->menu_default_desc_len = 0;
        eng->pending_menu_hover0 = 0;
        eng->thumb_count = 0;
        break;
    case 175: { /* MENU_BG: 只装按钮图集，不显示；失败不写 has/name */
        ogs2_image img;
        char name[64];
        memset(&img, 0, sizeof(img));
        if (load_image(eng, &img, ev->text, ev->text_len, name)) {
            ogs2_image_free(&eng->menu_atlas);
            eng->menu_atlas = img;
            snprintf(eng->menu_atlas_name,
                     sizeof(eng->menu_atlas_name), "%s", name);
            eng->has_menu_atlas = 1;
        }
        break;
    }
    case 176: { /* MENU 色键点 x,y（FUN_00406c90/42b970）：图集
                   该点像素设为色键，影响色键绘制与命中。原版
                   边界 <= 宽高疑似越界一像素，移植只取图内点。 */
        int kx = arg_seq(ev, 0, 0), ky = arg_seq(ev, 1, 0);
        if (eng->has_menu_atlas && kx >= 0 && ky >= 0 &&
            kx < eng->menu_atlas.width && ky < eng->menu_atlas.height)
            eng->menu_atlas.colorkey =
                eng->menu_atlas.px[ky * eng->menu_atlas.width + kx];
        break;
    }
    case 177: { /* MENU_BTN: N,x,y,w,h,(srcX,srcY)*N,标签,[说明文] */
        chip *c;
        int n = ev->args[0], i;
        if (n < 0 || n > 10)
            break; /* 原版 FUN_00406d20 越界不登记不占索引 */
        if (eng->chip_count >= MAX_CHIPS || ev->arg_count < 5)
            break;
        c = &eng->chips[eng->chip_count];
        memset(c, 0, sizeof(*c));
        /* N 不在 [1,3] 为死 chip 占位：登记但不画不命中 */
        c->dead = n < 1 || n > 3;
        c->states = n;
        c->x = ev->args[1];
        c->y = ev->args[2];
        c->w = ev->args[3];
        c->h = ev->args[4];
        for (i = 0; i < n && i < 10; i++) {
            c->src_x[i] = ev->arg_count > (uint32_t)(5 + i * 2)
                              ? ev->args[5 + i * 2] : 0;
            c->src_y[i] = ev->arg_count > (uint32_t)(6 + i * 2)
                              ? ev->args[6 + i * 2] : 0;
        }
        if (ev->text) { /* 标签截断不丢弃 */
            size_t ln = ev->text_len < sizeof(c->label) - 1
                            ? ev->text_len : sizeof(c->label) - 1;
            memcpy(c->label, ev->text, ln);
            c->label[ln] = '\0';
        }
        c->desc_len = ev->aux
            ? (ev->aux_len < sizeof(c->desc_buf) - 1
                   ? ev->aux_len : sizeof(c->desc_buf) - 1)
            : 0; /* 说明文截断 */
        if (c->desc_len) {
            memcpy(c->desc_buf, ev->aux, c->desc_len);
            c->desc_buf[c->desc_len] = '\0';
            c->desc = (const uint8_t *)c->desc_buf;
        } else c->desc = NULL;
        eng->chip_count++;
        break;
    }
    case 173: { /* MENU_FREE: 抑制位 0x01000000 不初绘 chip（per-chip drawn） */
        int i;
        eng->menu_cursor = 0;   /* 清 cursor/hover/prev-hover */
        eng->hover_chip = -1;
        eng->menu_desc_suppressed = 0;
        eng->pending_menu_hover0 = 0;
        eng->menu_visible = 1;
        for (i = 0; i < eng->chip_count; i++)
            eng->chips[i].drawn =
                !(eng->menu_flags & 0x01000000) && !eng->chips[i].dead;
        break;
    }
    case 174: /* MENU_RUN: type,flag,opt2,opt3；转场期不接受点选。
                   dispatch 同 EFFECT handler FUN_004075e0，
                   flag 归一化/强制同 126。 */
        start_effect_opt(eng, arg_seq(ev, 0, 0),
                         effect_flag_script(eng, arg_seq(ev, 0, 0),
                                            arg_seq(ev, 1, 0), 1, 0),
                         arg_seq(ev, 2, 0),
                         (ev->arg_present & 8) ? ev->args[3] : -1);
        eng->menu_visible = 1;
        eng->waiting_menu = 1;
        eng->menu_desc_suppressed = 0; /* RUN 入口画默认说明文 */
        if (!(eng->menu_flags & 0x01000000)) {
            int i;
            for (i = 0; i < eng->chip_count; i++)
                if (!eng->chips[i].dead)
                    eng->chips[i].drawn = 1;
        }
        /* flags0x100000+字节6：转场后 hover=0 */
        eng->pending_menu_hover0 =
            (eng->menu_flags & 0x100000) && eng->settings.switches[3];
        if (eng->pending_menu_hover0 && eng->effect_type < 0 &&
            eng->chip_count > 0) {
            eng->hover_chip = 0;
            eng->menu_cursor = 0;
            eng->menu_desc_suppressed = 0;
            eng->chips[0].drawn = !eng->chips[0].dead;
            eng->pending_menu_hover0 = 0;
        }
        break;
    case 179: /* 默认说明文（无 hover 说明时显示，flags0x1000 门控绘制） */
        if (ev->text) {
            size_t ln = ev->text_len < sizeof(eng->menu_default_desc) - 1
                            ? ev->text_len
                            : sizeof(eng->menu_default_desc) - 1;
            memcpy(eng->menu_default_desc, ev->text, ln);
            eng->menu_default_desc[ln] = '\0';
            eng->menu_default_desc_len = ln;
        }
        break;
    case 207: /* 存档系统画面（FUN_004182e0 SYSG100，与 208 读档
                 SYSG101 同画面 save_mode=1） */
        open_title_a(eng, 1);
        break;
    case 208: /* TITLE_A 读档（脚本入口恒读档，清残留 save_mode） */
        open_title_a(eng, 0);
        break;
    case 209: /* SYSG400 鉴赏（FUN_0041cec0 初始化，同窗口按钮4） */
        sysg400_open_ex(eng, 0);
        break;
    case 210: /* TITLE_B 设置 */
        open_title_b(eng);
        break;
    case 211: /* SYSG500 退出确认框（FUN_0041a240，状态 0xe3；
                 缺图时 open_confirm 返回 -1 不进入，同原版
                 载图失败不进入，脚本继续） */
        open_confirm(eng, 2);
        break;
    case 212: { /* BOOK_SEL: V[52]=0 六书，!=0 一书；结果写 V[51] */
        int32_t mode = 0;
        int i;
        eng->menu_visible = 0;
        eng->window_visible = 0;
        ogs2_vm_get_var(eng->vm, 4, 52, &mode);
        eng->book_chips = mode == 0 ? 6 : 1;
        /* sprites/overlay 不泄漏进 BOOK 画面 */
        for (i = 0; i < 8; i++) eng->sprites[i].visible = 0;
        eng->has_chara = 0;
        eng->chara_name[0] = 0;
        ogs2_image_free(&eng->chara);
        /* 原版入口先清 slot0（递归 slot2/3）与 slot1 槽名+
           S 镜像（FUN_0041dd60 调 FUN_00410120(0/1,0,"")），
           再载 SYSG610/600；旧实现保留 bg/overlay 名，BOOK 后
           EFFECT2 误触发、存档图层名与原版不符。surface 保留。 */
        eng->bg_name[0] = 0;
        mirror_slot_name(eng, 0, "");
        eng->slot2_name[0] = 0;
        mirror_slot_name(eng, 2, "");
        eng->has_overlay = 0;
        eng->overlay_name[0] = 0;
        mirror_slot_name(eng, 3, "");
        ogs2_image_free(&eng->overlay);
        mirror_slot_name(eng, 1, "");
        /* BOOK 不清 chip_count（脚本 chip 保留，menu_visible=0 门控）；
           载图成功才提交 has 与清 thumb。任一失败原版不进入
           BOOK、VM 继续（FUN_0041dd60 return 0），旧实现降级
           进入等待点选。 */
        {
            ogs2_image img_bg, img_atlas;
            int ok_bg, ok_atlas;
            memset(&img_bg, 0, sizeof(img_bg));
            memset(&img_atlas, 0, sizeof(img_atlas));
            ok_bg = load_image(eng, &img_bg,
                               (const uint8_t *)SYSG_BOOK_BG, 7, NULL);
            ok_atlas = load_image(eng, &img_atlas,
                                  (const uint8_t *)SYSG_BOOK_ATLAS, 7,
                                  NULL);
            if (ok_bg) {
                ogs2_image_free(&eng->title_bg);
                eng->title_bg = img_bg;
                eng->has_title_bg = 1;
            }
            if (ok_atlas) {
                ogs2_image_free(&eng->book_atlas);
                eng->book_atlas = img_atlas;
                eng->has_book_atlas = 1;
            }
            if (ok_bg && ok_atlas)
                eng->thumb_count = 0;
            else if (ok_bg || ok_atlas)
                break; /* 单图失败按原版不进入；双图皆缺为部分
                          pak（仅 SCR）降级进入保脚本遍历 */
        }
        eng->book_hover = -1;
        eng->book_cursor = 0;
        eng->win_btn_hover = 0;
        eng->book_retained = 0;
        eng->book_fade_until = 0;
        for (i = 0; i < 6; i++) {
            int k;
            eng->book_alpha[i] = eng->book_desc_alpha[i] = 0;
            eng->book_pulse[i] = eng->book_glow_alpha[i] = 0;
            eng->book_pulse_dir[i] = 4;
            eng->book_frame[i] = 0;
            eng->book_wander[i][0] = eng->book_wander[i][1] = 0;
            for (k = 0; k < 16; k++) {
                eng->book_part[i][k].state = -2;
                eng->book_part[i][k].alpha = 0;
                eng->book_part[i][k].draw_alpha = 0;
            }
        }
        eng->book_accum_ms = 0;
        if (!eng->book_rng)
            eng->book_rng = 0x2545F491u;
        book_glow_gen(eng); /* 光晕面生成一次缓存 */
        eng->waiting_book = 1;
        start_effect(eng, 18, 0); /* 入场 effect18，转场期不输入 */
        break;
    }
    case 245: /* THUMB x,y,w,h,srcX,srcY：菜单图集贴场景，登记合成 */
        if (!(eng->menu_flags & 0x01000000) &&
            eng->thumb_count < 64) {
            int ti = eng->thumb_count++;
            eng->thumbs[ti].x = arg_seq(ev, 0, 0);
            eng->thumbs[ti].y = arg_seq(ev, 1, 0);
            eng->thumbs[ti].w = arg_seq(ev, 2, 0);
            eng->thumbs[ti].h = arg_seq(ev, 3, 0);
            eng->thumbs[ti].sx = arg_seq(ev, 4, 0);
            eng->thumbs[ti].sy = arg_seq(ev, 5, 0);
        }
        break;
    case 186: /* MOVIE 实为 BG 平移 x0,y0,dx,dy,x1,y1,clickSkip */
        eng->window_visible = 0;
        if (eng->skip_mode == 2)
            break;
        eng->movie_dx = arg_seq(ev, 2, 0);
        eng->movie_dy = arg_seq(ev, 3, 0);
        /* x1/y1 原版 <<16 后 finish 读 short（FUN_0040b130），
           冷门大坐标按 int16 截断登记 */
        eng->movie_x1 = (int16_t)arg_seq(ev, 4, 0);
        eng->movie_y1 = (int16_t)arg_seq(ev, 5, 0);
        eng->movie_click_skip = arg_seq(ev, 6, 0);
        if (eng->skip_mode) {
            movie_finish(eng);
        } else {
            /* dx=dy=0 原版照常阻塞（FUN_0040afa0 无轴到达永不
               结束），clickSkip 点按才 finish；旧实现立即结束。 */
            eng->bg_src_x = (int16_t)arg_seq(ev, 0, 0);
            eng->bg_src_y = (int16_t)arg_seq(ev, 1, 0);
            eng->movie_x_fp =
                (int32_t)((uint32_t)(uint16_t)eng->bg_src_x << 16);
            eng->movie_y_fp =
                (int32_t)((uint32_t)(uint16_t)eng->bg_src_y << 16);
            eng->movie_active = 1;
            eng->movie_accum_ms = 0;
        }
        break;
    default:
        break;
    }
}

/* MSG 分页：满 4 行（含名字行，正文 3 行）等待，清屏继续下一页。
   布局与 draw_text_run 同规则：21 全角/行、禁则不落行首。 */
static size_t msg_stream1_len(const ogs2_engine *eng)
{
    size_t i;
    if (!eng->box.text)
        return 0;
    for (i = 0; i + 1 < eng->box.text_len; i++)
        if (eng->box.text[i] == '#' && eng->box.text[i + 1] == 'B')
            return i;
    return eng->box.text_len;
}
static size_t msg_display_total1(const ogs2_engine *eng)
{
    size_t pos = 0, count = 0, len = msg_stream1_len(eng);
    while (pos < len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
                                             eng->box.text + pos,
                                             len - pos, &adv);
        pos += adv ? adv : 1;
        if (pos < len && ogs2_text_is_control(key, eng->box.text[pos])) {
            pos++;
            continue;
        }
        count++;
    }
    return count;
}
/* #B 雙流（原版 FUN_00413170 雙緩衝 + FUN_00413620 每 tick
   雙流各進一字）：第一流=首個 #B 之前，第二流=最後一個 #B
   之後（再次 #B 覆蓋第二流，中段丟棄）。shown_chars 為並行
   tick 計數，shown1=min(shown,total1)、shown2=min(shown,total2)；
   total_chars=max(total1,total2)。 */
static size_t msg_b_last(const ogs2_engine *eng)
{
    size_t i, last;
    if (!eng->box.text)
        return 0;
    last = eng->box.text_len;
    for (i = 0; i + 1 < eng->box.text_len; i++)
        if (eng->box.text[i] == '#' && eng->box.text[i + 1] == 'B')
            last = i;
    return last;
}
static size_t msg_display_count_range(const ogs2_engine *eng,
                                      size_t from, size_t to)
{
    size_t pos = from, count = 0;
    if (!eng->box.text || to > eng->box.text_len)
        return 0;
    while (pos < to) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
                                             eng->box.text + pos,
                                             to - pos, &adv);
        pos += adv ? adv : 1;
        if (pos < to && ogs2_text_is_control(key, eng->box.text[pos])) {
            pos++;
            continue;
        }
        count++;
    }
    return count;
}
static void msg_stream_totals(const ogs2_engine *eng,
                              size_t *t1, size_t *t2)
{
    size_t first = msg_stream1_len(eng), last = msg_b_last(eng);
    *t1 = msg_display_count_range(eng, 0, first);
    *t2 = last < eng->box.text_len
              ? msg_display_count_range(eng, last + 2,
                                        eng->box.text_len)
              : 0;
}
static void msg_recompute_total(ogs2_engine *eng)
{
    size_t t1, t2;
    msg_stream_totals(eng, &t1, &t2);
    eng->box.total_chars = t1 > t2 ? t1 : t2;
}
static size_t msg_page_compute(ogs2_engine *eng, size_t start)
{
    size_t pos = 0, count = 0, len = msg_stream1_len(eng);
    int units = 0, cy = 0; /* 行寬單位：半角1/全角2（原版字節計數） */
    int max_lines = eng->box.name ? 3 : 4;
    while (pos < len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
                                             eng->box.text + pos,
                                             len - pos, &adv);
        pos += adv ? adv : 1;
        if (pos < len && ogs2_text_is_control(key, eng->box.text[pos])) {
            pos++;
            continue;
        }
        if (count < start) {
            count++;
            continue;
        }
        if (key == '\n') {
            count++;
            units = 0;
            cy++;
            if (cy >= max_lines)
                return count;
            continue;
        }
        if (key == '\r') {
            count++;
            continue;
        }
        {
            int half = key < 0x80;
            if (units >= 41 &&
                !(units < 43 &&
                  (half ||
                   ogs2_text_is_kinsoku(eng->settings.encoding, key)))) {
                units = 0;
                cy++;
                if (cy >= max_lines)
                    return count; /* 本字起新页 */
            }
            units += half ? 1 : 2;
            count++;
        }
    }
    return count;
}
static void msg_page_setup(ogs2_engine *eng)
{
    eng->msg_page_start = 0;
    eng->msg_page_end = msg_page_compute(eng, 0);
}
static int msg_page_is_last(ogs2_engine *eng)
{
    return eng->msg_page_end >= msg_display_total1(eng);
}
static size_t msg_page_target(ogs2_engine *eng)
{
    return msg_page_is_last(eng) ? eng->box.total_chars
                                 : eng->msg_page_end;
}
static void msg_complete_page(ogs2_engine *eng)
{
    eng->box.shown_chars = msg_page_target(eng);
    eng->box.base_chars = eng->box.shown_chars;
    eng->box.elapsed_ms = 0;
    eng->frame_dirty = 1;
}
static int msg_advance_page(ogs2_engine *eng)
{
    if (msg_page_is_last(eng))
        return 0;
    eng->msg_page_start = eng->msg_page_end;
    eng->msg_page_end = msg_page_compute(eng, eng->msg_page_start);
    eng->box.base_chars = eng->msg_page_start;
    eng->box.elapsed_ms = 0;
    eng->box.shown_chars = eng->msg_page_start;
    ogs2_textbox_update(&eng->box, 0, text_speed_ms(&eng->settings));
    if (eng->box.shown_chars > msg_page_target(eng))
        eng->box.shown_chars = msg_page_target(eng);
    eng->msg_auto_ms = 0;
    eng->frame_dirty = 1;
    return 1;
}

/* ---------- backlog（伪C FUN_00414790 加条/414860 去重/409860 MSG
   预处理 413170+4133c0/40d1d0 进入/40d500 命中重播/40d680/6e0
   逐条滚动/40d7d0 条目绘制）---------- */
/* age 0=最新条；返回槽下标，越界 -1。 */
static int backlog_at(const ogs2_engine *eng, int age)
{
    int slot;
    if (age < 0 || age >= eng->backlog_count)
        return -1;
    slot = (eng->backlog_next - 1 - age) % 200;
    if (slot < 0)
        slot += 200;
    return slot;
}
/* 当前页第 index 条（0 上=最旧，2 下=最新）：age=page+2-index。 */
static int backlog_shown(const ogs2_engine *eng, int index)
{
    if (index < 0 || index > 2)
        return -1;
    return backlog_at(eng, eng->backlog_page + 2 - index);
}
/* MSG 预处理（原版 FUN_00413170 双缓冲 + FUN_004133c0 拼接）：
   #B 切第二流（再次 #B 覆盖第二流），拼接分隔串 DAT_0045fb48
   （exe .data 实读为 "\n"，确证）；#N/#M 展开名字输入名；#D/#S 原版消费脚本
   后续节点求值（全角数字/字符串），本游戏不用且 VM 事件无此
   操作数，展开为空并标注；其余 #X 原样保留（#F 绘制时剥）。
   结果截断 383B+NUL（原版 strncpy 0x180）。 */
static void backlog_preprocess(ogs2_engine *eng, const uint8_t *text,
                               size_t len, char out[384])
{
    char buf1[512], buf2[512];
    size_t n1 = 0, n2 = 0, i = 0, o = 0;
    int second = 0;
    buf1[0] = buf2[0] = '\0';
    while (i < len) {
        char *dst = second ? buf2 : buf1;
        size_t *dn = second ? &n2 : &n1;
        if (text[i] == '#' && i + 1 < len &&
            (text[i + 1] == 'B' || text[i + 1] == 'N' ||
             text[i + 1] == 'M' || text[i + 1] == 'D' ||
             text[i + 1] == 'S')) {
            char code = (char)text[i + 1];
            i += 2;
            if (code == 'B') {
                second = 1;
                n2 = 0;
                buf2[0] = '\0';
            } else if (code == 'N' || code == 'M') {
                const char *nm = code == 'N' ? eng->player_name_n
                                             : eng->player_name_m;
                size_t nl = strlen(nm);
                if (*dn + nl < 511) {
                    memcpy(dst + *dn, nm, nl);
                    *dn += nl;
                    dst[*dn] = '\0';
                }
            }
            /* #D/#S：无操作数来源，展开为空（见上注） */
            continue;
        }
        if (*dn < 511) {
            dst[*dn] = (char)text[i];
            (*dn)++;
            dst[*dn] = '\0';
        }
        i++;
    }
    {
        size_t k;
        for (k = 0; k < n1 && o < 383; k++)
            out[o++] = buf1[k];
        if (n2 > 0 && o < 383)
            out[o++] = '\n'; /* DAT_0045fb48="\n" 确证 */
        for (k = 0; k < n2 && o < 383; k++)
            out[o++] = buf2[k];
        out[o] = '\0';
    }
}
static int backlog_add(ogs2_engine *eng, const uint8_t *text, size_t len,
                        const uint8_t *voice, size_t voice_len,
                        int32_t text_idx, int32_t voice_idx)
{
    char processed[384];
    int slot;
    backlog_preprocess(eng, text, len, processed);
    if (eng->backlog_dedup_next) {
        /* 读档首条去重：与最新条文本+文本索引都同则不加（414860） */
        int last = backlog_at(eng, 0);
        eng->backlog_dedup_next = 0;
        if (last >= 0 && eng->backlog[last].text_idx == text_idx &&
            strncmp(eng->backlog[last].text, processed, 384) == 0)
            return -1;
    }
    slot = eng->backlog_next;
    memset(&eng->backlog[slot], 0, sizeof(eng->backlog[slot]));
    memcpy(eng->backlog[slot].text, processed, strlen(processed) + 1);
    if (voice && voice_len > 0) {
        size_t vl = voice_len < 31 ? voice_len : 31;
        memcpy(eng->backlog[slot].voice, voice, vl);
        eng->backlog[slot].voice[vl] = '\0';
    }
    eng->backlog[slot].text_idx = text_idx;
    eng->backlog[slot].voice_idx = voice_idx;
    eng->backlog_next = (slot + 1) % 200;
    if (eng->backlog_count < 200)
        eng->backlog_count++;
    return slot;
}
/* 进入 backlog（原版 FUN_0040d1d0：条数>=2 才进，页偏移清零，
   EV 标志决定条目 x）。成功返回 1。 */
static int backlog_open(ogs2_engine *eng)
{
    if (eng->backlog_count < 2)
        return 0;
    eng->backlog_active = 1;
    eng->backlog_page = 0;
    eng->backlog_hover = -1;
    eng->backlog_drag = 0; eng->backlog_drag_y = 0;
    eng->backlog_drag_page = 0;
    eng->backlog_hold_dir = 0; eng->backlog_tap_suppress = 0;
    eng->backlog_arrow_state[0] = eng->backlog_arrow_state[1] = 0;
    eng->backlog_ev = ogs2_engine_msg_text_x(eng) == TEXT_X_EV;
    eng->win_btn_hover = 0;
    eng->win_btn_state[3] = 2; /* 保持到 backlog 退出 */
    eng->frame_dirty = 1;
    return 1;
}
static void backlog_close(ogs2_engine *eng)
{
    eng->backlog_active = 0;
    eng->backlog_hover = -1;
    eng->backlog_drag = 0; eng->backlog_drag_y = 0;
    eng->backlog_drag_page = 0;
    eng->backlog_hold_dir = 0; eng->backlog_tap_suppress = 0;
    eng->backlog_arrow_state[0] = eng->backlog_arrow_state[1] = 0;
    eng->win_btn_hover = 0;
    eng->win_btn_state[3] = 0;
    eng->frame_dirty = 1;
}
/* 逐条滚动：dir<0 向旧（原版 40d680，count<3 或已最旧不动），
   dir>0 向新（40d6e0，最新处不动不退出）。 */
static void backlog_scroll(ogs2_engine *eng, int dir)
{
    if (eng->backlog_count < 3)
        return;
    if (dir < 0 && eng->backlog_page < eng->backlog_count - 3) {
        eng->backlog_page++;
        eng->backlog_hover = -1;
        eng->frame_dirty = 1;
    } else if (dir > 0 && eng->backlog_page > 0) {
        eng->backlog_page--;
        eng->backlog_hover = -1;
        eng->frame_dirty = 1;
    }
}

static int backlog_arrow_can(const ogs2_engine *eng, int dir)
{
    if (eng->backlog_count < 3)
        return 0;
    return dir < 0 ? eng->backlog_page < eng->backlog_count - 3
                   : eng->backlog_page > 0;
}
/* 箭头按住重复（FUN_0040c970）：点击边沿先滚一格、重复延迟
   10 帧，之后间隔 10,9,8,...,2,2 加速；按住重复期箭头
   状态 2（src x=34）。不可滚/移出清状态并重置间隔。 */
static void backlog_hold_step(ogs2_engine *eng, uint32_t dt_ms)
{
    if (!eng->backlog_active || !eng->backlog_hold_dir)
        return;
    eng->backlog_hold_accum_ms += (int)dt_ms;
    if (eng->backlog_hold_accum_ms > 270)
        eng->backlog_hold_accum_ms = 270;
    while (eng->backlog_hold_accum_ms >= 20) {
        eng->backlog_hold_accum_ms -= 20;
        if (!backlog_arrow_can(eng, eng->backlog_hold_dir)) {
            eng->backlog_hold_dir = 0;
            eng->backlog_arrow_state[0] = eng->backlog_arrow_state[1] = 0;
            eng->backlog_hover = -1;
            eng->frame_dirty = 1;
            return;
        }
        eng->backlog_arrow_state[eng->backlog_hold_dir < 0 ? 0 : 1] = 2;
        if (--eng->backlog_hold_countdown <= 0) {
            backlog_scroll(eng, eng->backlog_hold_dir);
            if (eng->backlog_hold_interval > 2)
                eng->backlog_hold_interval--;
            eng->backlog_hold_countdown = eng->backlog_hold_interval;
            eng->backlog_hover = eng->backlog_hold_dir < 0 ? 3 : 4;
            eng->frame_dirty = 1;
        }
    }
}

/* MSG 推进完成：此刻才标记已读（原版 FUN_00413cd0 在推进路径，
   到达不标记；高速 skip 到达即完成，见 MSG 处理）。 */
static void msg_finish(ogs2_engine *eng)
{
    read_mark(eng, eng->msg_text_index);
    eng->waiting_msg = 0;
    ogs2_audio_stop(eng->audio, OGS2_AUDIO_VOICE, 0);
}

/* 即时写 System.sav（G/config/settings/title_page 全量）。
   原版普通存档/快存同时写 System（FUN_0040f230 flag=1 ->
   FUN_00416b60），退出写 config+G（FUN_00425790）；杀进程
   不丢已存档时刻的 G/settings。成功返回 1。 */
static int write_system_now(ogs2_engine *eng)
{
    size_t size = 0;
    uint8_t *buf;
    int ok = 0;
    if (!eng->system_write_cb ||
        ogs2_engine_system_save(eng, NULL, 0, &size) != OGS2_OK)
        return 0;
    buf = (uint8_t *)malloc(size);
    if (!buf)
        return 0;
    if (ogs2_engine_system_save(eng, buf, size, &size) == OGS2_OK)
        ok = eng->system_write_cb(eng->save_user, buf, size) != 0;
    free(buf);
    return ok;
}

void ogs2_engine_update(ogs2_engine *eng, uint32_t dt_ms)
{
    int steps;
    if (!eng)
        return;
    eng->elapsed_ms += dt_ms;
    top_update(eng, dt_ms); /* 顶部菜单按下态 8 帧后执行 */
    { /* 等待光标动画：原版 FUN_00411fa0 每 6 tick（50fps 下
         120ms）换一帧共 4 帧。只在帧号变化时脏标记；旧实现
         合成时无条件 frame_dirty=1，静止等待也每帧全屏重合成
         +壳层重绘，是闪屏/费电根因之一。 */
        int waiting_done = eng->waiting_msg && !eng->window_hidden &&
            !eng->backlog_active && !eng->auto_mode && !eng->skip_mode &&
            !eng->ctrl_skip && !eng->force_unread &&
            eng->msg_opcode != 104 &&
            !eng->waiting_title && !eng->waiting_book &&
            !eng->book_retained && !eng->waiting_menu &&
            eng->box.shown_chars >= msg_page_target(eng);
        int f;
        if (waiting_done)
            eng->cursor_ms += dt_ms;
        else
            eng->cursor_ms = 0;
        f = (int)((eng->cursor_ms / 120) % 4);
        if (f != eng->cursor_frame) {
            eng->cursor_frame = f;
            if (waiting_done && eng->window_visible)
                eng->frame_dirty = 1;
        }
    }
    { /* G70/G100 新置位才立即落盘 System.sav（G100 防杀进程后
         重走首运行 OP；G70 落盘值下次启动读入后会被清零重播
         logo，见 system_load_clear_logo_flags）。清位（重播 logo
         清 G70、读入清 G70..79）只同步位图不写盘，避免连写：
         读入后首帧、清位后首帧都不应触发一次无谓落盘。 */
        int32_t g70 = 0, g100 = 0;
        int flags;
        ogs2_vm_get_var(eng->vm, 8, 70, &g70);
        ogs2_vm_get_var(eng->vm, 8, 100, &g100);
        flags = (g70 ? 1 : 0) | (g100 ? 2 : 0);
        if ((flags & ~eng->sys_flags_saved) && eng->system_write_cb) {
            if (write_system_now(eng))
                eng->sys_flags_saved = flags;
        } else if (!(flags & ~eng->sys_flags_saved)) {
            eng->sys_flags_saved = flags; /* 仅清位：同步，不写盘 */
        }
    }
    if (eng->title_save_stay_until &&
        eng->elapsed_ms >= eng->title_save_stay_until) {
        eng->title_save_stay_until = 0;
        close_title_transition(eng);
    }
    if (eng->book_fade_until && eng->elapsed_ms >= eng->book_fade_until) {
        eng->book_fade_until = 0;
        ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_BGM, 0);
        eng->bgm_name[0] = 0;
    }
    if (eng->win_btn_cooldown_until &&
        eng->elapsed_ms >= eng->win_btn_cooldown_until) {
        eng->win_btn_cooldown_until = 0;
        if (eng->win_btn_state[5] == 2) eng->win_btn_state[5] = 0;
        if (eng->win_btn_state[6] == 2) eng->win_btn_state[6] = 0;
        /* 冷却到期按最近指针重算悬停（原版逐帧 hit test，
           冷却期移开不粘死、仍停原处恢复悬停态） */
        if (eng->ptr_valid && !eng->waiting_title && !eng->confirm_kind &&
            !eng->waiting_book && !eng->backlog_active &&
            !eng->sysg400_active && !eng->window_hidden) {
            int btn = win_btn_hit(eng, eng->ptr_x, eng->ptr_y);
            if (btn && !win_btn_enabled(eng, btn))
                btn = 0;
            eng->win_btn_hover = btn;
        } else {
            eng->win_btn_hover = 0;
        }
        eng->frame_dirty = 1;
    }
    if (eng->done)
        return;
    if (eng->onkey_active && eng->onkey_kind == 1 &&
        onkey_can_trigger(eng) &&
        eng->elapsed_ms - eng->onkey_start_ms >= eng->onkey_arg) {
        eng->onkey_active = 0;
        clear_onkey_blocking(eng);
        ogs2_vm_jump_label(eng->vm, (const uint8_t *)eng->onkey_label,
                           strlen(eng->onkey_label));
    }
    if (eng->onkey_active && eng->onkey_kind == 2 &&
        onkey_can_trigger(eng) &&
        eng->elapsed_ms - eng->onkey_idle_ms >= eng->onkey_arg) {
        eng->onkey_active = 0;
        clear_onkey_blocking(eng);
        ogs2_vm_jump_label(eng->vm, (const uint8_t *)eng->onkey_label,
                           strlen(eng->onkey_label));
    }
    /* 系统画面冻结其余 update：TITLE_A/B、SYSG400、backlog 期间
       MSG/auto/转场/动画/VM 全部停住，关闭后恢复。BOOK 只跑自身动画。 */
    if (eng->window_fade_dir && !eng->waiting_title &&
        !eng->confirm_kind && !eng->backlog_active &&
        !eng->sysg400_active) {
        window_fade_step(eng, dt_ms);
        if (eng->window_fade_block && eng->window_fade_dir)
            return; /* 淡变阻塞 VM/逐字（原版状态0x87） */
    }
    if (eng->sysg400_active) {
        /* 进出 effect18 转场 + 说明条/脉冲动画（20ms 步进）；
           其余 update 冻结。转场期不输入（tap/hover/cancel 门控）。 */
        if (eng->effect_type >= 0) {
            eng->effect_accum_ms =
                accum_add_cap(eng->effect_accum_ms, dt_ms, 275);
            /* 债务 cap, 见下 */
            if (eng->effect_accum_ms >= 25) { /* 每 update 一步 */
                eng->effect_accum_ms -= 25;
                eng->effect_progress += eng->effect_step;
                eng->frame_dirty = 1; /* 无步进不重合成/present */
            }
            if (eng->effect_progress >= 256) {
                eng->effect_type = -1;
                eng->effect_progress = 0;
                eng->frame_dirty = 1;
            }
        } else {
            /* cap 270 同 anim/flicker: 大 dt 不让 while 连步
               无界追赶, 余数 <20 留待后续 update */
            eng->sysg_accum_ms =
                accum_add_cap(eng->sysg_accum_ms, dt_ms, 270);
            while (eng->sysg_accum_ms >= 20) {
                eng->sysg_accum_ms -= 20;
                sysg400_step(eng);
            }
        }
        return;
    }
    if (eng->backlog_active && eng->msg_auto_armed)
        /* 原版 auto 定时是 timeGetTime 墙钟（FUN_004041a0 case
           0x6c/0x6d：start=0x393ac、need=0x393b0），backlog
           处理 FUN_0040c970 在 MSG switch 前 return 冻结画面，
           但不重置时间戳：backlog 里待的时间计入 auto 等待，
           待久了退出即推进。定时未启动（等语音）则不计，退出后
           语音已完才起表。 */
        eng->msg_auto_ms += (int32_t)dt_ms;
    if (eng->backlog_active)
        backlog_hold_step(eng, dt_ms);
    if (eng->waiting_title == 2 && !eng->confirm_kind &&
        eng->effect_type < 0)
        slider_hold_step(eng, dt_ms);
    if ((eng->waiting_title || eng->confirm_kind) &&
        eng->effect_type >= 0) {
        /* 系统画面进出转场步进（40fps/25ms，线性）：此前
           waiting_title 直接 return 把 effect 冻结，硬切 */
        eng->effect_accum_ms =
            accum_add_cap(eng->effect_accum_ms, dt_ms, 275);
        if (eng->effect_accum_ms >= 25) {
            eng->effect_accum_ms -= 25;
            eng->effect_progress += eng->effect_step;
            eng->frame_dirty = 1;
        }
        if (eng->effect_progress >= eng->effect_end) {
            eng->effect_type = -1;
            eng->effect_progress = 0;
            eng->confirm_entering = 0;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_title || eng->confirm_kind || eng->backlog_active)
        return;
    if (eng->movie_active) {
        movie_advance(eng, dt_ms);
        if (eng->movie_active)
            return;
    }
    if (eng->anim_active) {
        anim_advance(eng, dt_ms);
        return; /* ANIM 阻塞 VM，点按不可跳过 */
    }
    if (eng->flicker_active && (eng->flicker_mode & 1) &&
        !(eng->flicker_mode & 2)) {
        /* 后台闪烁：50fps 帧计数，表索引每 4 帧进 1（原版
           FUN_00402fd0 p2&1 路径，BG 不透明 + slot7 加色表值） */
        {
            int old_alpha = eng->sprites[7].alpha;
            int was_visible = eng->sprites[7].visible;
            eng->flicker_accum_ms =
                accum_add_cap(eng->flicker_accum_ms, dt_ms, 270);
            if (eng->flicker_accum_ms >= 20) {
                eng->flicker_accum_ms -= 20;
                eng->flicker_frame++;
            }
            eng->bg_alpha = 255;
            if (eng->sprites[7].has) {
                eng->sprites[7].visible = 1;
                eng->sprites[7].alpha = flicker_alpha_now(eng);
                eng->sprites[7].blur = 0;
                /* 表值未变不重合成/present (索引每4帧才进1) */
                if (!was_visible ||
                    eng->sprites[7].alpha != old_alpha)
                    eng->frame_dirty = 1;
            }
        }
    }
    if (eng->effect_type >= 0) {
        /* 40fps 每 update 一步并呈现该步; 原版限帧器
           FUN_004297a0 晚到逐帧追赶 schedule (excess>~250ms
           才 forgiven), 债务保留 cap~275ms 到后续 display
           frame 追赶, 不丢弃 (丢弃=掉帧时渐变被拉长一顿一顿),
           也不在一帧内连跳多步合并 alpha。无步进的 update
           不脏标记: 壳 present 节拍 (60/120Hz) 高于 40fps
           步进, 同 progress 全屏重合成只会挤占帧预算。
           饱和加防大 dt 转换/加法溢出。 */
        eng->effect_accum_ms =
            accum_add_cap(eng->effect_accum_ms, dt_ms, 275);
        if (eng->effect_accum_ms >= 25) {
            eng->effect_accum_ms -= 25;
            eng->effect_progress += eng->effect_step;
            eng->frame_dirty = 1;
        }
        if ((eng->effect_step > 0 &&
             eng->effect_progress >= eng->effect_end) ||
            (eng->effect_step < 0 &&
             eng->effect_progress <= eng->effect_end)) {
            {
                int fin_type = eng->effect_type;
                eng->effect_progress = eng->effect_end;
                if (eng->effect_flag == 1)
                    eng->window_visible = 1;
                effect_finish_partial_preserve(eng, fin_type, 1);
            }
            if (eng->pending_menu_hover0 && eng->waiting_menu &&
                eng->chip_count > 0) {
                eng->hover_chip = 0;
                eng->menu_cursor = 0;
                eng->menu_desc_suppressed = 0;
                eng->chips[0].drawn = !eng->chips[0].dead;
                eng->pending_menu_hover0 = 0;
            }
            if (eng->pending_effect_type >= 0) {
                /* finish 已合成第一段终帧落 scene_fb; helper
                   做预合成(BG_FADE)后起第二段, 快照取终帧 */
                start_pending_effect(eng);
                return;
            }
        } else {
            return; /* 转场阻塞 VM（原版 e34=0） */
        }
    }
    if (eng->waiting_msg && eng->skip_mode == 1 && eng->settings.switches[1] &&
        !eng->force_unread && !read_test(eng, eng->msg_text_index) &&
        !eng->backlog_active && !eng->window_hidden) {
        stop_skip_mode(eng); /* 未读停: 中途开skip同样停(原版L2686) */
        return;
    }
    if (eng->waiting_msg && (eng->skip_mode == 1 || eng->ctrl_skip || eng->force_unread) && !eng->backlog_active &&
        !eng->window_hidden && !eng->waiting_title && !eng->waiting_book &&
        !eng->waiting_menu && !eng->waiting_choice && !eng->sysg400_active) {
        /* skip1/Ctrl/小键盘锁存: 瞬显+合成确认同帧推进(原版L2706) */
        msg_finish(eng);
    } else if (eng->waiting_msg) {
        int speed = text_speed_ms(&eng->settings); /* level 单源 */
        if (eng->auto_mode || eng->msg_opcode == 104)
            speed = 40; /* 原版強制 level2（FUN_004041a0 case0x67/68） */
        if (eng->skip_mode == 1)
            speed = 0;
        int just_done = 0;
        {
            int was_done = eng->box.shown_chars >= msg_page_target(eng);
            ogs2_textbox_update(&eng->box, dt_ms, speed);
            if (eng->box.shown_chars > msg_page_target(eng))
                eng->box.shown_chars = msg_page_target(eng);
            if (!was_done &&
                eng->box.shown_chars >= msg_page_target(eng)) {
                eng->msg_auto_ms = 0; /* 定時從打完幀起算 */
                just_done = 1;
            }
        }
        if (eng->box.shown_chars != eng->last_shown) {
            eng->last_shown = eng->box.shown_chars;
            eng->frame_dirty = 1;
        }
        if ((eng->auto_mode || eng->msg_opcode == 104 || eng->msg_auto_armed) &&
            !eng->window_hidden &&
            !eng->waiting_book &&
            eng->box.shown_chars >= msg_page_target(eng)) {
            /* 原版L2740: 先等语音播完再启动定时; 104的2600分支
               是死代码与auto共表; 分页满定时=等级*1000不查语音 */
            static const int voice_ms[3] = {400, 1000, 3000};
            static const int plain_ms[3] = {600, 1500, 3500};
            int lvl = eng->settings.auto_speed_level - 1;
            int need;
            if (lvl < 0) lvl = 0;
            if (lvl > 2) lvl = 2;
            if (!msg_page_is_last(eng)) {
                need = (lvl + 1) * 1000;
            } else {
                if (eng->msg_has_voice &&
                    ogs2_audio_playing_chan(eng->audio, OGS2_AUDIO_VOICE, 0))
                    return; /* 等语音播完, 定时未启动 */
                need = eng->msg_has_voice ? voice_ms[lvl] : plain_ms[lvl];
            }
            eng->msg_auto_armed = 1;
            if (!just_done)
                eng->msg_auto_ms += (int32_t)dt_ms;
            if (eng->msg_auto_ms >= need) {
                eng->msg_auto_ms = 0;
                eng->msg_auto_armed = 0;
                if (msg_advance_page(eng))
                    return; /* 清屏继续下一页 */
                msg_finish(eng);
                /* 落到下方 VM 推进 */
            } else {
                return;
            }
        } else {
            return;
        }
    }
    if (eng->waiting_book) {
        /* BOOK_SEL 动画：20ms 步进累积（原版 50fps 帧，c ±4、
           说明文 ±8、光晕/粒子同帧推进，见 book_step）。 */
        if (eng->effect_type < 0) {
            eng->book_accum_ms += (int)dt_ms;
            while (eng->book_accum_ms >= 20) {
                eng->book_accum_ms -= 20;
                book_step(eng);
            }
        }
        return;
    }
    if (eng->waiting_pause && (eng->skip_mode || eng->ctrl_skip || eng->force_unread)) { eng->waiting_pause = 0; eng->pause_ms = -1; }
    if (eng->waiting_pause && eng->pause_ms >= 0) {
        eng->pause_ms -= (int32_t)dt_ms;
        if (eng->pause_ms > 0)
            return;
        eng->waiting_pause = 0;
        eng->pause_ms = -1;
    }
    if (eng->waiting_choice && !eng->waiting_book) {
        /* 入场/退出/glow 均 20ms 步进 */
        eng->choice_accum_ms += (int)dt_ms;
        while (eng->choice_accum_ms >= 20) {
            int ci, count = (int)ogs2_vm_choice_count(eng->vm);
            eng->choice_accum_ms -= 20;
            if (eng->choice_exiting) {
                eng->choice_exit_progress += eng->choice_exit_step ? eng->choice_exit_step : 8;
                eng->frame_dirty = 1;
                if (eng->choice_exit_progress >= eng->choice_exit_total) {
                    int sel = eng->choice_exit_sel;
                    eng->choice_exiting = 0;
                    eng->waiting_choice = 0;
                    if (ogs2_vm_choose(eng->vm, (uint32_t)sel) != OGS2_OK) {
                        eng->done = 1;
                        set_status(eng, "[ui-choice] choice label missing");
                    }
                    if (eng->settings.switches[0]) /* 字节16：选中停 skip */
                        stop_skip_mode(eng);
                    break;
                }
                continue;
            }
            if (!effect_enabled(eng) || eng->skip_mode || eng->ctrl_skip) {
                eng->choice_progress = 256;
            } else if (eng->choice_progress < 256) {
                eng->choice_progress += 8;
                if (eng->choice_progress > 256)
                    eng->choice_progress = 256;
                eng->frame_dirty = 1;
            }
            if (effect_enabled(eng) && eng->choice_progress >= 256) {
                /* glow 全肢更新（原版 FUN_00414de0 逐字）：
                   hover：alpha+=step（初值+4）；alpha>=180 时
                   step=-2，alpha<180 且 step<0 且 alpha<81 时
                   step=+2。峰谷不钳制（可冲到 182/落到 79）。
                   非 hover：alpha>0 时 alpha-=4，落到 <=0 则
                   alpha=0 且 step=+2（衰减后重悬停步长 2）。 */
                for (ci = 0; ci < count && ci < 6; ci++) {
                    int *a = &eng->choice_glow_arr[ci];
                    int *s = &eng->choice_glow_step_arr[ci];
                    if (ci == eng->choice_hover) {
                        *a += *s;
                        if (*a < 180) {
                            if (*s < 0 && *a < 81)
                                *s = 2;
                        } else {
                            *s = -2;
                        }
                    } else if (*a > 0) {
                        *a -= 4;
                        if (*a <= 0) {
                            *a = 0;
                            *s = 2;
                        }
                    }
                }
                if (eng->choice_hover >= 0 && eng->choice_hover < 6)
                    eng->choice_glow_alpha =
                        eng->choice_glow_arr[eng->choice_hover];
                eng->frame_dirty = 1;
            }
        }
        if (eng->waiting_choice || eng->done)
            return;
    }
    if (eng->waiting_menu || eng->waiting_title || eng->waiting_pause)
        return;
    if (eng->wait_until_ms >= 0) { /* WAIT 绝对时刻，点按不跳过 */
        if (eng->elapsed_ms - eng->timer_base_ms < eng->wait_until_ms)
            return;
        eng->wait_until_ms = -1;
    }
    if (eng->waiting_se) {
        int kind = eng->waiting_voice ? OGS2_AUDIO_VOICE : OGS2_AUDIO_SE;
        /* 原版 bug：SE_WAIT 通道 0/1 的 IsPlaying 查 BGM 流同索引
           （FUN_00424180 漏 +2），照抄；完成仍停 SE 通道 */
        int qkind = (!eng->waiting_voice && eng->waiting_se_chan >= 0 &&
                     eng->waiting_se_chan < 2) ? OGS2_AUDIO_BGM : kind;
        if (!eng->skip_mode && !eng->ctrl_skip &&
            (eng->waiting_voice || se_script_chan(eng->waiting_se_chan)) &&
            ogs2_audio_playing_chan(eng->audio, qkind, eng->waiting_se_chan))
            return;
        if (eng->waiting_voice || se_script_chan(eng->waiting_se_chan))
            ogs2_audio_stop_chan(eng->audio, kind, eng->waiting_se_chan);
        clear_audio_slot(eng, (ogs2_audio_kind)kind,
                         eng->waiting_se_chan, 0);
        eng->waiting_se = 0; eng->waiting_voice = 0;
    }
    if (eng->wait_ms > 0) { /* WAIT_ALT 相对时长 */
        eng->wait_ms -= (int32_t)dt_ms;
        if (eng->wait_ms > 0)
            return;
        eng->wait_ms = 0;
    }
    eng->frame_dirty = 1; /* VM 即将推进，画面可能变化 */
    for (steps = 0; steps < 100000; steps++) {
        ogs2_vm_event ev;
        /* 脚本装载 TITLE 全重置（原版 FUN_00401b20 每次装载
           TITLE 都清 backlog/复位/G500，含 TITLE 内 JUMP/CALL
           重入）；代次区分同名重入与 RET 回到 TITLE 帧（后者
           不装载、不重置）。 */
        {
            const char *sn = ogs2_vm_script_name(eng->vm);
            uint32_t gen = ogs2_vm_script_gen(eng->vm);
            if (sn && gen != eng->prev_script_gen) {
                if (strcmp(sn, "TITLE") == 0 && eng->prev_script[0]) {
                    cg_cheat_restore(eng); /* 作弊全解锁不带回标题 */
                    engine_reset_run(eng, 1);
                }
                if (strcmp(eng->prev_script, "KAISOU") == 0 &&
                    strcmp(sn, "KAISOU") != 0 &&
                    strcmp(sn, "TITLE") != 0 &&
                    strncmp(sn, "CGMODE", 6) != 0)
                    eng->cg_replay = 1; /* H 回想场景中，可回跳列表 */
                else if (strcmp(sn, "KAISOU") == 0 ||
                         strcmp(sn, "TITLE") == 0 ||
                         strncmp(sn, "CGMODE", 6) == 0)
                    eng->cg_replay = 0;
                sync_prev_script(eng);
            } else if (sn && strcmp(sn, eng->prev_script) != 0) {
                snprintf(eng->prev_script, sizeof(eng->prev_script),
                         "%s", sn); /* RET 换帧：只同步名 */
            }
        }
        read_switch(eng); /* 脚本名+字符串总数切换已读分表 */
        ogs2_vm_status st = ogs2_vm_step(eng->vm, &ev);
        if (st == OGS2_VM_OK)
            continue;
        if (st == OGS2_VM_STUB) {
            handle_stub(eng, &ev);
            if (eng->effect_type >= 0 || eng->anim_active ||
                eng->waiting_menu || eng->window_fade_block ||
                eng->waiting_book || eng->waiting_title || eng->waiting_se || eng->movie_active ||
                eng->sysg400_active || eng->confirm_kind)
                return;
            continue;
        }
        if (st == OGS2_VM_EVENT) {
            if (ev.opcode == 103 || ev.opcode == 104) { /* MSG */
                ogs2_textbox_set(&eng->box, ev.text, ev.text_len,
                                 eng->settings.encoding);
                eng->msg_opcode = ev.opcode;
                msg_recompute_total(eng);
                /* MSG 入场淡入（FUN_00409860）；首个 MSG 瞬时：
                   原版首显亦淡入，移植为免壳层首帧空白/既有
                   逐字时序全移位保留瞬时，opcode150 隐藏后
                   的 MSG 再淡入（标注近似） */
                if (!eng->window_visible && eng->window_shown_once &&
                    !eng->skip_mode && !eng->ctrl_skip &&
                    !eng->force_unread) {
                    eng->window_visible = 1;
                    eng->window_hidden = 0;
                    window_fade_start(eng, 1, 1);
                } else {
                    eng->window_visible = 1;
                    eng->window_shown_once = 1;
                    if (eng->skip_mode || eng->ctrl_skip ||
                        eng->force_unread) {
                        eng->window_fade_dir = 0;
                        eng->window_fade_block = 0;
                        eng->window_fade_alpha = 256;
                    }
                }
                eng->last_shown = 0;
                if (ev.text) {
                    int bslot = backlog_add(eng, ev.text, ev.text_len,
                                            ev.aux, ev.aux_len,
                                            ev.text_index, ev.arg);
                    if (bslot >= 0) /* 回跳快照：该句时刻状态 */
                        snap_take(eng, &eng->backlog_snap[bslot]);
                }
                eng->msg_has_voice = ev.aux != NULL;
                eng->msg_auto_ms = 0; eng->msg_auto_armed = 0;
                eng->msg_text_index = ev.text_index;
                msg_page_setup(eng);
                /* 已读 skip（伪C 0x4052xx case 0x67/68/6b）：仅普通
                   skip（flags bit0 且非高速 0x10）且 cfg12
                   （字节12=switches[1]）开时，未读停住；高速 skip
                   不停。到达不标记，推进完成才标记（msg_finish）。 */
                if (eng->skip_mode == 1 && eng->settings.switches[1] &&
                    !eng->force_unread &&
                    !read_test(eng, ev.text_index))
                    stop_skip_mode(eng);
                if (eng->skip_mode == 2) {
                    read_mark(eng, ev.text_index); /* 到达即完成 */
                    continue; /* 高速skip：不阻塞不播语音 */
                }
                eng->waiting_msg = 1;
                if (ev.aux && !eng->skip_mode)
                    play_audio(eng, OGS2_AUDIO_VOICE, ev.aux, ev.aux_len, 0);
                    /* auto 不抑制语音 */
                ogs2_textbox_update(&eng->box, 0,
                                    eng->skip_mode == 1 ? 0
                                        : text_speed_ms(&eng->settings));
                if (eng->box.shown_chars > msg_page_target(eng))
                    eng->box.shown_chars = msg_page_target(eng);
                return;
            }
            if (ev.opcode == 77) { /* TIMER_RST */
                eng->timer_base_ms = eng->elapsed_ms;
                continue;
            }
            if (ev.opcode == 79) { /* elapsed>ms 跳标签（FUN_00405b90：
                                      严格大于；标签缺失原版重执行
                                      死循环，移植忽略继续） */
                if (ev.text &&
                    eng->elapsed_ms - eng->timer_base_ms > ev.arg)
                    ogs2_vm_jump_label(eng->vm, ev.text, ev.text_len);
                continue;
            }
            if (ev.opcode == 80) { /* 本地时间刷新 G[51..55] */
                apply_local_time_g51_55(eng);
                continue;
            }
            if (ev.opcode == 145) { /* SEL_START type0 窗口：已开清
                                       文本，未开瞬时显示（4116c0） */
                if (eng->window_visible)
                    ogs2_textbox_clear(&eng->box);
                else {
                    eng->window_visible = 1;
                    eng->window_hidden = 0;
                    eng->window_shown_once = 1;
                }
                continue;
            }
            if (ev.opcode == 78) { /* WAIT：仅skip入口绕过, Ctrl不绕(原版L2018) */
                if (eng->skip_mode)
                    continue;
                eng->wait_until_ms = ev.arg > 0 ? ev.arg : 0;
                return;
            }
            if (ev.opcode == 88) { /* WAIT_ALT：仅skip绕过(原版L2072) */
                if (eng->skip_mode)
                    continue;
                eng->wait_ms = ev.arg > 0 ? ev.arg : 0;
                eng->wait_click_skip =
                    ev.arg_count > 1 ? ev.args[1] != 0 : 0;
                return;
            }
            if (ev.opcode == 82) { /* SKIP_SET：非0 一律 skip1，与 auto 互斥 */
                if (ev.arg != 0)
                    start_skip_mode(eng, 1);
                else
                    stop_skip_mode(eng);
                continue;
            }
            if (ev.opcode == 85) { /* AUTO_SET：不清skip(原版L2056), auto不碰G50 */
                set_auto_mode(eng, ev.arg != 0);
                continue;
            }
            if (ev.opcode == 83) { /* BTN_EN */
                eng->btn_enabled = ev.arg != 0;
                continue;
            }
            if (ev.opcode == 87) { /* TITLE_RET 实为退出程序（0x4038B5） */
                ogs2_audio_stop_all(eng->audio);
                eng->done = 1;
                set_status(eng, "ended");
                return;
            }
            if (ev.opcode == 89) { /* PAUSE：auto时1000ms，skip/Ctrl/小键盘0跳过 */
                if (eng->skip_mode || eng->ctrl_skip || eng->force_unread)
                    continue;
                eng->waiting_pause = 1;
                eng->pause_ms = eng->auto_mode ? 1000 : -1;
                return;
            }
            if (ev.opcode == 75) { /* ONKEY：kind全存，触发见tap/update */
                eng->onkey_kind = ev.arg;
                eng->onkey_arg = ev.arg_count > 1 ? ev.args[1] : 0;
                if (ev.text &&
                    ev.text_len < sizeof(eng->onkey_label)) {
                    memcpy(eng->onkey_label, ev.text, ev.text_len);
                    eng->onkey_label[ev.text_len] = '\0';
                    eng->onkey_active = 1;
                    eng->onkey_start_ms = eng->elapsed_ms;
                    eng->onkey_idle_ms = eng->elapsed_ms;
                }
                continue;
            }
            if (ev.opcode == 76) { /* CLR_FLAG */
                eng->onkey_active = 0;
                continue;
            }
            continue;
        }
        if (st == OGS2_VM_CHOICE) {
            int ci;
            eng->waiting_choice = 1;
            eng->choice_hover = -1; /* 初值 -1，无预选 */
            eng->choice_cursor = 0;
            eng->choice_exiting = 0;
            eng->choice_accum_ms = 0;
            eng->choice_glow_alpha = 0;
            for (ci = 0; ci < 6; ci++) {
                eng->choice_glow_arr[ci] = 0;
                eng->choice_glow_step_arr[ci] = 4; /* 首悬停步长+4 */
            }
            /* 入场（原版 FUN_00414c90）：progress 初值 8，50fps
               步长 8，共 32 tick 到 256；特效关/skip 时即时 256。 */
            eng->choice_progress =
                (effect_enabled(eng) && !eng->skip_mode && !eng->ctrl_skip)
                    ? 8 : 256;
            snap_take(eng, &eng->pending_choice); /* 入口快照 */
            /* SEL_START 不清 skip/auto */
            return;
        }
        eng->done = 1;
        set_status(eng, st == OGS2_VM_DONE ? "ended" : "[vm] vm error");
        return;
    }
}

void ogs2_engine_choice_rect(const ogs2_engine *eng, uint32_t index,
                             int *x, int *y, int *w, int *h)
{
    static const int ys[6][6] = {
        {250,0,0,0,0,0}, {210,290,0,0,0,0}, {150,230,310,0,0,0},
        {110,180,250,320,0,0}, {80,140,200,260,320,0},
        {50,105,160,215,270,325}
    };
    uint32_t count = ogs2_engine_choice_count(eng);
    if (count < 1) count = 1;
    if (count > 6) count = 6;
    if (index >= count) index = count - 1;
    *x = 170; /* .data 0x45FB40；W 为 SYSG002 像素宽，未知时 460 */
    *w = eng->choice_bg_state == 1 ? eng->choice_bg.width : 460;
    *h = eng->choice_bg_state == 1 ? eng->choice_bg.height : 48;
    *y = ys[count - 1][index];
}

/* BOOK_SEL chip 矩形（exe 静态表 0x460350 dst / 0x4603b0 src） */
static const int book_rects[6][4] = {
{295, 45, 206, 138}, {523, 132, 216, 132}, {579, 346, 176, 126},
{330, 406, 133, 140}, {35, 339, 192, 138}, {36, 118, 217, 144}
};
static const int book_src[6][2] = { /* 状态0源左上；状态1在其正上方 */
{176, 138}, {0, 432}, {0, 126}, {216, 440}, {599, 138}, {382, 144}
};

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* ---------- SYSG400 鉴赏（FUN_0041cec0 初始化 / 0041d8f0 更新） ----------
   图块表 exe .data 0x45fea8：20 项 {dstX,dstY,w,h,srcX,srcY}（SYSG401
   源矩形），说明条源表 0x460268：20 项 {srcX,srcY} 226x30。
   解锁条件（V 变量，kind4）：块0 V2540!=0；块1 V2562!=0；
   块2-6 V[1050,1150,1250,1350,1450]!=0（表 0x460338）；
   块7 V2539==1||V2539==3||V2210==1；块8-12 V[2539,2535,2536,2537,
   2538]==1||V2210==1（表 0x46030c）；块13-18 V[2050,2350,2450,2250,
   2251,2150]==1（表 0x460320）。全解锁（V2540/1050/1150/1250/1350/
   1450/2562 全非0）时块0-6 不贴、改贴块19，悬停 id 0-6 重映射 19。 */
static const int sysg_chips[20][6] = {
    {508,354,252,180,0,396},{648,123,134,247,272,353},
    {683,331,98,106,393,59},{502,205,106,167,137,229},
    {558,260,137,122,0,274},{519,136,84,115,243,238},
    {586,122,104,188,345,165},{118,105,73,92,0,0},
    {44,57,101,142,0,92},{253,96,94,78,73,0},
    {78,211,82,83,167,0},{206,205,60,80,101,78},
    {307,196,114,95,249,0},{44,340,71,56,101,158},
    {168,322,48,75,161,83},{271,322,65,76,209,95},
    {183,479,85,40,172,171},{303,440,71,95,274,95},
    {425,447,30,82,363,0},{503,117,280,416,520,0}
};
static const int sysg_desc_src[20][2] = {
    {406,536},{406,536},{406,536},{406,536},{406,536},{406,536},
    {406,536},{632,446},{632,596},{632,506},{632,476},{632,536},
    {632,566},{406,416},{406,596},{632,416},{406,446},{406,476},
    {406,506},{632,566}
};

static int32_t sysg_var(ogs2_engine *eng, int idx)
{
    int32_t v = 0;
    ogs2_vm_get_var(eng->vm, 4, idx, &v);
    return v;
}

/* 进入鉴赏时按 V 变量定解锁集（原版初始化时判定一次）。 */
static void sysg400_compute_unlocked(ogs2_engine *eng)
{
    static const int v2_6[5] = {1050, 1150, 1250, 1350, 1450};
    static const int v8_12[5] = {2539, 2535, 2536, 2537, 2538};
    static const int v13_18[6] = {2050, 2350, 2450, 2250, 2251, 2150};
    int i, all = sysg_var(eng, 2540) && sysg_var(eng, 2562);
    memset(eng->sysg_unlocked, 0, sizeof(eng->sysg_unlocked));
    for (i = 0; i < 5; i++)
        if (!sysg_var(eng, v2_6[i]))
            all = 0;
    if (all) {
        eng->sysg_unlocked[19] = 1;
    } else {
        eng->sysg_unlocked[0] = sysg_var(eng, 2540) != 0;
        eng->sysg_unlocked[1] = sysg_var(eng, 2562) != 0;
        for (i = 0; i < 5; i++)
            eng->sysg_unlocked[2 + i] = sysg_var(eng, v2_6[i]) != 0;
    }
    eng->sysg_unlocked[7] = sysg_var(eng, 2539) == 1 ||
        sysg_var(eng, 2539) == 3 || sysg_var(eng, 2210) == 1;
    for (i = 0; i < 5; i++)
        eng->sysg_unlocked[8 + i] =
            sysg_var(eng, v8_12[i]) == 1 || sysg_var(eng, 2210) == 1;
    for (i = 0; i < 6; i++)
        eng->sysg_unlocked[13 + i] = sysg_var(eng, v13_18[i]) == 1;
}

/* SYSG402 像素命中：id = 索引 - 0x21；全解锁时 0-6 重映射 19。
   无索引平面（非 8bpp/缺图）返回 -1（降级无悬停，不崩溃）。 */
static int sysg400_hit(ogs2_engine *eng, int x, int y)
{
    int id;
    if (!eng->has_sysg402 || !eng->sysg402.index ||
        x <= 0 || x >= 800 || y <= 0 || y >= 600 ||
        x >= eng->sysg402.width || y >= eng->sysg402.height)
        return -1;
    id = (int)eng->sysg402.index[y * eng->sysg402.width + x] - 0x21;
    if (eng->sysg_unlocked[19] && id >= 0 && id < 7)
        id = 19;
    return id;
}

/* 鉴赏每帧步进（20ms）：说明条 alpha +8（悬停变化清零）、
   悬停块脉冲 ±4 双贴（色键 0x20 + 加算 0x122），非悬停衰减 -4。 */
static void sysg400_step(ogs2_engine *eng)
{
    int i;
    if (eng->sysg_desc_alpha <= 255)
        eng->sysg_desc_alpha += 8;
    /* 原版更新循环指针 0x45feb8 起 +24B、>0x46007f 退出：
       只到块18，全解锁块19 从不脉冲/衰减（FUN_0041d8f0） */
    for (i = 0; i < 19; i++) {
        if (i == eng->sysg_hover && eng->sysg_unlocked[i]) {
            eng->sysg_pulse[i] += eng->sysg_pulse_dir[i];
            if (eng->sysg_pulse[i] < 1) {
                eng->sysg_pulse[i] = 0;
                eng->sysg_pulse_dir[i] = 4;
            } else if (eng->sysg_pulse[i] > 255) {
                eng->sysg_pulse[i] = 256;
                eng->sysg_pulse_dir[i] = -4;
            }
        } else if (eng->sysg_unlocked[i] && eng->sysg_pulse[i] != 0) {
            eng->sysg_pulse[i] -= 4;
            eng->sysg_pulse_dir[i] = 4;
            if (eng->sysg_pulse[i] < 0)
                eng->sysg_pulse[i] = 0;
        }
    }
    eng->frame_dirty = 1;
}

/* ---------- BOOK_SEL 光晕/粒子（FUN_0041dd60/41e110/41ed50/41ebb0） --
   光晕面 400x400：大光晕 (0,0) r128、小光晕 (256,256) r16，
   alpha=(int)(255*(1-d/r)^4)，色表按 alpha 索引、通道增量
   大(1200,600,1800)/小(600,1200,1800)（acc/255 钳 255）。
   生成一次缓存，避免每帧分配（低配）。 */
static int book_rand(ogs2_engine *eng)
{
    eng->book_rng = eng->book_rng * 1103515245u + 12345u;
    return (int)((eng->book_rng >> 16) & 0x7FFF);
}

static void book_glow_gen(ogs2_engine *eng)
{
    static const struct { int cx, cy, r, inc[3]; } spots[2] = {
        {128, 128, 128, {1200, 600, 1800}},
        {272, 272, 16, {600, 1200, 1800}}
    };
    int s, x, y;
    if (eng->has_book_glow)
        return;
    eng->has_book_glow = -1; /* 生成失败不再重试，降级无光晕 */
    memset(&eng->book_glow, 0, sizeof(eng->book_glow));
    eng->book_glow.width = 400;
    eng->book_glow.height = 400;
    eng->book_glow.has_alpha = 1;
    /* px+alpha 单块分配，ogs2_image_free 只释放 px */
    eng->book_glow.px = (uint16_t *)calloc(400u * 400u,
                                           sizeof(uint16_t) + 1);
    if (eng->book_glow.px)
        eng->book_glow.alpha =
            (uint8_t *)(eng->book_glow.px + 400u * 400u);
    if (!eng->book_glow.px) {
        ogs2_image_free(&eng->book_glow);
        return;
    }
    for (s = 0; s < 2; s++) {
        for (y = 0; y < spots[s].r * 2; y++) {
            for (x = 0; x < spots[s].r * 2; x++) {
                int dx = x - spots[s].r, dy = y - spots[s].r;
                int d2 = dx * dx + dy * dy, r = spots[s].r;
                double t, a;
                int alpha, ch[3], k;
                size_t idx;
                if (d2 >= r * r)
                    continue;
                t = 1.0 - sqrt((double)d2) / (double)r;
                a = 255.0 * t * t * t * t;
                alpha = (int)a;
                if (alpha <= 0)
                    continue;
                if (alpha > 255)
                    alpha = 255;
                for (k = 0; k < 3; k++) {
                    ch[k] = alpha * spots[s].inc[k] / 255;
                    if (ch[k] > 255)
                        ch[k] = 255;
                }
                idx = (size_t)(spots[s].cy - r + y) * 400 +
                      (spots[s].cx - r + x);
                eng->book_glow.px[idx] =
                    ogs2_rgb565(ch[0], ch[1], ch[2]);
                eng->book_glow.alpha[idx] = 255; /* 色表已含 alpha 缩放，加算不再乘 alpha 平面 */
            }
        }
    }
    eng->has_book_glow = 1;
}

/* 粒子生成（FUN_0041e9e0）：alpha0，delay 16..105，
   state = c>95 ? -1(等待) : -2(未启用)；x=cx-65..cx+46，
   y=cy-16..cy-5，vy=-(0.5..10.5)px/帧（16.16 定点）。 */
static void book_part_spawn(ogs2_engine *eng, int book, int idx)
{
    const int *r = book_rects[book];
    int cx = r[0] + r[2] / 2, cy = r[1] + r[3] / 2;
    eng->book_part[book][idx].alpha = 0;
    eng->book_part[book][idx].delay = book_rand(eng) % 0x5A + 0x10;
    eng->book_part[book][idx].state =
        eng->book_alpha[book] > 0x5F ? -1 : -2;
    eng->book_part[book][idx].x =
        (cx + book_rand(eng) % 0x70 - 0x41) << 16;
    eng->book_part[book][idx].y =
        (cy + book_rand(eng) % 0xC - 0x10) << 16;
    eng->book_part[book][idx].vy = -0x8000 - book_rand(eng) % 0xA0000;
    eng->book_part[book][idx].draw_alpha = 0;
}

/* c 上升到 96 时启用粒子（FUN_0041e910）：前8 delay=rand%16，
   后8 delay+=rand%96+32。 */
static void book_part_activate(ogs2_engine *eng, int book)
{
    int i;
    for (i = 0; i < 8; i++) {
        if (eng->book_part[book][i].state == -2) {
            book_part_spawn(eng, book, i);
            eng->book_part[book][i].delay = book_rand(eng) % 16;
            eng->book_part[book][i].state = -1;
        }
    }
    for (i = 8; i < 16; i++) {
        if (eng->book_part[book][i].state == -2) {
            book_part_spawn(eng, book, i);
            eng->book_part[book][i].delay +=
                book_rand(eng) % 0x60 + 0x20;
            eng->book_part[book][i].state = -1;
        }
    }
}

/* 粒子步进（FUN_0041ebb0）：-1 delay--→0；0 alpha+8 升至>255 转1
   (alpha=320)；1 y+=vy 上升，alpha 衰减（c<256 时 -4，否则
   |y-cy|>48 时 -2；alpha<96 再 -2），<1 重生。 */
static void book_part_step(ogs2_engine *eng, int book)
{
    const int *r = book_rects[book];
    int cy = r[1] + r[3] / 2, i;
    for (i = 0; i < 16; i++) {
        int st = eng->book_part[book][i].state;
        if (st == -1) {
            if (--eng->book_part[book][i].delay <= 0) {
                eng->book_part[book][i].delay = 0;
                eng->book_part[book][i].state = 0;
            }
            eng->book_part[book][i].draw_alpha = 0;
        } else if (st == 0) {
            int a;
            eng->book_part[book][i].alpha += 8;
            a = book_rand(eng) % 16 + eng->book_part[book][i].alpha;
            if (a > 255) {
                eng->book_part[book][i].state = 1;
                eng->book_part[book][i].alpha = 0x140;
            }
            eng->book_part[book][i].draw_alpha = a > 255 ? 255 : a;
        } else if (st == 1) {
            int a;
            eng->book_part[book][i].y += eng->book_part[book][i].vy;
            if (eng->book_alpha[book] < 256)
                eng->book_part[book][i].alpha -= 4;
            else if (abs((eng->book_part[book][i].y >> 16) - cy) > 0x30)
                eng->book_part[book][i].alpha -= 2;
            if (eng->book_part[book][i].alpha < 0x60)
                eng->book_part[book][i].alpha -= 2;
            a = eng->book_part[book][i].alpha < 1 ? 0 :
                book_rand(eng) % 8 + eng->book_part[book][i].alpha;
            eng->book_part[book][i].draw_alpha = a > 255 ? 255 : a;
            if (eng->book_part[book][i].alpha < 1)
                book_part_spawn(eng, book, i);
        } else {
            eng->book_part[book][i].draw_alpha = 0;
        }
    }
}

/* BOOK 每帧步进（20ms）：c ±4（悬停升/移出降）、说明文 ±8、
   c>96 光晕 alpha（上升 c-96-rand%16 / 下降 2c-160-rand%16 /
   稳态 256-pulse/2，pulse ±4、中心游走 ±8）、粒子。 */
static void book_step(ogs2_engine *eng)
{
    int i;
    for (i = 0; i < eng->book_chips; i++) {
        int hover = i == eng->book_hover;
        int target = hover ? 256 : 0;
        if (eng->book_desc_alpha[i] < target) {
            eng->book_desc_alpha[i] += 8;
            if (eng->book_desc_alpha[i] > target)
                eng->book_desc_alpha[i] = target;
        } else if (eng->book_desc_alpha[i] > target) {
            eng->book_desc_alpha[i] -= 8;
            if (eng->book_desc_alpha[i] < target)
                eng->book_desc_alpha[i] = target;
        }
        if (hover && eng->book_alpha[i] < 256) {
            eng->book_alpha[i] += 4;
            if (eng->book_alpha[i] == 0x60)
                book_part_activate(eng, i);
            if (eng->book_alpha[i] > 255) {
                eng->book_alpha[i] = 256;
                eng->book_pulse[i] = 0;
                eng->book_pulse_dir[i] = 4;
                eng->book_frame[i] = 0;
                eng->book_wander[i][0] = eng->book_wander[i][1] = 0;
                eng->book_wander_dir[i][0] = 1;
                eng->book_wander_dir[i][1] = -1;
            }
            eng->book_glow_alpha[i] = eng->book_alpha[i] > 96 ?
                eng->book_alpha[i] - 96 - book_rand(eng) % 16 : 0;
        } else if (!hover && eng->book_alpha[i] > 0) {
            eng->book_alpha[i] -= 4;
            eng->book_glow_alpha[i] = eng->book_alpha[i] > 96 ?
                eng->book_alpha[i] * 2 - 160 - book_rand(eng) % 16 : 0;
            if (eng->book_alpha[i] < 1) {
                int k;
                eng->book_alpha[i] = 0;
                eng->book_glow_alpha[i] = 0;
                for (k = 0; k < 16; k++)
                    if (eng->book_part[i][k].state < 0)
                        eng->book_part[i][k].state = -2;
            }
        } else if (hover && eng->book_alpha[i] >= 256) {
            eng->book_pulse[i] += eng->book_pulse_dir[i];
            if (eng->book_pulse[i] == 0 || eng->book_pulse[i] == 256)
                eng->book_pulse_dir[i] = -eng->book_pulse_dir[i];
            if ((eng->book_frame[i] % 4) == 0) {
                eng->book_wander[i][0] += eng->book_wander_dir[i][0];
                if (eng->book_wander[i][0] == -8 ||
                    eng->book_wander[i][0] == 8)
                    eng->book_wander_dir[i][0] =
                        -eng->book_wander_dir[i][0];
            }
            if ((eng->book_frame[i] + 1) % 6 == 0) {
                eng->book_wander[i][1] += eng->book_wander_dir[i][1];
                if (eng->book_wander[i][1] == -8 ||
                    eng->book_wander[i][1] == 8)
                    eng->book_wander_dir[i][1] =
                        -eng->book_wander_dir[i][1];
            }
            eng->book_frame[i] += 2;
            eng->book_glow_alpha[i] = 256 - eng->book_pulse[i] / 2;
        } else {
            eng->book_glow_alpha[i] = 0;
        }
        if (eng->book_glow_alpha[i] < 0)
            eng->book_glow_alpha[i] = 0;
        if (eng->book_glow_alpha[i] > 255)
            eng->book_glow_alpha[i] = 255;
        book_part_step(eng, i);
    }
    eng->frame_dirty = 1;
}

/* TITLE_A 页签 dst 左上表 0x45fe60，30x54。 */
static const int title_tab_xy[5][2] = {
{715, 114}, {717, 183}, {721, 252}, {723, 321}, {726, 390}
};

/* 写存档并查写盘返回；成功返回 1。 */
static int title_write_save(ogs2_engine *eng, int slot)
{
    size_t sz = 0;
    uint8_t *buf;
    int ok = 0;
    if (!eng->save_write_cb ||
        ogs2_engine_save(eng, NULL, 0, &sz) != OGS2_OK)
        return 0;
    buf = (uint8_t *)malloc(sz);
    if (!buf)
        return 0;
    if (ogs2_engine_save(eng, buf, sz, &sz) == OGS2_OK)
        ok = eng->save_write_cb(eng->save_user, slot, buf, sz) != 0;
    free(buf);
    if (ok)
        write_system_now(eng); /* 原版存档同时落 System */
    return ok;
}

static void title_a_tap(ogs2_engine *eng, int x, int y)
{
    int i;
    if (eng->title_save_stay_until) { /* 存后停留：点按立即退出 */
        eng->title_save_stay_until = 0;
        close_title_transition(eng);
        return;
    }
    if (eng->title_confirm_slot >= 0) {
        if (in_rect(x, y, 316, 290, 60, 27) && eng->title_save_mode) {
            int slot = eng->title_confirm_slot;
            eng->title_confirm_slot = -1;
            if (title_write_save(eng, slot)) {
                play_ui_se(eng, "SSE001");
                eng->title_save_stay_until = eng->elapsed_ms + 32 * 20;
                eng->title_hover = -1;
            } else {
                set_status(eng, "[save] save failed");
            }
        } else if (in_rect(x, y, 316, 290, 60, 27)) {
            int slot = eng->title_confirm_slot;
            const uint8_t *data = NULL;
            size_t size = 0;
            eng->title_confirm_slot = -1;
            if (eng->save_load_cb &&
                eng->save_load_cb(eng->save_user, slot, &data, &size) &&
                data && size > 0 &&
                ogs2_engine_load(eng, data, size) == OGS2_OK) {
                play_ui_se(eng, "SSE001");
                eng->waiting_title = 0;
                ogs2_engine_apply_volume(eng);
                system_transition(eng, 2);
            } else {
                set_status(eng, "[save] load failed");
                eng->waiting_title = 0; /* 读失败退出画面 */
                system_transition(eng, 2);
            }
        } else if (in_rect(x, y, 418, 290, 70, 27)) {
            eng->title_hover = -1;
            eng->title_confirm_slot = -1; /* 否：只关框 */
            play_ui_se(eng, "SSE002");
        }
        return;
    }
    for (i = 0; i < 5; i++) {
        if (i != eng->title_page &&
            in_rect(x, y, title_tab_xy[i][0], title_tab_xy[i][1], 30, 54)) {
            eng->title_page = i;
            { int codes[32];
              eng->title_cursor = title_cursor_codes(eng, codes)
                                  ? codes[0] : 100; }
            play_ui_se(eng, "NSE612");
            return;
        }
    }
    if (in_rect(x, y, 626, 504, 68, 22)) { /* 返回 */
        eng->title_cursor = 100;
        play_ui_se(eng, "SSE002");
        close_title_transition(eng);
        return;
    }
    for (i = 0; i < 20; i++) {
        int col = i / 10, row = i % 10;
        int rx = 107 + 313 * col, ry = 150 + 34 * row;
        int slot = eng->title_page * 20 + i;
        ogs2_save_info info;
        if (!in_rect(x, y, rx, ry, 274, 30))
            continue;
        eng->title_cursor = 200 + i;
        memset(&info, 0, sizeof(info));
        info.chapter = -1;
        if (eng->save_info_cb)
            eng->save_info_cb(eng->save_user, slot, &info);
        if (eng->title_save_mode && !info.exists) {
            if (title_write_save(eng, slot)) {
                play_ui_se(eng, "SSE001"); /* 空槽存 */
                eng->title_save_stay_until = eng->elapsed_ms + 32 * 20;
                eng->title_hover = -1;
            } else {
                set_status(eng, "[save] save failed");
            }
        } else if (info.exists) {
            eng->title_confirm_slot = slot;
            eng->title_cursor = 101;
            eng->title_hover = -1;
        }
        return;
    }
}

static int *title_slider_ptr(ogs2_engine *eng, int idx, int *is_master)
{
    *is_master = 0;
    switch (idx) {
    case 0: *is_master = 1; return &eng->settings.volume;
    case 1: return &eng->settings.bgm_volume;
    case 2: return &eng->settings.voice_volume;
    default: return &eng->settings.se_volume;
    }
}


static void slider_sync_values(ogs2_engine *eng)
{
    int i;
    for (i = 0; i < 4; i++) {
        int is_master, *p = title_slider_ptr(eng, i, &is_master);
        int v = is_master ? *p * 256 / 100 : *p;
        eng->slider_value[i] = v < 0 ? 0 : v > 256 ? 256 : v;
    }
}
static void slider_set_v(ogs2_engine *eng, int i, int v)
{
    int is_master, *p = title_slider_ptr(eng, i, &is_master);
    if (v < 0)
        v = 0;
    if (v > 256)
        v = 256;
    eng->slider_value[i] = v;
    *p = is_master ? v * 100 / 256 : v;
    ogs2_engine_apply_volume(eng);
    eng->frame_dirty = 1;
}
/* 松手预览音（FUN_00417c30 cfd0）：拇指拖动 BGM/SE SSE004、
   语音 SYSTEM002、主无；-/+ 按住只语音/SE；轨道按住无。 */
static void slider_preview(ogs2_engine *eng, int i, int from_chip)
{
    if (i == 2)
        play_ui_kind(eng, OGS2_AUDIO_VOICE, "SYSTEM002");
    else if (i == 3)
        play_ui_kind(eng, OGS2_AUDIO_SE, "SSE004");
    else if (i == 1 && !from_chip)
        play_ui_kind(eng, OGS2_AUDIO_BGM, "SSE004");
}
/* 轨道/-/＋按住步进加速（FUN_00417c30）：步长 1x4 帧、2x8、
   3x8、之后 4；轨道方向按指针在拇指中心左/右逐帧定。 */
static void slider_hold_step(ogs2_engine *eng, uint32_t dt_ms)
{
    if (eng->slider_hold < 0)
        return;
    eng->slider_accum_ms += (int)dt_ms;
    if (eng->slider_accum_ms > 270)
        eng->slider_accum_ms = 270;
    while (eng->slider_accum_ms >= 20 && eng->slider_hold >= 0) {
        int i = eng->slider_hold, dir = eng->slider_hold_dir;
        eng->slider_accum_ms -= 20;
        if (eng->slider_hold_track) {
            int center = 354 + 242 * eng->slider_value[i] / 256;
            dir = eng->slider_hold_x < center ? -1
                : eng->slider_hold_x > center ? 1 : 0;
        }
        if (dir)
            slider_set_v(eng, i,
                         eng->slider_value[i] + dir * eng->slider_step);
        if (--eng->slider_step_countdown <= 0) {
            if (eng->slider_step < 4)
                eng->slider_step++;
            eng->slider_step_countdown = 8;
        }
    }
}

void ogs2_engine_press(ogs2_engine *eng, int x, int y)
{
    static const int rows[4] = {119, 161, 187, 212};
    int i;
    if (!eng)
        return;
    eng->slider_drag = -1;
    eng->slider_hold = -1;
    if (eng->done || eng->confirm_kind)
        return;
    if (eng->backlog_active && !eng->waiting_title &&
        !eng->sysg400_active) {
        int dir = 0;
        if (x >= 760 && x <= 775 && y >= 78 && y <= 93)
            dir = -1;
        else if (x >= 760 && x <= 775 && y >= 353 && y <= 368)
            dir = 1;
        if (dir && backlog_arrow_can(eng, dir)) {
            backlog_scroll(eng, dir); /* 点击边沿先滚一格 */
            eng->backlog_hold_dir = dir;
            eng->backlog_hold_accum_ms = 0;
            eng->backlog_hold_countdown = 10;
            eng->backlog_hold_interval = 10;
            eng->backlog_hover = dir < 0 ? 3 : 4;
            eng->backlog_arrow_state[dir < 0 ? 0 : 1] = 1;
            eng->backlog_tap_suppress = dir;
            eng->backlog_tap_suppress_until = eng->elapsed_ms + 1000;
            eng->frame_dirty = 1;
            return;
        }
    }
    if (eng->backlog_active && !eng->waiting_title &&
        !eng->sysg400_active && eng->backlog_count > 3) {
        int ty = 316 - eng->backlog_page * 204 / (eng->backlog_count - 3);
        if (x > 756 && x < 779 && y > ty - 2 && y < ty + 21) {
            eng->backlog_drag = 1;
            eng->backlog_drag_y = y;
            eng->backlog_drag_page = eng->backlog_page;
        }
        return;
    }
    if (eng->waiting_title != 2)
        return;
    for (i = 0; i < 4; i++) {
        int off;
        if (y < rows[i] - 3 || y >= rows[i] + 17)
            continue;
        off = 242 * eng->slider_value[i] / 256;
        if (x > 344 + off && x < 364 + off) {
            /* 拇指偏移拖动（FUN_0041ccc0）：按下不跳值 */
            eng->slider_drag = i;
            eng->slider_drag_start_x = x;
            eng->slider_drag_start_v = eng->slider_value[i];
        } else if (in_rect(x, y, 316, rows[i] - 3, 30, 20) ||
                   in_rect(x, y, 604, rows[i] - 3, 30, 20)) {
            eng->slider_hold = i;
            eng->slider_hold_track = 0;
            eng->slider_hold_dir = x < 344 ? -1 : 1;
            eng->slider_step = 1;
            eng->slider_step_countdown = 4;
            eng->slider_accum_ms = 0;
            slider_set_v(eng, i,
                         eng->slider_value[i] + eng->slider_hold_dir);
            if (--eng->slider_step_countdown <= 0) {
                eng->slider_step = 2;
                eng->slider_step_countdown = 8;
            }
        } else if (x > 344 && x < 586) {
            int center = 354 + off;
            eng->slider_hold = i;
            eng->slider_hold_track = 1;
            eng->slider_hold_x = x;
            eng->slider_step = 1;
            eng->slider_step_countdown = 4;
            eng->slider_accum_ms = 0;
            if (x != center)
                slider_set_v(eng, i, eng->slider_value[i] +
                             (x < center ? -1 : 1));
            if (--eng->slider_step_countdown <= 0) {
                eng->slider_step = 2;
                eng->slider_step_countdown = 8;
            }
        } else {
            continue;
        }
        eng->slider_tap_suppress = 1;
        eng->slider_tap_suppress_until = eng->elapsed_ms + 1000;
        return;
    }
}

static void title_b_tap(ogs2_engine *eng, int x, int y)
{
    static const int rows[4] = {119, 161, 187, 212};
    static const int switch_y[5] = {386, 416, 446, 478, 510};
    /* 暂存-确认：开关/单选/五开关/全屏入暂存，确认按钮才应用，
       右键取消丢弃；滑杆实时改 settings。 */
    ogs2_settings *s = eng->title_staged_valid ? &eng->title_staged
                                               : &eng->settings;
    int i;
    for (i = 0; i < 4; i++) { /* 滑杆：press 已处理则吞 tap；
       单独 tap 只步进 1（原版点击边沿不跳值/不 ±16） */
        int center;
        if (y < rows[i] - 3 || y >= rows[i] + 17)
            continue;
        center = 354 + 242 * eng->slider_value[i] / 256;
        if (in_rect(x, y, 316, rows[i] - 3, 30, 20) ||
            in_rect(x, y, 604, rows[i] - 3, 30, 20)) {
            if (eng->slider_tap_suppress &&
                eng->elapsed_ms <= eng->slider_tap_suppress_until) {
                eng->slider_tap_suppress = 0;
                return;
            }
            slider_set_v(eng, i, eng->slider_value[i] +
                         (x < 344 ? -1 : 1));
            slider_preview(eng, i, 1);
            return;
        }
        if (x > 344 && x < 586) {
            if (eng->slider_tap_suppress &&
                eng->elapsed_ms <= eng->slider_tap_suppress_until) {
                eng->slider_tap_suppress = 0;
                return;
            }
            if (x > 344 + 242 * eng->slider_value[i] / 256 &&
                x < 364 + 242 * eng->slider_value[i] / 256)
                return; /* 拇指 tap 无动作 */
            if (x != center)
                slider_set_v(eng, i, eng->slider_value[i] +
                             (x < center ? -1 : 1));
            return; /* 轨道无预览音 */
        }
    }
    eng->slider_tap_suppress = 0;
    /* 音频开关 BGM/语音/SE（暂存，确认才停声/应用） */
    if (in_rect(x, y, 642, 156, 74, 24)) {
        s->bgm_enabled = !s->bgm_enabled;
        play_ui_se(eng, "SSE003");
        return;
    }
    if (in_rect(x, y, 642, 182, 74, 24)) {
        s->voice_enabled = !s->voice_enabled;
        play_ui_se(eng, "SSE003");
        return;
    }
    if (in_rect(x, y, 642, 208, 74, 24)) {
        s->se_enabled = !s->se_enabled;
        play_ui_se(eng, "SSE003");
        return;
    }
    /* 全屏/窗口按侧设值（左=全屏，右=窗口）：即时生效不暂存 */
    if (in_rect(x, y, 358, 248, 104, 24)) {
        if (!s->fullscreen) { /* 已选侧点击无声无动作（原版） */
            eng->settings.fullscreen = 1;
            s->fullscreen = 1;
            play_ui_se(eng, "SSE003");
        }
        return;
    }
    if (in_rect(x, y, 484, 248, 104, 24)) {
        if (s->fullscreen) {
            eng->settings.fullscreen = 0;
            s->fullscreen = 0;
            play_ui_se(eng, "SSE003");
        }
        return;
    }
    /* 单选组A(y292)=自动等待 值3,2,1；组B(y321)=文字速度 值3,2,1,0
       （语义与旧记录对调，Ghidra 确证） */
    {
        static const int gx[4] = {368, 450, 534, 620};
        static const int gw[4] = {64, 64, 64, 94};
        for (i = 0; i < 3; i++) {
            if (in_rect(x, y, gx[i], 292, gw[i], 24)) {
                if (s->auto_speed_level != 3 - i) {
                    s->auto_speed_level = 3 - i; /* 组A 1..3 */
                    play_ui_se(eng, "SSE003");
                }
                return;
            }
        }
        for (i = 0; i < 4; i++) {
            if (in_rect(x, y, gx[i], 321, gw[i], 24)) {
                if (s->text_speed_level != 3 - i) {
                    s->text_speed_level = 3 - i;
                    play_ui_se(eng, "SSE003");
                }
                return;
            }
        }
    }
    for (i = 0; i < 5; i++) { /* 五开关按侧设值：点左=1 点右=0 */
        if (in_rect(x, y, 392, switch_y[i], 50, 20)) {
            int v = i == 0 ? 0 : 1;
            if (s->switches[i] != v) {
                s->switches[i] = v;
                play_ui_se(eng, "SSE003");
            }
            return;
        }
        if (in_rect(x, y, 515, switch_y[i], 50, 20)) {
            int v = i == 0 ? 1 : 0;
            if (s->switches[i] != v) {
                s->switches[i] = v;
                play_ui_se(eng, "SSE003");
            }
            return;
        }
    }
    if (in_rect(x, y, 648, 544, 68, 24)) { /* 确认：应用暂存 */
        eng->title_cursor = 60;
        apply_title_b(eng);
        play_ui_se(eng, "SSE001");
        close_title_transition(eng);
    }
}

/* MENU flags 三命中模式（Ghidra FUN_00415cb0）：
   0x10000000=矩形命中；0x20000000=alpha 命中；皆无=色键命中
   （像素 != 图集色键，默认左上角、opcode176 可改）。抑制位
   0x01000000 只管初绘/THUMB，不参与命中。原版严格内点
   （边像素不命中）；触屏扩张 8px 为移植适配，非原版几何。 */
static int chip_hit(ogs2_engine *eng, chip *c, int x, int y)
{
    int sx, sy;
    int64_t sx64, sy64;
    /* 冷门 w/h<=0：原版矩形 right<=left 严格内点恒不命中
       （FUN_00415cb0），触屏扩张不得把负宽 chip 扩成可点。
       坐标极端值全程 int64，禁止 c->x+c->w 溢出。 */
    if (c->w <= 0 || c->h <= 0)
        return 0;
    if ((int64_t)x < (int64_t)c->x - 8 ||
        (int64_t)x >= (int64_t)c->x + c->w + 8 ||
        (int64_t)y < (int64_t)c->y - 8 ||
        (int64_t)y >= (int64_t)c->y + c->h + 8)
        return 0; /* 触屏命中扩张，alpha 判定仍按原矩形内坐标钳制 */
    if (eng->menu_flags & 0x10000000)
        return 1; /* 矩形命中 */
    if (eng->has_menu_atlas) {
        sx64 = (int64_t)c->src_x[0] + ((int64_t)x - c->x);
        if (sx64 < c->src_x[0]) sx64 = c->src_x[0];
        if (sx64 >= (int64_t)c->src_x[0] + c->w)
            sx64 = (int64_t)c->src_x[0] + c->w - 1;
        sy64 = (int64_t)c->src_y[0] + ((int64_t)y - c->y);
        if (sy64 < c->src_y[0]) sy64 = c->src_y[0];
        if (sy64 >= (int64_t)c->src_y[0] + c->h)
            sy64 = (int64_t)c->src_y[0] + c->h - 1;
        if (sx64 < -2147483647 || sx64 > 2147483647 ||
            sy64 < -2147483647 || sy64 > 2147483647)
            return 0;
        sx = (int)sx64; sy = (int)sy64;
        if (sx < 0 || sy < 0 || sx >= eng->menu_atlas.width ||
            sy >= eng->menu_atlas.height)
            return 0;
        if (eng->menu_flags & 0x20000000) /* alpha 命中 */
            return eng->menu_atlas.alpha &&
                   eng->menu_atlas.alpha[sy * eng->menu_atlas.width + sx] > 0;
        /* 色键命中：像素 != 左上角透明色（FUN_00415cb0） */
        return eng->menu_atlas.px[sy * eng->menu_atlas.width + sx] !=
               eng->menu_atlas.colorkey;
    }
    return 1;
}

/* 窗口按钮表 0x45f910/948/980：dst 框图内，src=(srcX,25+17*state) */
static const int win_btn_dst[7][4] = {
    {0,0,0,0},{750,98,17,17},{750,125,17,17},{750,152,17,17},
    {731,173,17,17},{408,170,36,17},{352,170,36,17}
};
static const int win_btn_srcx[7] = {0,0,17,34,51,68,104};
static int win_btn_hit(ogs2_engine *eng, int x, int y)
{
    /* 原版 SYSG001M 8bpp 像素编号命中图（FUN_00411e50）：像素值
       1..6 即按钮号，x[1,799] y[391,599]。命中图有值优先；无值/
       无图时触屏扩张兜底（17x17 太小，点偏会落推进分支）。 */
    int i, best = 0, best_d = 0;
    if (!eng->window_visible || x <= 0 || x >= 800 || y <= 390 || y >= 600)
        return 0;
    if (eng->win_mask_state == 0) {
        ogs2_pak_entry entry;
        eng->win_mask_state = 2;
        if (find_entry(eng, OGS2_PAK_GRP, "SYSG001M", &entry) == OGS2_OK &&
            ogs2_grp_decode(entry.data, entry.size, &eng->win_mask) ==
                OGS2_OK)
            eng->win_mask_state = 1;
    }
    if (eng->win_mask_state == 1 && eng->win_mask.index &&
        x < eng->win_mask.width && y - 390 < eng->win_mask.height) {
        int v = eng->win_mask.index[(y - 390) * eng->win_mask.width + x];
        if (v >= 1 && v <= 6)
            return v;
    }
    for (i = 1; i <= 6; i++) {
        const int *r = win_btn_dst[i];
        int cx = r[0] + r[2] / 2, cy = r[1] + 390 + r[3] / 2;
        int dx = x - cx, dy = y - cy, d = dx * dx + dy * dy;
        int pad = i >= 5 ? 2 : 14; /* 快存/快读不扩张防误触 */
        if (x >= r[0] - pad && x < r[0] + r[2] + pad &&
            y >= r[1] + 390 - pad && y < r[1] + 390 + r[3] + pad &&
            (!best || d < best_d)) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

/* 快存槽103（原版 FUN_0040fc40 case5 写 0x67；槽102 是上一
   选择肢磁盘快照）。旧移植曾误写102：存在/读回退102 作迁移，
   新写一律103。存在结果缓存 500ms 防悬停逐帧查盘。 */
#define QUICK_SLOT 103
#define QUICK_SLOT_LEGACY 102
static int quick_save_exists(ogs2_engine *eng)
{
    ogs2_save_info info;
    if (eng->elapsed_ms < eng->quick_exists_until)
        return eng->quick_exists_cache;
    memset(&info, 0, sizeof(info));
    info.chapter = -1;
    eng->quick_exists_cache =
        eng->save_info_cb &&
        ((eng->save_info_cb(eng->save_user, QUICK_SLOT, &info) &&
          info.exists) ||
         (eng->save_info_cb(eng->save_user, QUICK_SLOT_LEGACY, &info) &&
          info.exists));
    eng->quick_exists_until = eng->elapsed_ms + 500;
    return eng->quick_exists_cache;
}
static int quick_load(ogs2_engine *eng)
{
    const uint8_t *data = NULL;
    size_t size = 0;
    if (!eng->save_load_cb)
        return 0;
    if ((!eng->save_load_cb(eng->save_user, QUICK_SLOT, &data, &size) ||
         !data || size == 0) &&
        (!eng->save_load_cb(eng->save_user, QUICK_SLOT_LEGACY,
                            &data, &size) || !data || size == 0))
        return 0;
    if (ogs2_engine_load(eng, data, size) != OGS2_OK)
        return 0;
    ogs2_engine_apply_volume(eng);
    return 1;
}
static int quick_save(ogs2_engine *eng)
{
    size_t size = 0;
    uint8_t *buf;
    int ok = 0;
    if (!eng->save_write_cb ||
        ogs2_engine_save(eng, NULL, 0, &size) != OGS2_OK)
        return 0;
    buf = (uint8_t *)malloc(size);
    if (!buf)
        return 0;
    if (ogs2_engine_save(eng, buf, size, &size) == OGS2_OK)
        ok = eng->save_write_cb(eng->save_user, QUICK_SLOT, buf,
                                size) != 0;
    free(buf);
    if (!ok)
        return 0;
    eng->quick_exists_cache = 1;
    eng->quick_exists_until = eng->elapsed_ms + 500;
    write_system_now(eng);
    return 1;
}

/* 窗口按钮逐钮谓词（悬停与点按共用；冷却另行冻结）。 */
static int win_btn_enabled(ogs2_engine *eng, int btn)
{
    /* config 字节13+14 同开时窗口按钮全关（FUN_00410230 入口） */
    if (eng->sys_config_valid && eng->sys_config[13] &&
        eng->sys_config[14])
        return 0;
    /* 逐钮谓词（FUN_0040ff10/fee0/d180/ff40/fe50/fe10）不排除
       选择肢：窗口按钮在选择中照常工作（auto/skip/backlog/
       鉴赏/快存读），backlog/鉴赏叠在选择上退出恢复。
       菜单/BOOK/系统画面/backlog/隐藏/转场/动画/MOVIE 仍挡
       （按钮不可见或下层状态不可恢复）。 */
    if (!eng->window_visible || eng->waiting_title || eng->confirm_kind ||
        eng->waiting_book ||
        eng->book_retained || eng->waiting_menu ||
        eng->backlog_active || eng->sysg400_active || eng->window_hidden ||
        eng->effect_type >= 0 || eng->anim_active || eng->movie_active ||
        eng->done)
        return 0;
    switch (btn) {
    case 1:
        return eng->auto_mode || (!eng->skip_mode && !eng->ctrl_skip && !eng->force_unread);
    case 2:
        return eng->skip_mode || !eng->auto_mode;
    case 3:
        return eng->backlog_count >= 2;
    case 4:
    case 6:
        if (!eng->btn_enabled)
            return 0;
        if (btn == 4)
            return 1;
        /* flags==0 谓词含 Ctrl（FUN_0040fe10） */
        return !eng->auto_mode && !eng->skip_mode && !eng->ctrl_skip;
    case 5:
        return !eng->auto_mode && !eng->skip_mode && !eng->ctrl_skip &&
               quick_save_exists(eng);
    default:
        return 0;
    }
}

/* 进入鉴赏：载 SYSG400 底图/401 图集/402 索引命中图，进出
   effect18 转场。原版任一载图失败不进入；移植降级：400 缺失
   不进入（现行为），401/402 缺失保持现行为整图进入（无图块/
   无悬停，退出 chip 仍可点），不崩溃。 */
/* force=1 壳菜单长按后门：保留下层 chip/thumb（主菜单/系统画面
   退出后原样恢复），鉴赏内全解锁（含块19）仅作弊状态，
   不改 V 变量、不写存档，退出即恢复原解锁集。force=2 只保留下层不解锁（主菜单普通
   进入，修 waiting_menu 时窗口按钮谓词挡死鉴赏）。 */
static int sysg400_open_ex(ogs2_engine *eng, int force)
{
    int i;
    if (!eng->has_sysg400) {
        if (!load_image(eng, &eng->sysg400,
                        (const uint8_t *)"SYSG400", 7, NULL))
            return 0;
        eng->has_sysg400 = 1;
    }
    if (eng->has_sysg401 != 1 &&
        load_image(eng, &eng->sysg401,
                   (const uint8_t *)"SYSG401", 7, NULL))
        eng->has_sysg401 = 1; /* 失败不写 has_*，下次重试 */
    if (eng->has_sysg402 != 1 &&
        load_image(eng, &eng->sysg402,
                   (const uint8_t *)"SYSG402", 7, NULL))
        eng->has_sysg402 = 1;
    if (!force) {
        /* 入口清脚本 chip（与 BOOK 不清相反） */
        eng->chip_count = 0;
        eng->menu_visible = 0;
        eng->hover_chip = -1;
        eng->menu_cursor = 0;
        eng->pending_menu_hover0 = 0;
        eng->thumb_count = 0;
    }
    sysg400_compute_unlocked(eng);
    if (force == 1) { /* 作弊全解锁：只改本次鉴赏解锁集 */
        for (i = 0; i < 20; i++)
            eng->sysg_unlocked[i] = i >= 7; /* 块19 替代 0-6，同原版全解锁 */
    }
    eng->sysg_hover = -1;
    eng->sysg_desc_alpha = 0;
    eng->sysg_exit_hover = 0;
    eng->sysg_cursor = -2;
    eng->win_btn_hover = 0;
    eng->sysg_accum_ms = 0;
    for (i = 0; i < 20; i++) {
        eng->sysg_pulse[i] = 0;
        eng->sysg_pulse_dir[i] = 4;
    }
    (void)ogs2_engine_frame(eng); /* 快照当前画面供转场 */
    eng->sysg400_active = 1;
    eng->win_btn_state[4] = 2;
    system_transition(eng, 2); /* 鉴赏 idx2 步长16 */
    play_ui_se(eng, "SSE003");
    eng->frame_dirty = 1;
    return 1;
}

static void sysg400_close(ogs2_engine *eng)
{
    (void)ogs2_engine_frame(eng); /* 快照鉴赏画面供转场 */
    eng->sysg400_active = 0;
    eng->sysg_hover = -1;
    eng->sysg_exit_hover = 0;
    eng->sysg_desc_alpha = 0;
    eng->win_btn_hover = 0;
    eng->win_btn_state[4] = 0;
    system_transition(eng, 2); /* 鉴赏 idx2 步长16 */
    play_ui_se(eng, "SSE002");
    eng->frame_dirty = 1;
}

/* 门控/冷却失败落穿 return 0，仅成功消费 return 1。 */
static int win_btn_tap(ogs2_engine *eng, int x, int y)
{
    int btn = win_btn_hit(eng, x, y);
    if (!btn || !win_btn_enabled(eng, btn))
        return 0;
    if (eng->elapsed_ms < eng->win_btn_cooldown_until)
        return 0;
    switch (btn) {
    case 1:
        if (eng->auto_mode) {
            set_auto_mode(eng, 0);
            play_ui_se(eng, "SSE002");
        } else {
            set_auto_mode(eng, 1);
            play_ui_se(eng, "SSE003");
        }
        break;
    case 2:
        if (eng->skip_mode) {
            stop_skip_mode(eng);
            play_ui_se(eng, "SSE002"); /* UI 独立通道必响 */
        } else {
            start_skip_mode(eng, 1);
            play_ui_se(eng, "SSE003");
        }
        break;
    case 3:
        if (!backlog_open(eng))
            return 0;
        play_ui_se(eng, "SSE003");
        break;
    case 4:
        if (!sysg400_open_ex(eng, 0))
            return 0; /* 载图失败不进入，落穿 */
        break;
    case 5:
        if (!quick_load(eng))
            return 0;
        eng->win_btn_cooldown_until = eng->elapsed_ms + 400;
        eng->win_btn_state[5] = 2;
        play_ui_se(eng, "SSE003");
        break;
    case 6:
        if (!quick_save(eng))
            return 0;
        eng->win_btn_cooldown_until = eng->elapsed_ms + 400;
        eng->win_btn_state[6] = 2;
        play_ui_se(eng, "SSE003");
        break;
    default:
        return 0;
    }
    eng->frame_dirty = 1;
    return 1;
}

/* MSG confirm 推进（tap 与滚轮下共用）：补全本页 -> 翻页 -> 推进 VM。
   返回 1 表示已处理。 */
static int msg_confirm(ogs2_engine *eng)
{
    if (!eng->waiting_msg)
        return 0;
    if (eng->skip_mode || eng->auto_mode) {
        /* 原版L2625: 点击只清模式消费输入, 不补全不推进;
           auto定时已启动则继续到期推进(L2842) */
        if (eng->auto_mode && eng->box.shown_chars >= msg_page_target(eng))
            eng->msg_auto_armed = 1;
        set_auto_mode(eng, 0); /* auto 不误清 G50 */
        stop_skip_mode(eng);
        return 1;
    }
    eng->msg_auto_armed = 0;
    if (eng->box.shown_chars < msg_page_target(eng)) {
        msg_complete_page(eng);
        return 1;
    }
    if (msg_advance_page(eng))
        return 1; /* 清屏继续下一页 */
    msg_finish(eng);
    return 1;
}


/* ---- 原版顶部菜单 SYSG006（FUN_0040d9d0 打开/dab0 关闭/
   dc10 更新/df20 按下态/df90 谓词，矩形表 DAT_0045f7b0 实读）：
   800x28 金条五项 SAVE/LOAD/CONFIG/QUIT/EXIT，dst x 依次
   32/120/208/296/384 宽 80；hover 源 (i*80,56)、按下源
   (400+i*80,56)，均 80x28。TITLE 脚本不开（d9d0 比对脚本名）。
   桌面原版窗口消息 y<28 请求开、y>=28 请求关；触屏下拉与
   掌机/PS2 按键由壳层调 show/toggle。点击后按下态计数 8 帧
   （50fps=160ms）再关条、播 SSE003（通道8）、执行系统画面。 */
static const int top_rects[5][4] = {
    {32, 0, 80, 28}, {120, 0, 80, 28}, {208, 0, 80, 28},
    {296, 0, 80, 28}, {384, 0, 80, 28}
};
static const int top_cmds[5] = {1, 2, 3, 4, 11};
static int top_can_open(ogs2_engine *eng)
{
    return eng && !eng->done &&
           strcmp(ogs2_vm_script_name(eng->vm), "TITLE") != 0;
}
static int top_item_enabled(ogs2_engine *eng, int i)
{
    /* 谓词 df90 与 command(1/2/3/4/11) 执行门一致，hover 不亮
       执行不了的项：转场/选择/书本/鉴赏/backlog 中五项全挡。 */
    if (eng->effect_type >= 0 || eng->waiting_choice ||
        eng->waiting_book || eng->sysg400_active ||
        eng->backlog_active)
        return 0;
    switch (i) {
    case 0: return eng->btn_enabled &&
                   !(eng->waiting_title == 1 && eng->title_save_mode);
    case 1: return !(eng->waiting_title == 1 && !eng->title_save_mode);
    case 2: return eng->waiting_title != 2;
    case 3: return eng->confirm_kind != 1;
    case 4: return eng->confirm_kind != 2;
    default: return 0;
    }
}
static int top_hit(ogs2_engine *eng, int x, int y)
{
    int i;
    if (y < 0 || y >= 28)
        return -1;
    for (i = 0; i < 5; i++)
        if (x > top_rects[i][0] && x < top_rects[i][0] + top_rects[i][2] &&
            top_item_enabled(eng, i))
            return i;
    return -1;
}
static void top_hide(ogs2_engine *eng)
{
    if (!eng->top_visible)
        return;
    eng->top_visible = 0;
    eng->top_hover = -1;
    eng->top_press_item = -1;
    eng->top_press_ms = 0;
    eng->top_pending_cmd = 0;
    eng->top_key_mode = 0;
    eng->frame_dirty = 1;
}
int ogs2_engine_top_menu_show(ogs2_engine *eng, int show)
{
    if (!eng)
        return 0;
    if (!show) {
        top_hide(eng);
        return 1;
    }
    if (!top_can_open(eng))
        return 0;
    if (!eng->top_visible) {
        eng->top_visible = 1;
        eng->top_hover = -1; /* 原版打开 hover 初值 -1 */
        eng->top_press_item = -1;
        eng->top_press_ms = 0;
        eng->top_pending_cmd = 0;
        eng->top_key_mode = 0;
        eng->frame_dirty = 1;
    }
    return 1;
}
int ogs2_engine_top_menu_toggle(ogs2_engine *eng)
{
    if (!eng)
        return 0;
    if (eng->top_visible) {
        top_hide(eng);
        return 1;
    }
    if (!ogs2_engine_top_menu_show(eng, 1))
        return 0;
    eng->top_key_mode = 1;
    /* 按键调出默认选中首个可用项，方向键即可选 */
    {
        int i;
        for (i = 0; i < 5; i++)
            if (top_item_enabled(eng, i)) {
                eng->top_hover = i;
                break;
            }
    }
    return 1;
}
int ogs2_engine_top_menu_active(const ogs2_engine *eng)
{ return eng ? eng->top_visible : 0; }
int ogs2_engine_top_menu_hover(const ogs2_engine *eng)
{ return eng && eng->top_visible ? eng->top_hover : -1; }
static void top_press(ogs2_engine *eng, int i)
{
    eng->top_hover = i;
    eng->top_press_item = i;
    eng->top_press_ms = 160; /* 原版计数 8 帧 */
    eng->top_pending_cmd = top_cmds[i];
    eng->frame_dirty = 1;
}
static void top_update(ogs2_engine *eng, uint32_t dt_ms)
{
    int cmd;
    if (!eng->top_visible || !eng->top_pending_cmd)
        return;
    eng->top_press_ms -= (int)dt_ms;
    if (eng->top_press_ms > 0)
        return;
    cmd = eng->top_pending_cmd;
    top_hide(eng); /* 原版先关条恢复顶部画面再执行 */
    play_ui_se(eng, "SSE003");
    ogs2_engine_command(eng, cmd);
    eng->frame_dirty = 1;
}
static void draw_top_menu(ogs2_engine *eng)
{
    int i, item;
    if (!eng->top_visible)
        return;
    if (eng->top_img_state == 0) {
        ogs2_pak_entry entry;
        eng->top_img_state = 2;
        if (find_entry(eng, OGS2_PAK_GRP, "SYSG006", &entry) == OGS2_OK &&
            ogs2_grp_decode(entry.data, entry.size, &eng->top_img) == OGS2_OK)
            eng->top_img_state = 1;
    }
    if (eng->top_img_state == 1) {
        blit_rect_alpha_or_key(&eng->fb, &eng->top_img, 0, 0, 0, 0,
                               800, 28);
        item = eng->top_press_item >= 0 ? eng->top_press_item
                                        : eng->top_hover;
        if (item >= 0)
            blit_rect_alpha_or_key(&eng->fb, &eng->top_img,
                                   top_rects[item][0], 0,
                                   (eng->top_press_item >= 0 ? 400 : 0) +
                                       item * 80,
                                   56, 80, 28);
        return;
    }
    /* 缺 SYSG006 降级：深色条+金边，hover/按下提亮（无字，
       不冒充原版；真包必有此图） */
    ogs2_fb_fill_rect(&eng->fb, 0, 0, 800, 28, ogs2_rgb565(38, 32, 24));
    ogs2_fb_fill_rect(&eng->fb, 0, 27, 800, 1, ogs2_rgb565(201, 162, 39));
    for (i = 0; i < 5; i++) {
        int on = i == eng->top_press_item || i == eng->top_hover;
        ogs2_fb_fill_rect(&eng->fb, top_rects[i][0] + 2, 3, 76, 22,
                          on ? ogs2_rgb565(120, 96, 40)
                             : ogs2_rgb565(58, 50, 38));
    }
}

void ogs2_engine_tap(ogs2_engine *eng, int x, int y)
{
if (!eng || eng->done)
return;
eng->force_unread = 0; /* 确认键清小键盘0锁存（原版 0x201） */
eng->frame_dirty = 1;
if (!eng->waiting_title && !eng->confirm_kind)
    eng->onkey_idle_ms = eng->elapsed_ms;
if (eng->effect_type >= 0 &&
    (eng->waiting_title || eng->confirm_kind))
    return; /* 系统画面转场期不输入（原版） */
if (eng->top_visible && !eng->top_pending_cmd) {
    int item = top_hit(eng, x, y);
    if (item >= 0) { top_press(eng, item); return; }
    if (y < 28)
        return; /* 条上空白/不可用项不穿透推进 */
    top_hide(eng);
    if (eng->touch_mode)
        return; /* 触屏点条外隐藏，不误推进 */
}
if (eng->confirm_kind) { confirm_tap(eng, x, y); return; }
if (eng->window_fade_dir && !eng->waiting_title &&
    !eng->sysg400_active && !eng->backlog_active) {
    if (eng->window_fade_dir < 0 && eng->window_hidden) {
        eng->window_hidden = 0; /* 淡出中点按反向恢复 */
        eng->window_fade_dir = 1;
        eng->window_fade_block = 0;
    }
    return; /* 窗口淡变期输入冻结（原版状态0x87/隐藏状态机） */
}
/* ONKEY kind0 只由 confirm 触发；系统画面期间不触发（原版
   游戏 update 不跑），其余 overlay 之前处理 */
if (eng->onkey_active && eng->onkey_kind == 0 &&
    onkey_can_trigger(eng)) {
eng->onkey_active = 0;
clear_onkey_blocking(eng);
ogs2_vm_jump_label(eng->vm, (const uint8_t *)eng->onkey_label,
strlen(eng->onkey_label));
return;
}
/* 系统画面冻结其余 tap */
if (eng->waiting_title == 1) { title_a_tap(eng, x, y); return; }
if (eng->waiting_title == 2) { title_b_tap(eng, x, y); return; }
if (eng->sysg400_active) {
/* 只退出 chip (686,556,100x34) 左键退出（SSE002），其余忽略；
   窗口按钮在鉴赏态不工作（原版 FUN_00410660 gate e44!=0xd1，
   btn4 区域不可见更不能退出）；进出转场期不输入 */
if (eng->effect_type < 0 && in_rect(x, y, 686, 556, 100, 34)) {
eng->sysg_cursor = -2;
sysg400_close(eng);
}
return;
}
if (eng->backlog_active) {
/* 原版 FUN_0040ccxx：上箭头 (760..775,78..93) 向旧、下箭头
   (760..775,353..368) 向新；条目命中 (x0,x0+528)x[64+104i,+104)
   且有语音才重播（FUN_0040d500）；左键不退出。 */
int shown, x0 = eng->backlog_ev ? TEXT_X_EV : TEXT_X;
if (eng->backlog_tap_suppress &&
eng->elapsed_ms <= eng->backlog_tap_suppress_until &&
((eng->backlog_tap_suppress < 0 && x >= 760 && x <= 775 &&
  y >= 78 && y <= 93) ||
 (eng->backlog_tap_suppress > 0 && x >= 760 && x <= 775 &&
  y >= 353 && y <= 368))) {
eng->backlog_tap_suppress = 0; /* press 已滚，tap 不重复 */
return;
}
eng->backlog_tap_suppress = 0;
if (x >= 760 && x <= 775 && y >= 78 && y <= 93) {
backlog_scroll(eng, -1);
return;
}
if (x >= 760 && x <= 775 && y >= 353 && y <= 368) {
backlog_scroll(eng, 1);
return;
}
for (shown = 0; shown < 3; shown++) {
int bi = backlog_shown(eng, shown);
if (bi >= 0 && x >= 695 && x < 759 &&
    y >= 64 + shown * 104 + 68 && y < 64 + shown * 104 + 98) {
backlog_rollback(eng, bi); /* 回跳按钮：跳回该句 */
return;
}
if (bi >= 0 && x > x0 && x < x0 + 528 &&
    y >= 64 + shown * 104 && y < 64 + (shown + 1) * 104 &&
    eng->backlog[bi].voice[0]) {
eng->backlog_hover = shown;
play_audio(eng, OGS2_AUDIO_VOICE,
           (const uint8_t *)eng->backlog[bi].voice,
           strlen(eng->backlog[bi].voice), 0);
break;
}
}
return; /* 左键不退出 backlog（原版） */
}
if (eng->waiting_book) {
int i;
if (eng->effect_type >= 0)
return; /* 入场 effect18 转场期不输入 */
for (i = 0; i < eng->book_chips; i++) {
const int *r = book_rects[i];
if (x >= r[0] && x < r[0] + r[2] &&
y >= r[1] && y < r[1] + r[3]) {
eng->book_hover = i;
eng->book_cursor = i;
play_ui_se(eng, "nse612");
ogs2_audio_stop_chan(eng->audio, OGS2_AUDIO_BGM, 0);
eng->bgm_name[0] = 0;
eng->book_fade_until = 0;
ogs2_vm_set_var(eng->vm, 4, 51, i);
eng->waiting_book = 0;
eng->book_retained = 1; /* 保留 book 画面至下次 BG */
return;
}
}
return;
}
if (eng->window_hidden) {
    eng->window_hidden = 0;
    window_fade_start(eng, 1, 0); /* 右键隐藏后恢复淡入 */
    return;
}
if (eng->movie_active) {
if (eng->movie_click_skip)
    movie_finish(eng);
return;
}
if (eng->anim_active)
return; /* ANIM 点按不可跳过（原版无输入检查） */
if (eng->waiting_menu) {
if (eng->effect_type >= 0) {
/* MENU_RUN 转场 tap：跳过转场并处理本次点选（触屏体感，
   只跳过会让真机点菜单像没反应） */
{ int fin_type = eng->effect_type;
eng->effect_progress = eng->effect_end;
eng->effect_work_jump = 1;
effect_finish_partial_preserve(eng, fin_type, 1); }
if (eng->pending_menu_hover0 && eng->chip_count > 0) {
eng->hover_chip = 0;
eng->menu_cursor = 0;
eng->menu_desc_suppressed = 0;
eng->chips[0].drawn = !eng->chips[0].dead;
eng->pending_menu_hover0 = 0;
}
}
{
int i;
for (i = 0; i < eng->chip_count; i++) { /* 重叠取最先，与 hover 一致 */
chip *c = &eng->chips[i];
if (!c->dead && chip_hit(eng, c, x, y)) {
eng->waiting_menu = 0;
eng->hover_chip = i; /* 选中保留 hover */
eng->menu_cursor = i;
eng->menu_desc_suppressed = 0;
/* menu_visible 保留：选中保留 chip 至下次 BG */
ogs2_vm_jump_label(eng->vm, (const uint8_t *)c->label,
strlen(c->label));
break;
}
}
}
return;
}
if (eng->menu_visible && !eng->waiting_menu) {
int i; for (i = 0; i < eng->chip_count; i++)
if (eng->chips[i].drawn && !eng->chips[i].dead &&
chip_hit(eng, &eng->chips[i], x, y)) return;
}
if (eng->effect_type >= 0) { /* 点按跳过转场 */
int fin_type = eng->effect_type;
eng->effect_progress = eng->effect_end;
eng->effect_work_jump = 1;
if (eng->effect_flag == 1)
eng->window_visible = 1;
effect_finish_partial_preserve(eng, fin_type, 1);
if (eng->pending_menu_hover0 && eng->waiting_menu &&
eng->chip_count > 0) {
eng->hover_chip = 0;
eng->menu_cursor = 0;
eng->menu_desc_suppressed = 0;
eng->chips[0].drawn = !eng->chips[0].dead;
eng->pending_menu_hover0 = 0;
}
if (eng->pending_effect_type >= 0) {
/* [effect] 点按只跳当前段 (FUN_00421600 cur=end), 第二段照常启动;
   finish 已合成第一段终帧, helper 预合成后起第二段 */
start_pending_effect(eng);
}
return;
}
if (win_btn_tap(eng, x, y))
return;
if (eng->waiting_pause) {
eng->waiting_pause = 0;
return;
}
if (eng->waiting_choice) {
uint32_t i, count;
if (eng->choice_progress < 256 || eng->choice_exiting) {
/* 入场/退出动画期原版等待 opcode 0x88（非 0x93），update
   前置 confirm 清 skip（402510），无 skip 时清 auto
   （402920），一次点按只清一个。 */
if (eng->skip_mode)
stop_skip_mode(eng);
else if (eng->auto_mode)
set_auto_mode(eng, 0);
return;
}
count = ogs2_engine_choice_count(eng);
for (i = 0; i < count; i++) {
int rx, ry, rw, rh;
ogs2_engine_choice_rect(eng, i, &rx, &ry, &rw, &rh);
if (x > rx + 4 && x < rx + rw - 4 && y > ry + 2 && y < ry + rh - 2) {
eng->choice_hover = (int)i;
/* 确认不写键盘 cursor（原版 case 0x93 只用 hover） */
if (eng->pending_choice.vm_buf) { /* 选中提交上一选择肢快照 */
    snap_clear(&eng->prev_choice);
    eng->prev_choice = eng->pending_choice;
    memset(&eng->pending_choice, 0, sizeof(eng->pending_choice));
    /* 所有权转移给 prev，pending 只清指针不释放 */
}
eng->choice_exiting = 1; /* 退出动画 512 步8，VM 阻塞 */
eng->choice_exit_progress = 0;
eng->choice_exit_total = 512;
eng->choice_exit_step = (eng->skip_mode || !effect_enabled(eng)) ? 256 : 8;
eng->choice_exit_sel = (int)i;
eng->choice_accum_ms = 0;
play_ui_se(eng, "SSE001");
return;
}
}
/* 空白 tap 清 skip+auto */
set_auto_mode(eng, 0);
stop_skip_mode(eng);
return;
}
if (msg_confirm(eng))
return;
if (eng->wait_ms > 0 && eng->wait_click_skip)
eng->wait_ms = 0;
if (eng->waiting_se) {
if (eng->waiting_voice || se_script_chan(eng->waiting_se_chan))
ogs2_audio_stop_chan(eng->audio, eng->waiting_voice ? OGS2_AUDIO_VOICE : OGS2_AUDIO_SE, eng->waiting_se_chan);
clear_audio_slot(eng, eng->waiting_voice ? OGS2_AUDIO_VOICE : OGS2_AUDIO_SE, eng->waiting_se_chan, 0);
eng->waiting_se = 0; eng->waiting_voice = 0;
}
}

/* 右键/Esc 取消（原版 bit1）：正文隐藏窗口、backlog 退出、系统画面返回
   （TITLE_B 丢弃暂存不应用）、SYSG400 退出+SSE002、chip 菜单 flags
   bit0 选 chip0、选择肢无效。ONKEY kind0 不由右键触发。 */
void ogs2_engine_cancel(ogs2_engine *eng, int x, int y)
{
    (void)x; (void)y;
    if (!eng || eng->done) return;
    eng->frame_dirty = 1;
    if (!eng->waiting_title && !eng->confirm_kind)
        eng->onkey_idle_ms = eng->elapsed_ms; /* 游戏模式 idle 重置 */
    if (eng->effect_type >= 0 &&
        (eng->waiting_title || eng->confirm_kind))
        return; /* 转场期取消无效 */
    if (eng->top_visible && !eng->top_pending_cmd) {
        top_hide(eng); /* 取消先关顶部条，不连带隐藏窗口/退画面 */
        return;
    }
    if (eng->confirm_kind) { /* 右键=否（原版 bit1） */
        play_ui_se(eng, "SSE002");
        confirm_no(eng);
        return;
    }
    if (eng->sysg400_active) {
        if (eng->effect_type < 0)
            sysg400_close(eng); /* 右键退出 + SSE002 + effect18 */
        return;
    }
    if (eng->backlog_active && !eng->waiting_title && !eng->waiting_book) {
        /* 长按/右键点条目=回跳该句；点空白=退出（原版 bit1） */
        int shown, x0 = eng->backlog_ev ? TEXT_X_EV : TEXT_X;
        for (shown = 0; shown < 3; shown++) {
            int bi = backlog_shown(eng, shown);
            if (bi >= 0 && x > x0 && x < x0 + 528 &&
                y >= 64 + shown * 104 && y < 64 + (shown + 1) * 104 &&
                backlog_rollback(eng, bi))
                return;
        }
        backlog_close(eng);
        return;
    }
    if (eng->cg_replay && !eng->waiting_menu) {
        cg_jump(eng, "KAISOU", eng->cg_cheat_active); /* 回跳回想列表 */
        return;
    }
    if (eng->waiting_title) {
        if (eng->title_confirm_slot >= 0) {
            eng->title_confirm_slot = -1; /* 右键只关确认框 */
            eng->title_hover = -1;
            play_ui_se(eng, "SSE002");
            return;
        }
        if (eng->title_save_stay_until)
            return; /* 存后停留 state10 只认 confirm/超时，右键无效 */
        play_ui_se(eng, "SSE002");
        eng->title_staged_valid = 0;
        close_title_transition(eng); /* 拖动中取消不留 drag/预览 */
        return;
    }
    if (eng->waiting_book) return;
    if (eng->window_fade_dir) {
        if (eng->window_fade_dir < 0 && eng->window_hidden) {
            eng->window_hidden = 0;
            eng->window_fade_dir = 1;
            eng->window_fade_block = 0;
        }
        return; /* 淡变期冻结 */
    }
    if (eng->window_hidden) {
        eng->window_hidden = 0;
        window_fade_start(eng, 1, 0);
        return;
    }
    if (eng->waiting_menu) {
        if (eng->effect_type >= 0)
            return; /* 转场期 cancel 不选 chip0 */
        if ((eng->menu_flags & 1) && eng->chip_count > 0 &&
            !eng->chips[0].dead) {
            eng->waiting_menu = 0; eng->hover_chip = 0; /* 选中保留 hover */
            eng->menu_cursor = 0;
            eng->menu_desc_suppressed = 0;
            ogs2_vm_jump_label(eng->vm, (const uint8_t *)eng->chips[0].label,
                               strlen(eng->chips[0].label));
        }
        return;
    }
    if (eng->waiting_choice) return;
    if (eng->waiting_msg || eng->window_visible) {
        eng->window_hidden = 1;
        window_fade_start(eng, -1, 0); /* 右键隐藏淡出 */
    }
}
/* 滚轮独立入口（与 confirm 拆开）：光标态上=prev 下=next；
   backlog 内逐条滚动；正文滚轮上进 backlog、滚轮下只推进
   MSG/PAUSE。见 docs/input-audit.md。 */
void ogs2_engine_wheel(ogs2_engine *eng, int dir, int x, int y)
{
    (void)x; (void)y;
    if (!eng || eng->done || dir == 0) return;
    eng->frame_dirty = 1;
    /* 光标态：滚轮上=prev、下=next（原版 wheel 置 Up/Down 位，
       FUN_00423330 0x404/0x208；菜单/书本/鉴赏/确认/系统画面
       均走 prev/next，不进 backlog、不选中）。 */
    if (eng->confirm_kind || eng->waiting_title ||
        eng->sysg400_active ||
        (!eng->backlog_active &&
         (eng->waiting_book || eng->waiting_choice ||
          eng->waiting_menu))) {
        ogs2_engine_cursor_move(eng, dir);
        return;
    }
    if (eng->backlog_active) {
        backlog_scroll(eng, dir); /* 最新处滚轮下不退出 */
        return;
    }
    if (eng->window_hidden)
        return;
    if (dir < 0) {
        /* 进入门（FUN_0040c970/40d180）：窗口可见、非转场/动画/
           MOVIE、历史>=2；选择/菜单 opcode 已在光标态分流。 */
        if (eng->window_visible && eng->effect_type < 0 &&
            !eng->movie_active && !eng->anim_active)
            backlog_open(eng);
        return;
    }
    /* 滚轮下：只推进 MSG / PAUSE（confirm 位不置，不触发
       ONKEY/WAIT_ALT/SE_WAIT/MOVIE/转场/窗口按钮）。 */
    if (eng->movie_active || eng->anim_active || eng->effect_type >= 0)
        return;
    if (msg_confirm(eng))
        return;
    if (eng->waiting_pause)
        eng->waiting_pause = 0;
}
int ogs2_engine_backlog_active(const ogs2_engine *eng){ return eng ? eng->backlog_active : 0; }
void ogs2_engine_set_touch_mode(ogs2_engine *eng, int on)
{ if (eng) eng->touch_mode = on != 0; }
int ogs2_engine_touch_mode(const ogs2_engine *eng)
{ return eng ? eng->touch_mode : 0; }
int ogs2_engine_backlog_page(const ogs2_engine *eng)
{ return eng ? eng->backlog_page : 0; }
int ogs2_engine_dragging(const ogs2_engine *eng)
{ return eng && (eng->backlog_drag || eng->slider_drag >= 0 ||
                 eng->slider_hold >= 0); }
int ogs2_engine_window_hidden(const ogs2_engine *eng){ return eng ? eng->window_hidden : 0; }
int ogs2_engine_msg_visible(const ogs2_engine *eng){
    return eng && eng->box.visible && eng->box.text && !eng->window_hidden &&
           !eng->waiting_title && !eng->waiting_book && !eng->waiting_menu &&
           !eng->backlog_active;
}
int ogs2_engine_auto_mode(const ogs2_engine *eng){ return eng ? eng->auto_mode : 0; }
int ogs2_engine_skip_mode(const ogs2_engine *eng){ return eng ? eng->skip_mode : 0; }
ogs2_err ogs2_engine_get_str_var(const ogs2_engine *eng, int32_t index,
                                 const uint8_t **ptr, size_t *len)
{
    if (!eng || !eng->vm)
        return OGS2_ERR_INVAL;
    return ogs2_vm_get_str_var(eng->vm, index, ptr, len);
}

/* 命令门控：logo/转场/选择/书本/系统画面/done 按原版谓词挡。 */
static int command_blocked(ogs2_engine *eng)
{
    int32_t g70 = 1;
    if (eng->done || eng->effect_type >= 0 || eng->waiting_choice ||
        eng->waiting_book || eng->waiting_title || eng->confirm_kind ||
        eng->sysg400_active || eng->backlog_active)
        return 1;
    ogs2_vm_get_var(eng->vm, 8, 70, &g70);
    if (g70 == 0 && strcmp(ogs2_vm_script_name(eng->vm), "TITLE") == 0 &&
        !eng->waiting_menu)
        return 1; /* logo 播放中 */
    return 0;
}
/* auto/skip 谓词（FUN_0040ff10/fee0）：系统画面/鉴赏/隐藏挡；
   auto 开另需 flags==0（skip/Ctrl 关），skip 开另需 auto 关+
   非 backlog。选择/菜单/BOOK/转场不挡（原版加速键可达）。
   logo 中仍挡（折叠菜单体感，顶部菜单 TITLE 中不开）。 */
static int toggle_blocked(ogs2_engine *eng)
{
    int32_t g70 = 1;
    if (eng->done || eng->waiting_title || eng->confirm_kind ||
        eng->sysg400_active || eng->window_hidden)
        return 1;
    ogs2_vm_get_var(eng->vm, 8, 70, &g70);
    return g70 == 0 &&
           strcmp(ogs2_vm_script_name(eng->vm), "TITLE") == 0 &&
           !eng->waiting_menu;
}
int ogs2_engine_toggle_auto(ogs2_engine *eng)
{
    if (!eng || toggle_blocked(eng))
        return 0;
    if (eng->auto_mode) {
        set_auto_mode(eng, 0); /* auto 不碰 G50 */
    } else {
        if (eng->skip_mode || eng->ctrl_skip || eng->force_unread)
            return 0; /* FUN_0040ff10 模式字全0谓词门控 */
        set_auto_mode(eng, 1); /* cfg13/15 镜像同步 */
    }
    eng->frame_dirty = 1;
    return 1;
}
int ogs2_engine_toggle_skip(ogs2_engine *eng)
{
    if (!eng || toggle_blocked(eng) || eng->backlog_active)
        return 0; /* FUN_0040fee0 */
    if (eng->skip_mode)
        stop_skip_mode(eng);
    else {
        if (eng->auto_mode)
            return 0;
        start_skip_mode(eng, 1);
    }
    eng->frame_dirty = 1;
    return 1;
}
void ogs2_engine_set_ctrl_skip(ogs2_engine *eng,int on){ if(eng) eng->ctrl_skip=on; }
/* 小键盘0边沿锁存/解除（原版 FUN_004041a0 flags bit12） */
void ogs2_engine_toggle_force_unread(ogs2_engine *eng)
{ if (eng) { eng->force_unread = !eng->force_unread; eng->frame_dirty = 1; } }
int ogs2_engine_force_unread(const ogs2_engine *eng)
{ return eng ? eng->force_unread : 0; }
/* 折叠菜单命令：1存档 2读档 3设置 4回标题确认 5回想 6隐藏 7重播logo
   8自动 9快进 10鉴赏 11退出确认。返回 0=被挡（壳层不关面板）。
   原版顶部菜单五项（FUN_0040dc10/40e000：存/读/设置/回标题/退出）
   在系统画面间可直接切换，谓词 FUN_0040fea0/fec0/e1b0/df90：
   存档需 BTN_EN(83) 允许且不在存档画面、读档不在读档画面、
   设置不在设置画面、回标题/退出不在各自确认框。 */
int ogs2_engine_command(ogs2_engine *eng, int cmd)
{
    if (!eng)
        return 0;
    if (cmd == 7 || cmd == 15) { /* 重播 logo/首运行重置：壳层功能，
                                    原版无此命令，保持立即 */
        if (!script_preload_ok(eng, "TITLE"))
            return 0; /* 失败不改 G、不 reset */
        ogs2_vm_set_var(eng->vm, 8, 70, 0); /* 7 只清 G70，不清 G100 等 */
        if (cmd == 15)
            ogs2_vm_set_var(eng->vm, 8, 100, 0); /* 首运行：logo+OP 都重演 */
        engine_reset_run(eng, 1);
        if (ogs2_vm_start(eng->vm, "TITLE") != OGS2_OK)
            return 0;
        sync_prev_script(eng);
        read_switch(eng);
        eng->frame_dirty = 1;
        return 1;
    }
    if (cmd == 16) { /* 壳菜单长按后门：强制进 CG鉴赏+全解锁
                        （CGMODE1，含 KAISOU 回想 H），不受通关
                        G2566/谓词挡；临时解锁不写存档，回标题恢复。
                        SYSG400 是道具 ITEM，不是鉴赏。 */
        if (eng->done)
            return 0;
        eng->effect_type = -1;
        return cg_jump(eng, "CGMODE1", 1);
    }
    if (cmd == 18) { /* 回跳：H 回想场景回列表；backlog 中回跳
                        最新条；其余同上一选择肢 */
        if (eng->cg_replay)
            return cg_jump(eng, "KAISOU", eng->cg_cheat_active);
        if (eng->backlog_active) {
            int bi = backlog_shown(eng, 2);
            return bi >= 0 && backlog_rollback(eng, bi);
        }
        cmd = 12;
    }
    if (cmd == 10 && eng->sysg400_active)
        return 0; /* 原版 F7 谓词 FUN_0040ff40 排除鉴赏态，不 toggle */
    if ((cmd >= 1 && cmd <= 4) || cmd == 11) {
        int kind = cmd == 4 ? 1 : cmd == 11 ? 2 : 0;
        int ok;
        /* 系统画面/确认框内可切换；其余阻塞态同 command_blocked */
        if (eng->done || eng->effect_type >= 0 || eng->waiting_choice ||
            eng->waiting_book || eng->sysg400_active || eng->backlog_active)
            return 0;
        if (!eng->waiting_title && !eng->confirm_kind &&
            command_blocked(eng))
            return 0; /* logo 中等 */
        if (cmd == 1 && ((eng->waiting_title == 1 && eng->title_save_mode) ||
                         !eng->btn_enabled))
            return 0; /* FUN_0040fea0 */
        if (cmd == 2 && eng->waiting_title == 1 && !eng->title_save_mode)
            return 0; /* FUN_0040fec0 */
        if (cmd == 3 && eng->waiting_title == 2)
            return 0; /* FUN_0040e1b0 */
        if (kind) {
            ok = open_confirm(eng, kind);
            if (ok > 0)
                return 1;
            if (ok == 0)
                return 0; /* 已在该确认框 */
            /* 缺 SYSG500 降级立即执行（原版载图失败不进入） */
            eng->confirm_kind = kind;
            confirm_tap(eng, 346, 303); /* 是按钮中心 */
            return 1;
        }
        ok = cmd == 1 ? open_title_a(eng, 1)
             : cmd == 2 ? open_title_a(eng, 0)
                        : open_title_b(eng);
        if (ok) {
            eng->confirm_kind = 0;
            eng->confirm_hover = -1;
            eng->frame_dirty = 1;
        }
        return ok;
    }
    if (cmd >= 12 && cmd <= 14) {
        /* 原版加速键分发 FUN_0040fc40 case4/5/6 谓词：
           flags==0（含 Ctrl/skip）、auto 关、非 backlog/隐藏/
           系统画面/选择/书本/鉴赏/确认/转场；快存与上一选择
           另需 BTN_EN，快读需快存存在。 */
        if (eng->done || eng->effect_type >= 0 ||
            eng->waiting_choice || eng->waiting_book ||
            eng->waiting_title || eng->confirm_kind ||
            eng->sysg400_active || eng->backlog_active ||
            eng->window_hidden || eng->anim_active ||
            eng->movie_active || eng->auto_mode || eng->skip_mode ||
            eng->ctrl_skip)
            return 0;
        eng->frame_dirty = 1;
        if (cmd == 12) {
            if (!eng->btn_enabled || !eng->prev_choice.vm_buf)
                return 0;
            play_ui_se(eng, "SSE003");
            return snap_restore(eng, &eng->prev_choice);
        }
        if (cmd == 13) {
            if (!eng->btn_enabled || !quick_save(eng))
                return 0;
            eng->win_btn_cooldown_until = eng->elapsed_ms + 400;
            eng->win_btn_state[6] = 2;
            play_ui_se(eng, "SSE003");
            return 1;
        }
        if (!quick_save_exists(eng) || !quick_load(eng))
            return 0;
        eng->win_btn_cooldown_until = eng->elapsed_ms + 400;
        eng->win_btn_state[5] = 2;
        play_ui_se(eng, "SSE003");
        return 1;
    }
    if (cmd == 8)
        return ogs2_engine_toggle_auto(eng);
    if (cmd == 9)
        return ogs2_engine_toggle_skip(eng);
    if (cmd == 5) {
        /* 回想：窗口可见+非转场/动画/MOVIE/隐藏/菜单/BOOK/系统
           画面（FUN_0040d180）；选择中可开（窗口按钮3 同路，
           退出恢复选择），滚轮上进 backlog 仍挡选择。 */
        if (eng->done || eng->effect_type >= 0 || eng->waiting_book ||
            eng->waiting_title || eng->confirm_kind ||
            eng->sysg400_active || eng->backlog_active ||
            eng->waiting_menu || eng->window_hidden ||
            eng->anim_active || eng->movie_active ||
            !eng->window_visible)
            return 0;
        eng->frame_dirty = 1;
        return backlog_open(eng);
    }
    if (cmd == 6) {
        /* 隐藏谓词 FUN_00410600：窗口可见+非转场/backlog/鉴赏；
           恢复显示不受此限。菜单中仍挡（cancel 选 chip0）。 */
        if (eng->done || eng->waiting_menu || eng->waiting_title ||
            eng->confirm_kind || eng->waiting_book)
            return 0;
        if (!eng->window_hidden &&
            (eng->effect_type >= 0 || eng->backlog_active ||
             eng->sysg400_active || !eng->window_visible))
            return 0;
        eng->window_hidden = !eng->window_hidden;
        window_fade_start(eng, eng->window_hidden ? -1 : 1, 0);
        eng->win_btn_hover = 0;
        eng->frame_dirty = 1;
        return 1;
    }
    if (cmd == 10) {
        /* 鉴赏（F7/窗口按钮4）：BOOK 中谓词 FUN_0040ff40 允许
           （BTN_EN+非 backlog/隐藏/转场），退出恢复 BOOK；
           其余走窗口按钮4谓词（含选择中）。 */
        if (eng->waiting_book) {
            if (eng->done || !eng->btn_enabled ||
                eng->effect_type >= 0 || eng->backlog_active ||
                eng->window_hidden || eng->confirm_kind)
                return 0;
            eng->frame_dirty = 1;
            return sysg400_open_ex(eng, 0);
        }
        if (eng->waiting_menu &&
            strcmp(ogs2_vm_script_name(eng->vm), "TITLE") == 0) {
            /* 主菜单 CG鉴赏=原版 OMAKE：通关 G2566 后才有；
               未通关短按不进（长按 cmd16 强制全解锁） */
            int32_t cleared = 0;
            ogs2_vm_get_var(eng->vm, 8, 2566, &cleared);
            if (!cleared || eng->done || eng->effect_type >= 0 ||
                eng->backlog_active || eng->confirm_kind)
                return 0;
            return cg_jump(eng, "CGMODE1", 0);
        }
        if (eng->waiting_menu) { /* CG/KAISOU 菜单中：道具 ITEM 保留 chip */
            if (eng->done || eng->effect_type >= 0 ||
                eng->backlog_active || eng->confirm_kind)
                return 0;
            eng->frame_dirty = 1;
            return sysg400_open_ex(eng, 2);
        }
        if (command_blocked(eng) && !eng->waiting_choice)
            return 0;
        if (!win_btn_enabled(eng, 4))
            return 0;
        eng->frame_dirty = 1;
        return sysg400_open_ex(eng, 0);
    }
    return 0;
}
int ogs2_engine_backlog_entry(const ogs2_engine *eng, int index,
                              const uint8_t **ptr, size_t *len)
{
    int bi;
    if (!eng || !eng->backlog_active) return 0;
    bi = backlog_shown(eng, index);
    if (bi < 0) return 0;
    if (ptr) *ptr = (const uint8_t *)eng->backlog[bi].text;
    if (len) *len = strlen(eng->backlog[bi].text);
    return 1;
}
int ogs2_engine_backlog_count(const ogs2_engine *eng)
{
    return eng ? eng->backlog_count : 0;
}
void ogs2_engine_backlog_rect(const ogs2_engine *eng, int index,
                              int *x, int *y, int *w, int *h)
{
    if (x) *x = eng && eng->backlog_ev ? TEXT_X_EV : TEXT_X;
    if (y) *y = 64 + index * 104;
    if (w) *w = 528;
    if (h) *h = 104;
}
int ogs2_engine_backlog_hover(const ogs2_engine *eng)
{
    if (!eng || !eng->backlog_active || eng->backlog_hover > 2)
        return -1;
    return eng->backlog_hover;
}

/* 画一段文本（原版：18pt=24px、步进全角24/半角12、行高26、
每行21全角、每页4行、阴影(+2,+2)）。shown 只计显示字符。 */
static int draw_text_run_alpha_ex(ogs2_engine *eng, const uint8_t *text,
size_t len, size_t start, size_t shown, int x0, int y0, uint16_t color,
int alpha, int no_shadow, int no_line_cap, int single_line)
{
size_t pos = 0, count = 0;
int cx = 0, cy = 0, units = 0; /* 行寬單位半角1/全角2 */
while (pos < len && count < shown) {
size_t adv = 1;
uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
text + pos, len - pos, &adv);
pos += adv? adv: 1;
if (pos < len && ogs2_text_is_control(key, text[pos])) {
pos++; /* #F/#B/#N/#D/#S/#M/#W 不显示、不占逐字进度 */
continue;
}
count++;
if (count <= start)
continue; /* 分页：本页之前的字符不清屏不画 */
if (key == '\n') {
if (single_line) break; /* MENU 说明文原版单行直画 */
cx = 0;
units = 0;
cy++;
continue;
}
if (key == '\r')
continue;
{
int half = key < 0x80; /* 单字节半角步进 12，双字节 24（原版固定步进） */
int step = half ? 12 : 24;
/* 原版 FUN_004139c0 字節容量：行單位>=41 才考慮換行，
   <43 且次字半角/禁則不換（半角一行 43、全角 21+禁則掛尾） */
if (units >= 41 &&
    !(units < 43 &&
      (half || ogs2_text_is_kinsoku(eng->settings.encoding, key)))) {
if (single_line) break;
cx = 0;
units = 0;
cy++;
}
if (cy >= 4 && !no_line_cap)
break; /* 每页 4 行（含名字行）；backlog 原版无上限 */
if (!no_shadow && eng->settings.text_shadow && alpha >= 255)
ogs2_text_draw_glyph(&eng->fb, eng->atlas, key,
x0 + cx + 2, y0 + cy * 26 + 2,
step, 24, ogs2_rgb565(32, 32, 32));
ogs2_text_draw_glyph_alpha(&eng->fb, eng->atlas, key,
x0 + cx, y0 + cy * 26, step, 24, color, alpha);
cx += step;
units += half ? 1 : 2;
}
}
return cy + 1;
}

static int draw_text_run_alpha(ogs2_engine *eng, const uint8_t *text,
size_t len, size_t start, size_t shown, int x0, int y0, uint16_t color,
int alpha)
{
    return draw_text_run_alpha_ex(eng, text, len, start, shown, x0, y0,
                                  color, alpha, 0, 0, 0);
}
static int draw_text_run(ogs2_engine *eng, const uint8_t *text, size_t len,
size_t start, size_t shown, int x0, int y0, uint16_t color)
{
    return draw_text_run_alpha(eng, text, len, start, shown, x0, y0,
                               color, 255);
}

/* 选择肢文字：原版先画进条目表面（FUN_004151b0，居中公式
   x=(W-24*字节长/2)/2，字号 24），入场/退出时表面与底图同
   factor 缩放（FUN_004120f0 case2/3）。此处逐字形同 factor
   缩放近似（最近邻，标注近似）。 */
static void draw_choice_text(ogs2_engine *eng, const uint8_t *text,
                             size_t len, int rx, int ry, int rw, int rh,
                             int factor, uint16_t color, int alpha)
{
    int dw = rw * factor / 256, dh = rh * factor / 256;
    /* 原版居中用处理后文本长（控制码已剥除，FUN_004151b0） */
    size_t vlen = 0, vp = 0;
    int tx;
    while (vp < len) {
        size_t adv = 1;
        uint32_t k = ogs2_text_decode_next(eng->settings.encoding,
                                           text + vp, len - vp, &adv);
        vp += adv ? adv : 1;
        if (vp < len && ogs2_text_is_control(k, text[vp])) { vp++; continue; }
        if (k == '\n' || k == '\r') continue;
        vlen += adv ? adv : 1;
    }
    tx = (rw - 24 * (int)vlen / 2) / 2; /* 原版居中公式 */
    int ty = (rh - 24) / 2;
    int cx = rx + (rw - dw) / 2 + tx * factor / 256;
    int cy = ry + (rh - dh) / 2 + ty * factor / 256;
    int cell_h = 24 * factor / 256;
    size_t pos = 0;
    if (cell_h < 1)
        cell_h = 1;
    while (pos < len) {
        size_t adv = 1;
        uint32_t key = ogs2_text_decode_next(eng->settings.encoding,
                                             text + pos, len - pos, &adv);
        pos += adv ? adv : 1;
        if (pos < len && ogs2_text_is_control(key, text[pos])) {
            pos++;
            continue;
        }
        if (key == '\n' || key == '\r')
            continue; /* 原版 FUN_00415280 跳过不推进 */
        {
            int step = (key < 0x80 ? 12 : 24) * factor / 256;
            int sh = 2 * factor / 256;
            if (step < 1)
                step = 1;
            /* 原版 FUN_004153e0 阴影开关9: (+2,+2) 0xff202020 先画 */
            if (eng->settings.text_shadow && alpha >= 255)
                ogs2_text_draw_glyph(&eng->fb, eng->atlas, key,
                                     cx + sh, cy + sh, step, cell_h,
                                     ogs2_rgb565(32, 32, 32));
            ogs2_text_draw_glyph_alpha(&eng->fb, eng->atlas, key, cx, cy,
                                       step, cell_h, color, alpha);
            cx += step;
        }
    }
}

/* TITLE_A 数字：SYSG102 数字图集，槽号字形13x20原点(0,30)，
   日期字形10x16原点(0,0)，均 2 位补零（槽号不补）。 */
static void draw_title_number(ogs2_engine *eng, int x, int y, int value,
                              int digits, int src_y, int gw, int gh,
                              int advance)
{
    int i, div = 1;
    if (!eng->has_title_atlas)
        return;
    if (value < 0)
        value = 0;
    for (i = 1; i < digits; i++)
        div *= 10;
    for (i = 0; i < digits; i++) {
        int d = (value / div) % 10;
        /* 数字色键：字形外透出面板 */
        ogs2_fb_blit_rect_key(&eng->fb, &eng->title_atlas,
                              x + i * advance, y, d * gw, src_y, gw, gh);
        div /= 10;
    }
}

static void draw_title_a(ogs2_engine *eng)
{
    static const int chapter_xy[28][2] = {
        {0,0},{0,26},{0,52},{0,78},{0,104},{0,130},{0,156},
        {116,0},{116,26},{116,52},{116,78},{116,104},
        {0,182},{0,208},{0,234},{0,260},{0,286},{0,312},{0,338},
        {116,130},{116,156},{116,182},{116,208},{116,234},
        {116,260},{116,286},{116,312},{116,338}
    };
    int i;
    if (!eng->has_title_atlas)
        return;
    /* 面板不透明 */
    ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 108, 145,
                      0, 70, 600, 350, 0);
    for (i = 0; i < 20; i++) {
        int slot = eng->title_page * 20 + i;
        int col = i / 10, row = i % 10;
        ogs2_save_info info;
        memset(&info, 0, sizeof(info));
        info.chapter = -1;
        /* 槽号十位恒画：01-09 补零，100 三位 */
        draw_title_number(eng, col ? 412 : 99, 159 + 34 * row,
                          slot + 1, slot + 1 >= 100 ? 3 : 2,
                          30, 13, 20, 13);
        if (!eng->save_info_cb ||
            !eng->save_info_cb(eng->save_user, slot, &info) || !info.exists)
            continue;
        if (eng->has_title_strip) /* 章节钳 0..27 原版必画 */
            /* 章节条 SYSG103 色键（FUN_00418c40 mode 0x10000000），
               旧实现不透明，条外背景色整块盖面板 */
            ogs2_fb_blit_rect_key(&eng->fb, &eng->title_strip,
                                  col ? 456 : 143, 158 + 34 * row,
                                  chapter_xy[info.chapter < 0 ? 0 : info.chapter > 27 ? 27 : info.chapter][0],
                                  chapter_xy[info.chapter < 0 ? 0 : info.chapter > 27 ? 27 : info.chapter][1], 116, 26);
        {
            int bx = col ? 580 : 264, by = 160 + 34 * row;
            int fields[5];
            static const int offs[5] = {0, 25, 50, 74, 99};
            int f;
            fields[0] = info.year % 100;
            fields[1] = info.month;
            fields[2] = info.day;
            fields[3] = info.hour;
            fields[4] = info.minute;
            if (info.year <= 0)
                continue; /* 无元数据旧档不画日期（不用 mtime） */
            for (f = 0; f < 5; f++)
                draw_title_number(eng, bx + offs[f], by, fields[f], 2,
                                  0, 10, 16, 9); /* 日期位推进 9px */
            ogs2_fb_blit_rect_key(&eng->fb, &eng->title_atlas, bx + 19, by,
                                  100, 0, 9, 17);
            ogs2_fb_blit_rect_key(&eng->fb, &eng->title_atlas, bx + 44, by,
                                  100, 0, 9, 17);
            ogs2_fb_blit_rect_key(&eng->fb, &eng->title_atlas, bx + 92, by,
                                  109, 0, 9, 17);
        }
    }
    for (i = 0; i < 5; i++) { /* 页签：选中源X 300+30i，普通150+30i，
                                 悬停 chip 源(180+30i,54) */
        int sx, sy;
        if (i == eng->title_page || i == eng->title_hover) {
            sx = 300 + 30 * i; sy = 0; /* 页签悬停源 (300+30i,0) */
        } else { sx = 150 + 30 * i; sy = 0; }
        /* 页签不透明 */
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas,
                          title_tab_xy[i][0], title_tab_xy[i][1],
                          sx, sy, 30, 54, 0);
    }
    /* 返回按钮：普通源528，悬停源460 */
    ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 626, 504,
                      eng->title_hover == 100 ? 460 : 528, 0, 68, 22, 0);
    if (eng->title_confirm_slot >= 0) { /* 确认框：压暗+面板+两按钮 */
        int xx, yy;
        for (yy = 0; yy < OGS2_LOGICAL_H; yy++)
            for (xx = 0; xx < OGS2_LOGICAL_W; xx++) {
                uint16_t px = eng->fb.px[yy * OGS2_LOGICAL_W + xx];
                int r = ((px >> 11) & 31) * 160 / 256;
                int g = ((px >> 5) & 63) * 160 / 256;
                int b = (px & 31) * 160 / 256;
                eng->fb.px[yy * OGS2_LOGICAL_W + xx] =
                    (uint16_t)((r << 11) | (g << 5) | b);
            }
        /* 确认面板/文字条/按钮同 SYSG500：逐像素 alpha 混合 */
        blit_rect_alpha_or_key(&eng->fb, &eng->title_atlas, 216, 160,
                               600, 0, 368, 196);
        /* 确认文字条：存档源y219，读档源y222 */
        blit_rect_alpha_or_key(&eng->fb, &eng->title_atlas, 316, 214,
                               600, eng->title_save_mode ? 196 : 222,
                               185, 23);
        blit_rect_alpha_or_key(&eng->fb, &eng->title_atlas, 316, 290,
                               600, eng->title_hover == 101 ? 330 : 306,
                               60, 27);
        blit_rect_alpha_or_key(&eng->fb, &eng->title_atlas, 418, 290,
                               672, eng->title_hover == 102 ? 330 : 306,
                               70, 27);
    }
}

static void draw_title_b(ogs2_engine *eng)
{
    static const int rows[4] = {119, 161, 187, 212};
    static const int switch_y[5] = {386, 416, 446, 478, 510};
    static const int switch_src_y[5] = {288, 308, 328, 348, 368};
    /* 显示暂存值（滑杆除外，实时） */
    ogs2_settings *s = eng->title_staged_valid ? &eng->title_staged
                                               : &eng->settings;
    int i;
    /* TITLE_B 开关/单选/返回不透明（SYSG301 alpha 仅 648px 全满，
       文字字形 alpha=0，逐像素 alpha 会擦掉文字）；唯滑块 knob
       带 alpha 圆盘（真图实测：角 alpha=0/中心 255，源像素黑），
       不透明贴会留黑方块（2027-01-01 真图截图确证）。 */
    if (!eng->has_title_atlas)
        return;
    for (i = 0; i < 4; i++) { /* 滑块 20x20，knobX=344+242*v/256 */
        int v = eng->slider_value[i];
        if (v < 0)
            v = 0;
        if (v > 256)
            v = 256;
        blit_rect_alpha_or_key(&eng->fb, &eng->title_atlas,
                               344 + 242 * v / 256, rows[i],
                               272, 0, 20, 20);
    }
    /* 音频开关：源y=24*i，启用源X0 / 禁用148，悬停74 */
    {
        int enabled[3];
        enabled[0] = s->bgm_enabled;
        enabled[1] = s->voice_enabled;
        enabled[2] = s->se_enabled;
        for (i = 0; i < 3; i++) {
            int y = 156 + 26 * i;
            int sx = eng->title_hover == 10 + i ? 74
                     : enabled[i] ? 0 : 148;
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 642, y,
                              sx, 24 * i, 74, 24, 0);
        }
    }
    /* 全屏/窗口：选中侧画选中图，未选侧普通/悬停 */
    if (s->fullscreen) {
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 358, 248,
                          0, 120, 104, 24, 0);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 484, 248,
                          104, eng->title_hover == 21 ? 96 : 72, 104, 24, 0);
    } else {
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 484, 248,
                          104, 120, 104, 24, 0);
        ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 358, 248,
                          0, eng->title_hover == 20 ? 96 : 72, 104, 24, 0);
    }
    /* 单选组A(y292)=自动等待，组B(y321)=文字速度（语义对调） */
    {
        static const int gx[4] = {368, 450, 534, 620};
        static const int gw[4] = {64, 64, 64, 94};
        static const int gsx[4] = {0, 64, 128, 192};
        for (i = 0; i < 3; i++) {
            int val = 3 - i;
            int sy = val == s->auto_speed_level ? 192
                     : eng->title_hover == 30 + i ? 168 : 144;
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, gx[i], 292,
                              gsx[i], sy, gw[i], 24, 0);
        }
        for (i = 0; i < 4; i++) {
            int val = 3 - i;
            int sy = val == s->text_speed_level ? 264
                     : eng->title_hover == 40 + i ? 240 : 216;
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, gx[i], 321,
                              gsx[i], sy, gw[i], 24, 0);
        }
    }
    for (i = 0; i < 5; i++) { /* 五开关：索引0 与 1-4 极性相反
        索引0(字节16): 值1 左选中250/右普通0悬停50；值0 右选中100/左普通150悬停200
        索引1-4:       值1 左选中100/右普通150悬停200；值0 右选中250/左普通0悬停50 */
        int y = switch_y[i], sy = switch_src_y[i];
        int sel_left, sel_right, norm_left, hov_left, norm_right, hov_right;
        if (0) {
        } else {
            sel_left = 100; norm_right = 150; hov_right = 200;
            sel_right = 250; norm_left = 0;   hov_left = 50;
        }
        if (s->switches[i] ^ (i == 0)) { /* 索引0字节16极性相反 */
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 392, y,
                              sel_left, sy, 50, 20, 0);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 515, y,
                              eng->title_hover == 55 + i ? hov_right
                                                         : norm_right,
                              sy, 50, 20, 0);
        } else {
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 515, y,
                              sel_right, sy, 50, 20, 0);
            ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 392, y,
                              eng->title_hover == 50 + i ? hov_left
                                                         : norm_left,
                              sy, 50, 20, 0);
        }
    }
    ogs2_fb_blit_rect(&eng->fb, &eng->title_atlas, 648, 544,
                      192, eng->title_hover == 60 ? 168 : 144, 68, 24, 0);
}

/* 转场矩形裁剪：w/h<=0 为全帧。矩形外像素在变换前存 scratch，
   变换后恢复（原版 update/bypass 只写 dst 矩形 this+0x58）。 */
static int effect_rect_partial(const ogs2_engine *eng,
                               int *x0, int *y0, int *x1, int *y1)
{
    if (eng->effect_rect_w <= 0 || eng->effect_rect_h <= 0)
        return 0;
    *x0 = eng->effect_rect_x < 0 ? 0 : eng->effect_rect_x;
    *y0 = eng->effect_rect_y < 0 ? 0 : eng->effect_rect_y;
    if (*x0 > OGS2_LOGICAL_W) *x0 = OGS2_LOGICAL_W;
    if (*y0 > OGS2_LOGICAL_H) *y0 = OGS2_LOGICAL_H;
    /* 冷门矩形坐标极端（BG_FADE x=INT_MAX）：int64 求交钳制 */
    { int64_t ex = (int64_t)eng->effect_rect_x + eng->effect_rect_w;
      int64_t ey = (int64_t)eng->effect_rect_y + eng->effect_rect_h;
      *x1 = ex > OGS2_LOGICAL_W ? OGS2_LOGICAL_W
            : ex < 0 ? 0 : (int)ex;
      *y1 = ey > OGS2_LOGICAL_H ? OGS2_LOGICAL_H
            : ey < 0 ? 0 : (int)ey; }
    if (*x1 < *x0) *x1 = *x0;
    if (*y1 < *y0) *y1 = *y0;
    return 1; /* 完全出屏也是矩形转场：全帧恢复 */
}

/* 矩形外恢复源是转场前旧场景 prev_fb，不是重新合成的新 fb：
   原版 dst 矩形外显示面从未被贴（如 84 压暗后第二段开始，
   矩形外压暗不得消失）。 */
static void effect_rect_save_outside(ogs2_engine *eng)
{
    int x0, y0, x1, y1;
    if (effect_rect_partial(eng, &x0, &y0, &x1, &y1))
        memcpy(eng->scratch_fb.px, eng->prev_fb.px,
               (size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
}

static void effect_rect_restore_outside(ogs2_engine *eng)
{
    int x0, y0, x1, y1, y;
    if (!effect_rect_partial(eng, &x0, &y0, &x1, &y1))
        return;
    memcpy(eng->fb.px, eng->scratch_fb.px,
           (size_t)y0 * OGS2_LOGICAL_W * sizeof(uint16_t));
    for (y = y0; y < y1; y++) {
        memcpy(eng->fb.px + y * OGS2_LOGICAL_W,
               eng->scratch_fb.px + y * OGS2_LOGICAL_W,
               (size_t)x0 * sizeof(uint16_t));
        memcpy(eng->fb.px + y * OGS2_LOGICAL_W + x1,
               eng->scratch_fb.px + y * OGS2_LOGICAL_W + x1,
               (size_t)(OGS2_LOGICAL_W - x1) * sizeof(uint16_t));
    }
    memcpy(eng->fb.px + y1 * OGS2_LOGICAL_W,
           eng->scratch_fb.px + y1 * OGS2_LOGICAL_W,
           (size_t)(OGS2_LOGICAL_H - y1) * OGS2_LOGICAL_W *
               sizeof(uint16_t));
}

/* 窗口按钮烘入框图面（FUN_00411ea0）：状态变化时色键贴入
   SYSG001 面（alpha 平面不动），随框图 alpha/压暗一起呈现；
   同状态不重贴。无框图时调用方直贴。 */
static void win_btn_bake(ogs2_engine *eng)
{
    int bi;
    if (eng->cursor_state == 0) {
        ogs2_pak_entry entry;
        eng->cursor_state = 2;
        if (find_entry(eng, OGS2_PAK_GRP, "SYSG013", &entry) == OGS2_OK &&
            ogs2_grp_decode(entry.data, entry.size, &eng->cursor_img) == OGS2_OK)
            eng->cursor_state = 1;
    }
    if (eng->cursor_state != 1 || eng->win_state != 1)
        return;
    for (bi = 1; bi <= 6; bi++) {
        int state = eng->win_btn_state[bi], xx, yy;
        if (bi == 1) state = eng->auto_mode ? 2 : (bi == eng->win_btn_hover ? 1 : 0);
        else if (bi == 2) state = eng->skip_mode ? 2 : (bi == eng->win_btn_hover ? 1 : 0);
        else if (bi == eng->win_btn_hover && state == 0) state = 1;
        if (eng->win_btn_baked[bi] == state)
            continue;
        eng->win_btn_baked[bi] = state;
        for (yy = 0; yy < win_btn_dst[bi][3]; yy++)
            for (xx = 0; xx < win_btn_dst[bi][2]; xx++) {
                int sx = win_btn_srcx[bi] + xx;
                int sy = 25 + 17 * state + yy;
                int dx = win_btn_dst[bi][0] + xx;
                int dy = win_btn_dst[bi][1] + yy;
                uint16_t px;
                if (sx < 0 || sy < 0 || sx >= eng->cursor_img.width ||
                    sy >= eng->cursor_img.height ||
                    dx < 0 || dy < 0 || dx >= eng->win_img.width ||
                    dy >= eng->win_img.height)
                    continue;
                px = eng->cursor_img.px[sy * eng->cursor_img.width + sx];
                if (px != eng->cursor_img.colorkey)
                    eng->win_img.px[dy * eng->win_img.width + dx] = px;
            }
    }
}

uint32_t ogs2_engine_frame_gen(const ogs2_engine *eng)
{
    return eng ? eng->frame_gen : 0;
}

const ogs2_fb *ogs2_engine_frame(ogs2_engine *eng)
{
int i;
if (!eng->frame_dirty && eng->frame_gen > 0)
    return &eng->fb; /* 静止画面：不重合成、不解码、不分配 */
eng->frame_dirty = 0;
eng->frame_gen++;
ogs2_fb_clear(&eng->fb, 0);
/* SYSG400 鉴赏门控下层：激活时只画鉴赏层（+确认框/转场混合），
   BG/sprite/chip/BOOK/TITLE/窗口/脸图/文本/选择肢一律不合成，
   不靠底图不透明遮盖（底图 alpha 区/缺图时下层不得透出）。 */
int lower = !eng->sysg400_active;
int win_alpha = eng->window_fade_dir ? eng->window_fade_alpha : 256;
if (win_alpha > 255) win_alpha = 255;
if (win_alpha < 0) win_alpha = 0;
if (lower && eng->anim_active && eng->anim_snap &&
!eng->waiting_title && !eng->waiting_book && !eng->book_retained &&
!eng->confirm_kind) {
/* ANIM type1/4/5 显示面工作缓冲: 直接呈现 prev_fb (逐帧累积
   结果), 不重合成 BG/sprite/窗口 (窗口等已在快照内)。 */
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
return &eng->fb;
}
/* [effect] bypass 88/89/>=100 保留旧显示面 (hold6): 下层直接用
   快照 prev_fb, 不合成新 BG/overlay/menu (原版显示面未被贴过);
   窗口/脸图/文本/选择肢仍在其上合成。BG/新 EFFECT/ANIM 清除。 */
int preserve = lower && eng->effect_type < 0 && eng->effect_hold == 6 &&
!eng->waiting_title && !eng->waiting_book && !eng->book_retained;
if (preserve)
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
if (lower && !preserve && eng->bg_black)
ogs2_fb_fill_rect(&eng->fb, eng->bg_dst_x, eng->bg_dst_y,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, 0);
if (lower && !preserve && (eng->waiting_title || eng->waiting_book || eng->book_retained) && eng->has_title_bg)
ogs2_fb_blit(&eng->fb, &eng->title_bg, 0, 0); /* 系统背景不透明 */
else if (lower && !preserve && eng->has_bg && eng->anim_active &&
eng->anim_type == 10) {
/* ANIM10: 黑底 + BG 面径向波纹 alpha=t 振幅(256-t)/16 频率6,
   相位逐帧-2 (p2=0 t0->256 相位256-t, p2!=0 t256->0 相位t) */
int t = eng->anim_t;
ogs2_fb_clear(&eng->scratch_fb, 0);
ogs2_fb_blit_rect_global_alpha(&eng->scratch_fb, &eng->bg,
eng->bg_dst_x, eng->bg_dst_y, eng->bg_src_x, eng->bg_src_y,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, 255);
ogs2_fb_radial_blend(&eng->fb, NULL, &eng->scratch_fb,
clamp255(t), (256 - t) / 16, eng->anim_p2 == 0 ? 256 - t : t, 6);
}
else if (lower && !preserve && eng->has_bg)
/* BG 不透明；ANIM 全局淡变只乘全局 alpha，不乘像素 alpha */
ogs2_fb_blit_rect_global_alpha(&eng->fb, &eng->bg, eng->bg_dst_x, eng->bg_dst_y,
eng->bg_src_x, eng->bg_src_y,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, eng->bg_alpha);
for (i = 0; i < 8; i++) {
sprite *s = &eng->sprites[i];
if (lower && !preserve && (eng->anim_black_mask & (1 << i)) && s->has)
ogs2_fb_fill_rect(&eng->fb, s->dst_x, s->dst_y,
s->img.width, s->img.height, 0);
}
/* hold6 保留旧显示面时 sprite 循环一律不画：快照已含当时
   半透明/加色 sprite 的合成结果，再画即重复叠加 */
for (i = 0; i < 8; i++) {
sprite *s = &eng->sprites[i];
if (lower && !preserve && eng->effect_hold != 7 && s->has && (s->visible || (i == 0 && (eng->flicker_mode & 1) && !(eng->flicker_mode & 2))) && !eng->waiting_title && !eng->waiting_book && !eng->book_retained) {
const ogs2_image *simg = s->has_disp ? &s->disp : &s->img;
int sdx = s->has_disp ? s->disp_dst_x : s->dst_x;
int sdy = s->has_disp ? s->disp_dst_y : s->dst_y;
int ssx = s->has_disp ? s->disp_src_x : s->src_x;
int ssy = s->has_disp ? s->disp_src_y : s->src_y;
if (i == 0 && (eng->flicker_mode & 1) && !(eng->flicker_mode & 2)) {
/* 后台闪烁（FUN_00402fd0 p2&1）：先 mode0 不透明重贴 slot0
   surface（OP 蛋本体 OP_01），再 slot7 加色光晕；只画 slot7
   低 alpha 会只剩暗圈（B站原版 OP 对照 BV1kR2hzfE7p）。 */
ogs2_fb_blit_rect_global_alpha(&eng->fb, simg, s->dst_x, s->dst_y,
0, 0, s->img.width, s->img.height, 255);
}
else if (i == 7 && eng->flicker_mode != 0) {
/* ANIM type1 闪烁：slot7 仅全局加算（原版 mode2，忽略像素
   alpha），dst=slot0 dst 矩形、src=(0,0,slot0面宽,面高)
   （FUN_00402fd0 local_38/param+0x1a8）；SPRITE(0) 更新
   slot0 矩形后以 slot0 为准，非 BG 可见层 bg_*。 */
sprite *s0 = &eng->sprites[0];
if (s0->has)
ogs2_fb_blit_rect_global_add(&eng->fb, simg,
s0->dst_x, s0->dst_y, 0, 0,
s0->img.width, s0->img.height, s->alpha);
else
ogs2_fb_blit_rect_global_add(&eng->fb, simg,
eng->bg_dst_x, eng->bg_dst_y, 0, 0,
OGS2_LOGICAL_W, OGS2_LOGICAL_H, s->alpha);
}
else if (s->blur > 0 && s->global_only)
ogs2_fb_blit_rect_blur_global_alpha(&eng->fb, simg, sdx,
sdy, ssx, ssy,
simg->width, simg->height, s->alpha, s->blur);
else if (s->blur > 0)
ogs2_fb_blit_rect_blur_alpha(&eng->fb, simg, sdx, sdy,
ssx, ssy,
simg->width, simg->height, s->alpha, s->blur);
else if (s->global_only)
ogs2_fb_blit_rect_global_alpha(&eng->fb, simg, sdx, sdy,
ssx, ssy,
simg->width, simg->height, s->alpha);
else
ogs2_fb_blit_rect_alpha(&eng->fb, simg, sdx, sdy,
ssx, ssy,
simg->width, simg->height, s->alpha);
}
}
if (lower && !preserve && eng->effect_hold != 7 && eng->has_overlay && !eng->waiting_title && !eng->waiting_book && !eng->book_retained)
ogs2_fb_blit_alpha(&eng->fb, &eng->overlay,
eng->overlay_x, eng->overlay_y, eng->overlay_alpha);
if (lower && eng->has_menu_atlas && eng->menu_visible && !eng->waiting_title && !eng->waiting_book && !eng->book_retained && !eng->backlog_active) {
for (i = 0; i < eng->chip_count; i++) {
chip *c = &eng->chips[i];
int state;
if (!c->drawn || c->dead)
continue; /* 抑制位只画 hover 过的；死 chip 不画 */
state = (i == eng->hover_chip && c->states > 1)? 1: 0;
/* chip 三态：矩形不透明 / alpha 逐像素 / 色键（见 helper） */
blit_rect_menu_mode(&eng->fb, &eng->menu_atlas, c->x, c->y,
c->src_x[state], c->src_y[state], c->w, c->h,
eng->menu_flags);
}
}
if (lower && eng->menu_visible && !eng->waiting_title && !eng->waiting_book &&
!eng->book_retained && !eng->backlog_active && (eng->menu_flags & 0x1000)) {
/* 说明文：hover chip 说明优先，无则 opcode179 默认说明文 */
const uint8_t *desc = NULL;
size_t desc_len = 0;
int mode = (eng->menu_flags >> 1) & 1;
if (eng->hover_chip >= 0 && eng->chips[eng->hover_chip].desc) {
desc = eng->chips[eng->hover_chip].desc;
desc_len = eng->chips[eng->hover_chip].desc_len;
} else if (eng->menu_default_desc_len && !eng->menu_desc_suppressed) {
desc = (const uint8_t *)eng->menu_default_desc;
desc_len = eng->menu_default_desc_len;
}
if (desc)
draw_text_run_alpha_ex(eng, desc, desc_len, 0, (size_t)-1,
mode ? 60 : 235, mode ? 525 : 500,
ogs2_rgb565(250, 250, 250), 255, 1, 1, 1); /* 单行无阴影 */
}
if (lower && eng->has_menu_atlas && eng->thumb_count > 0 && !eng->waiting_title && !eng->waiting_book && !eng->book_retained) {
for (i = 0; i < eng->thumb_count; i++)
/* THUMB 同 chip 三态（FUN_00416480） */
blit_rect_menu_mode(&eng->fb, &eng->menu_atlas, eng->thumbs[i].x,
eng->thumbs[i].y, eng->thumbs[i].sx, eng->thumbs[i].sy,
eng->thumbs[i].w, eng->thumbs[i].h, eng->menu_flags);
}
if (lower && !preserve && (eng->waiting_book || eng->book_retained) && eng->has_book_atlas) {
/* 原版逐书更新序 0,1,2,5,4,3（FUN_0041e2e0，书3 用
   FUN_0041f200 粒子恢复源为 SYSG610 原图）：每书内恢复矩形
   ->交叉淡化->光晕->粒子，重叠区层序照此交错，说明条最后 */
static const int book_order[6] = {0, 1, 2, 5, 4, 3};
int oi;
for (oi = 0; oi < 6; oi++) {
int bi = book_order[oi];
const int *r;
int a, cx, cy, c, k;
if (bi >= eng->book_chips)
continue;
r = book_rects[bi];
a = eng->book_alpha[bi];
if (a > 255)
a = 255;
blit_rect_alpha_global_or_key(&eng->fb, &eng->book_atlas, r[0], r[1],
book_src[bi][0], book_src[bi][1], r[2], r[3],
eng->book_alpha[bi] >= 256 ? 0 : 256 - eng->book_alpha[bi] > 255 ? 255 : 256 - eng->book_alpha[bi]);
if (a > 0)
blit_rect_alpha_global_or_key(&eng->fb, &eng->book_atlas, r[0], r[1],
book_src[bi][0], book_src[bi][1] - r[3], r[2], r[3], a);
if (eng->has_book_glow == 1) {
cx = r[0] + r[2] / 2; cy = r[1] + r[3] / 2;
c = eng->book_alpha[bi];
if (c > 96 && eng->book_glow_alpha[bi] > 0) {
int steady = c >= 256 && bi == eng->book_hover;
int falling = bi != eng->book_hover;
int size = falling ? 256 : 224;
int src = falling ? 0 : 16;
int gx = cx - size / 2 + (steady ? eng->book_wander[bi][0] : 0);
int gy = cy - (c - 128) / 8 - size / 2 +
(steady ? eng->book_wander[bi][1] : 0);
ogs2_fb_blit_rect_add(&eng->fb, &eng->book_glow, gx, gy,
src, src, size, size, eng->book_glow_alpha[bi]);
}
for (k = 0; k < 16; k++) {
int da = eng->book_part[bi][k].draw_alpha;
if (da > 0 && eng->book_part[bi][k].state >= 0)
ogs2_fb_blit_rect_add(&eng->fb, &eng->book_glow,
eng->book_part[bi][k].x >> 16,
eng->book_part[bi][k].y >> 16,
256, 256, 32, 32, da);
}
}
}
for (i = 0; i < eng->book_chips; i++) {
int a = eng->book_desc_alpha[i];
int q = i / 3, rr = i % 3;
if (a > 255)
a = 255;
if (a > 0)
ogs2_fb_blit_rect_global_add(&eng->fb, &eng->book_atlas, 313, 278,
378 + 256 * q, 315 + 64 * rr, 220, 34, a);
}
}
if (lower && eng->waiting_title == 1)
draw_title_a(eng);
else if (lower && eng->waiting_title == 2)
draw_title_b(eng);
/* 鉴赏层属场景层：入场/退出 effect18 混它，窗口层仍在其上
   （lower=0 时窗口不画）。 */
if (eng->sysg400_active && eng->has_sysg400) {
int si;
ogs2_fb_blit(&eng->fb, &eng->sysg400, 0, 0); /* 鉴赏背景不透明 */
if (eng->has_sysg401 == 1) {
/* 已解锁图块逐像素 alpha 贴（mode 0x20）；悬停/衰减中再加算贴
   （模式 0x122，alpha=脉冲） */
for (si = 0; si < 20; si++) {
const int *c = sysg_chips[si];
if (!eng->sysg_unlocked[si])
continue;
blit_rect_alpha_or_key(&eng->fb, &eng->sysg401, c[0], c[1], /* mode0x20逐像素alpha */
c[4], c[5], c[2], c[3]);
/* 原版解锁块先烘入 SYSG400 底图面，悬停/衰减块每帧再
   mode0x20 重贴一遍后加算：半透明边缘双重 alpha */
if (si < 19 && eng->sysg_pulse[si] > 0)
blit_rect_alpha_or_key(&eng->fb, &eng->sysg401, c[0], c[1],
c[4], c[5], c[2], c[3]);
if (si < 19 && eng->sysg_pulse[si] > 0)
ogs2_fb_blit_rect_add(&eng->fb, &eng->sysg401, c[0], c[1],
c[4], c[5], c[2], c[3],
eng->sysg_pulse[si] > 255 ? 255 : eng->sysg_pulse[si]);
}
/* 说明条 dst(290,560) 226x30，仅全局 alpha +8 淡入（忽略像素
   alpha 平面）；未解锁/无悬停贴默认条 src(406,626) */
{
int da = eng->sysg_desc_alpha > 255 ? 255 : eng->sysg_desc_alpha;
const int *ds = (eng->sysg_hover >= 0 && eng->sysg_hover < 20 &&
eng->sysg_unlocked[eng->sysg_hover]) ?
sysg_desc_src[eng->sysg_hover] : (const int[]){406, 626};
if (da > 0)
ogs2_fb_blit_rect_global_alpha(&eng->fb, &eng->sysg401, 290, 560,
ds[0], ds[1], 226, 30, da);
}
/* 退出 chip dst(686,556,100,34) src(0,580) 悬停(0,614)，不透明 */
ogs2_fb_blit_rect(&eng->fb, &eng->sysg401, 686, 556, 0,
eng->sysg_exit_hover ? 614 : 580, 100, 34, 0);
}
}
/* EFFECT 终态保留（停黑/停白/停压暗）：只压画面层，窗口在其上。
   BG/新 EFFECT 清除（start_effect_opt/BG handler）。 */
if (lower && eng->effect_type < 0 && eng->effect_hold &&
eng->effect_hold != 6 && eng->effect_hold != 7 &&
!eng->waiting_title && !eng->waiting_book && !eng->book_retained) {
int hx0, hy0, hx1, hy1;
int hpartial = effect_rect_partial(eng, &hx0, &hy0, &hx1, &hy1);
if (eng->effect_hold == 1 || eng->effect_hold == 2) {
/* 填黑/填白只限 dst 矩形 (LAB_00421375 FUN_00428540 rect)，
   矩形外保留旧场景 prev_fb */
effect_rect_save_outside(eng);
if (hpartial)
ogs2_fb_fill_rect(&eng->fb, hx0, hy0, hx1 - hx0, hy1 - hy0,
eng->effect_hold == 1 ? 0 : 0xFFFF);
else
ogs2_fb_clear(&eng->fb, eng->effect_hold == 1 ? 0 : 0xFFFF);
effect_rect_restore_outside(eng);
} else if (eng->effect_hold == 5) {
/* 掩膜转场终态：progress=256 保留椭圆暗角（原版对比图裁决）
   （窗口/文字在其上不受影响）。BG/新 EFFECT 清除。 */
effect_rect_save_outside(eng);
ogs2_fb_mask_blend(&eng->fb, &eng->prev_fb, &eng->fb,
eng->has_mask ? &eng->mask : NULL, 256,
eng->effect_opt2 == 0 ? 64 : eng->effect_opt2);
effect_rect_restore_outside(eng);
} else {
effect_rect_save_outside(eng);
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0,
eng->effect_hold == 3 ? 160 : 128); /* 黑 alpha，保留 96/128 */
effect_rect_restore_outside(eng);
}
}
/* [effect] 活动特效与终态保留同层序：只混场景层，窗口/脸图/
   文字在其上。原版 FUN_004041a0 状态 0x7e/0x82/0xf1/0xf2 每帧
   FUN_00421600 特效后，flag=1 时 FUN_00411350 重绘窗口框+脸图+
   文字面到显示面；flag!=1 窗口已隐藏清字。旧移植活动特效在
   窗口后混文字、hold 在窗口前，层序不一致。 */
if (eng->effect_type >= 0) {
int cur = eng->effect_progress;
int ty = eng->effect_type;
int rx = eng->effect_rect_w > 0 ? eng->effect_rect_x : 0;
int ry = eng->effect_rect_h > 0 ? eng->effect_rect_y : 0;
int rw = eng->effect_rect_w > 0 ? eng->effect_rect_w : OGS2_LOGICAL_W;
int rh = eng->effect_rect_h > 0 ? eng->effect_rect_h : OGS2_LOGICAL_H;
if (eng->effect_target_valid && !eng->effect_work_valid)
memcpy(eng->fb.px, eng->target_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
effect_rect_save_outside(eng); /* 矩形外不转 (BG_FADE/EFFECT2 slot3) */
if (effect_is_cumulative(ty) && eng->effect_work_valid) {
/* 累积型 (32/37/42/43/68/69): target_fb 为显示面工作缓冲,
   从已应用 cur 逐 step 补到当前 cur (渲染节拍低于步进时
   中间步不丢); 点按跳终帧只以终帧参数画一次。fb 现为新场景,
   prev_fb 为快照, 分别作各 handler 的 src 面。 */
ogs2_image scene_img, snap_img;
memset(&scene_img, 0, sizeof(scene_img));
scene_img.width = OGS2_LOGICAL_W; scene_img.height = OGS2_LOGICAL_H;
scene_img.px = eng->fb.px;
memset(&snap_img, 0, sizeof(snap_img));
snap_img.width = OGS2_LOGICAL_W; snap_img.height = OGS2_LOGICAL_H;
snap_img.px = eng->prev_fb.px;
if (eng->effect_work_jump) {
eng->effect_work_cur = cur - eng->effect_step;
eng->effect_work_jump = 0;
}
while (eng->effect_work_cur != cur) {
int c = eng->effect_work_cur + eng->effect_step;
if ((eng->effect_step > 0 && c > cur) ||
    (eng->effect_step < 0 && c < cur))
c = cur;
eng->effect_work_cur = c;
if (ty == 32) {
/* handler 421fb0: mode0x10001 模糊场景 alpha=2*(128-c) 半径c */
ogs2_fb_blit_rect_blur_global_alpha(&eng->target_fb, &scene_img,
rx, ry, rx, ry, rw, rh, clamp255(2 * (128 - c)), c);
} else if (ty == 37) {
/* handler 422750: mode0x20001 马赛克场景 alpha=4*(64-c) 块c */
ogs2_fb_blit_rect_mosaic_alpha(&eng->target_fb, &scene_img,
rx, ry, rx, ry, rw, rh, clamp255(4 * (64 - c)), c);
} else if (ty == 42) {
/* handler 422410: mode0x400001 径向场景 alpha=256-c
   振幅c/16 相位256-c 频率8 */
ogs2_fb_radial_blend(&eng->target_fb, NULL, &eng->fb,
clamp255(256 - c), c / 16, 256 - c, 8);
} else if (ty == 43) {
/* handler 422b10: mode1 alpha=32 场景缩放, dst 矩形膨胀
   横 +-c*1600/256 纵 +-c*900/256, 逐帧累积幽灵 */
int ex = c * 1600 / 256, ey = c * 900 / 256;
ogs2_fb_blit_rect_scaled_alpha(&eng->target_fb, &scene_img,
rx - ex, ry - ey, rw + 2 * ex, rh + 2 * ey,
rx, ry, rw, rh, 32);
} else {
/* 68/69 handler 422130: mode2 加算快照 alpha=c/4 缩放膨胀
   横 +-c*1600/256 纵 +-c*1200/256 */
int ex = c * 1600 / 256, ey = c * 1200 / 256;
ogs2_image snap_rect = snap_img;
snap_rect.px = eng->prev_fb.px;
ogs2_fb_blit_scaled_add(&eng->target_fb, &snap_rect,
rx - ex, ry - ey, rw + 2 * ex, rh + 2 * ey,
clamp255(c / 4));
}
}
memcpy(eng->fb.px, eng->target_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
} else if (ty == 106) {
/* handler 423040: 快照逐行正弦横移, 偏移 cur*sin(cur%360+2y) */
ogs2_fb_row_wave(&eng->fb, &eng->prev_fb, cur > 0 ? cur : 0);
} else if (effect_is_shake(ty)) {
/* 震动 handler 421ba0: 每帧 cur-- 后偏移=rand()%cur, cur 偶数
   取负; 100/103 横、101/104 纵、102/105 横。原版贴快照面
   (+6c) 偏移, 空缺保留旧显示面; 移植以 prev 快照偏移、
   空缺黑。rand 以确定性伪随机替代 CRT rand。 */
int amp = cur > 0 ? cur : 0;
if (amp > 0) {
int off = (int)(((uint32_t)(eng->elapsed_ms / 25) * 1103515245u >> 16) %
(uint32_t)amp);
int dx = 0, dy = 0, yy, w, h;
if ((amp & 1) == 0)
off = -off;
if (ty == 101 || ty == 104)
dy = off;
else
dx = off;
ogs2_fb_clear(&eng->fb, 0);
w = OGS2_LOGICAL_W - (dx >= 0 ? dx : -dx);
h = OGS2_LOGICAL_H - (dy >= 0 ? dy : -dy);
if (w > 0 && h > 0)
for (yy = 0; yy < h; yy++)
memcpy(eng->fb.px + (yy + (dy > 0 ? dy : 0)) * OGS2_LOGICAL_W +
(dx > 0 ? dx : 0),
eng->prev_fb.px + (yy + (dy < 0 ? -dy : 0)) * OGS2_LOGICAL_W +
(dx < 0 ? -dx : 0),
(size_t)w * 2);
} else {
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
}
} else if (ty == 10 || ty == 12) {
/* handler 4216a0 mode0x2000000: 场景*(256-cur)/256 黑->新 */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, clamp255(cur));
} else if (ty == 11 || ty == 13) {
/* 快照*(256-cur)/256 旧->黑 */
ogs2_fb_blend_color(&eng->fb, &eng->prev_fb, 0, clamp255(cur));
} else if (ty == 14 || ty == 16) {
/* handler 421750 mode0x1000000: 白->新 */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0xFFFF, clamp255(cur));
} else if (ty == 15 || ty == 17) {
ogs2_fb_blend_color(&eng->fb, &eng->prev_fb, 0xFFFF, clamp255(cur));
} else if (ty == 88 || ty == 89) {
/* 快照 cur256->0 旧->黑 */
ogs2_fb_blend_color(&eng->fb, &eng->prev_fb, 0, clamp255(256 - cur));
} else if (ty == 18 || ty == 19 || (ty >= 48 && ty <= 55)) {
/* 18/19 handler 421800: 快照不透明 + mode1 alpha=cur 场景;
   48-55 handler 422a50: 快照 + mode0x121 alpha=cur 场景
   (场景面逐像素 alpha 全不透明, 等价全局交叉) */
ogs2_fb_blend(&eng->fb, &eng->prev_fb, &eng->fb, clamp255(cur));
} else if (ty == 20 || ty == 21) {
/* handler 4218c0: 快照 + mode0x80001 掩膜场景, 软边 opt2 */
ogs2_fb_mask_blend(&eng->fb, &eng->prev_fb, &eng->fb,
eng->has_mask ? &eng->mask : NULL, cur < 0 ? 0 : cur > 256 ? 256 : cur,
eng->effect_opt2 == 0 ? 64 : eng->effect_opt2);
} else if (ty == 22 || ty == 23) {
/* 22 handler 4219a0 / 23 handler 421ac0: 40 组竖百叶,
   每组 20px, 条纹 x=20g+2(cur-g) 宽2 全高逐帧累积;
   22 贴场景条纹, 23 填黑条纹。并集即组内 [20g, 20g+2k]
   已揭示 (k=clamp(cur-g,0,10)+1), 以 prev 为底重构。 */
int g;
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
for (g = 0; g < 40; g++) {
int k = cur - g, x0, x1, yy;
if (k < 0)
continue;
if (k > 10)
k = 10;
x0 = rx + 20 * g;
x1 = x0 + 2 * (k + 1);
if (x1 > rx + rw)
x1 = rx + rw;
for (yy = ry; yy < ry + rh && yy < OGS2_LOGICAL_H; yy++) {
if (yy < 0 || x1 <= x0)
continue;
if (ty == 22)
memcpy(eng->fb.px + yy * OGS2_LOGICAL_W + x0,
eng->scratch_fb.px + yy * OGS2_LOGICAL_W + x0,
(size_t)(x1 - x0) * 2);
else
memset(eng->fb.px + yy * OGS2_LOGICAL_W + x0, 0,
(size_t)(x1 - x0) * 2);
}
}
} else if (ty >= 24 && ty <= 27) {
/* handler 4228d0: 快照不透明 + mode2 加算场景 alpha=cur
   (24/26 cur0->256 加亮闪, 25/27 cur256->0 退回旧面) */
ogs2_fb_add_blend(&eng->fb, &eng->prev_fb, &eng->fb, cur);
} else if (ty == 28 || ty == 29) {
/* handler 421e30: mode0x10000 模糊场景不透明 半径cur
   (28 cur128->0 变清晰, 29 cur0->128 变模糊) */
ogs2_image scene_img;
memset(&scene_img, 0, sizeof(scene_img));
scene_img.width = OGS2_LOGICAL_W; scene_img.height = OGS2_LOGICAL_H;
scene_img.px = eng->fb.px;
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
scene_img.px = eng->scratch_fb.px;
ogs2_fb_blit_rect_blur_global_alpha(&eng->fb, &scene_img,
rx, ry, rx, ry, rw, rh, 255, cur);
} else if (ty == 30 || ty == 31) {
/* 30 handler 421ee0: 快照 + 模糊场景 alpha=2*(128-cur) 半径cur;
   31 handler 422060: 场景 + 模糊快照 alpha=2*(128-cur) 半径cur */
ogs2_image src_img;
memset(&src_img, 0, sizeof(src_img));
src_img.width = OGS2_LOGICAL_W; src_img.height = OGS2_LOGICAL_H;
if (ty == 30) {
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
src_img.px = eng->scratch_fb.px;
} else {
src_img.px = eng->prev_fb.px;
}
ogs2_fb_blit_rect_blur_global_alpha(&eng->fb, &src_img,
rx, ry, rx, ry, rw, rh, clamp255(2 * (128 - cur)), cur);
} else if (ty == 33 || ty == 34) {
/* handler 4225e0: mode0x20000 马赛克场景不透明 块cur */
ogs2_image scene_img;
memset(&scene_img, 0, sizeof(scene_img));
scene_img.width = OGS2_LOGICAL_W; scene_img.height = OGS2_LOGICAL_H;
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
scene_img.px = eng->scratch_fb.px;
ogs2_fb_blit_rect_mosaic_alpha(&eng->fb, &scene_img,
rx, ry, rx, ry, rw, rh, 255, cur);
} else if (ty == 35 || ty == 36) {
/* 35 handler 422680: 快照 + 马赛克场景 alpha=4*(64-cur) 块cur;
   36 handler 422800: 场景 + 马赛克快照 alpha=4*(64-cur) 块cur */
ogs2_image src_img;
memset(&src_img, 0, sizeof(src_img));
src_img.width = OGS2_LOGICAL_W; src_img.height = OGS2_LOGICAL_H;
if (ty == 35) {
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
src_img.px = eng->scratch_fb.px;
} else {
src_img.px = eng->prev_fb.px;
}
ogs2_fb_blit_rect_mosaic_alpha(&eng->fb, &src_img,
rx, ry, rx, ry, rw, rh, clamp255(4 * (64 - cur)), cur);
} else if (ty == 38 || ty == 39) {
/* handler 422240: mode0x400000 径向场景不透明 振幅cur/16
   频率8 相位逐帧-2 (38 cur256->0 相位=cur, 39 cur0->256
   相位=256-cur) */
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
ogs2_fb_radial_blend(&eng->fb, &eng->prev_fb, &eng->scratch_fb,
255, cur / 16, ty == 38 ? cur : 256 - cur, 8);
} else if (ty == 40 || ty == 41) {
/* 40 handler 422320: 快照 + 径向场景 alpha=256-cur 振幅cur/16;
   41 handler 4224f0: 场景 + 径向快照 alpha=256-cur 振幅cur/16 */
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
if (ty == 40)
ogs2_fb_radial_blend(&eng->fb, &eng->prev_fb, &eng->scratch_fb,
clamp255(256 - cur), cur / 16, 256 - cur, 8);
else
ogs2_fb_radial_blend(&eng->fb, &eng->scratch_fb, &eng->prev_fb,
clamp255(256 - cur), cur / 16, 256 - cur, 8);
} else if (ty == 82 || ty == 83 || ty == 85 || ty == 86) {
/* handler 4216a0 mode0x2000000 alpha=cur: 场景*(256-cur)/256,
   cur0<->160 停压暗保留 96/256 */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, cur);
} else if (ty == 84 || ty == 87) {
/* 同上 cur0<->128 停压暗保留 128/256 */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, cur * (255 - 128) / 128);
} else if (ty == 60 || ty == 61 || ty == 64 || ty == 65) {
/* handler 421cb0 mode5: 查表 kind4 在 FUN_00435e60 无构建
   分支, LUT 0x4e1c18 恒零, 结果整矩形黑 (原版 bug, 照抄);
   alpha=cur 为 0 的终帧不画、保留此前黑面, 终态 hold6 黑 */
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
ogs2_fb_fill_rect(&eng->fb, rx, ry, rw, rh, 0);
} else if (ty == 62 || ty == 63) {
/* handler 421d70: 快照 + mode4 乘法掩膜面 alpha=cur */
ogs2_fb_multiply_blend(&eng->fb, &eng->prev_fb,
eng->has_mask ? &eng->mask : NULL, cur);
} else if (ty == 66 || ty == 67) {
/* handler 422990: 快照 + mode2 加算掩膜面 alpha=cur */
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
if (eng->has_mask)
ogs2_fb_blit_rect_global_add(&eng->fb, &eng->mask, rx, ry, rx, ry,
rw, rh, clamp255(cur));
} else if (ty == 90 || ty == 91) {
/* 90 handler 422c00 / 91 handler 422df0: 40x40 瓷砖斜向波,
   a=clamp(cur-8row-col,0,20); 90 旧面底+场景瓷砖内缩 a
   (a 递减瓷砖长满), 91 黑瓷砖+场景瓷砖内缩 a (a 递增
   瓷砖缩没留黑)。上半行左->右、下半行右->左。 */
int row, col;
memcpy(eng->scratch_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
memcpy(eng->fb.px, eng->prev_fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
for (row = 0; row < 15; row++) {
for (col = 0; col < 20; col++) {
int tx = row < 8 ? 40 * col : OGS2_LOGICAL_W - 40 * (col + 1);
int tyy = row < 8 ? 40 * row : OGS2_LOGICAL_H - 40 * (row - 7);
int a = cur - 8 * (row < 8 ? row : row - 8) - col;
ogs2_image tile;
if (a < 0)
a = 0;
if (a > 20)
a = 20;
if (ty == 91 && a > 0)
ogs2_fb_fill_rect(&eng->fb, tx, tyy, 40, 40, 0);
if (a >= 20)
continue;
memset(&tile, 0, sizeof(tile));
tile.width = OGS2_LOGICAL_W; tile.height = OGS2_LOGICAL_H;
tile.px = eng->scratch_fb.px;
ogs2_fb_blit_rect_scaled_alpha(&eng->fb, &tile,
tx + a, tyy + a, 40 - 2 * a, 40 - 2 * a,
tx, tyy, 40, 40, 255);
}
}
} else {
/* 其余 (理论上不达: 量程表内类型已全覆盖) 交叉近似兜底 */
ogs2_fb_blend(&eng->fb, &eng->prev_fb, &eng->fb, clamp255(cur));
}
effect_rect_restore_outside(eng);
}
/* 场景层捕获：窗口/按钮/脸图/文本/选择肢之前的像素即下一
   转场快照源（原版窗口备份恢复后的显示面），见
   effect_snapshot_display。 */
memcpy(eng->scene_fb.px, eng->fb.px,
(size_t)OGS2_LOGICAL_W * OGS2_LOGICAL_H * sizeof(uint16_t));
if (eng->confirm_kind && eng->has_confirm_img && !eng->confirm_entering)
/* EFFECT 83：黑色 alpha=160，场景保留 96/256。窗口框/按钮/
   脸图/等待光标随后重绘不压暗；正文由下方颜色乘 96/256。 */
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, 160);
/* 消息窗口：框图 SYSG001 若在 GRP 包则贴，否则半透明黑底。
   WIN_CLR 后框图保留（window_visible），系统画面/菜单不画。
   backlog 保留窗口层：框图/脸图/按钮/文本照画，条目压其上。 */
if (lower && eng->window_visible &&
!eng->waiting_title && !eng->waiting_book && !eng->book_retained &&
(!eng->window_hidden || eng->window_fade_dir < 0) &&
!eng->waiting_menu) {
int drew_win = 0;
if (eng->win_state == 0) {
ogs2_pak_entry entry;
eng->win_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, SYSG_WIN_FRAME, &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->win_img) == OGS2_OK)
eng->win_state = 1;
}
if (eng->win_state == 1) {
win_btn_bake(eng); /* 按钮已烘入框图面 */
blit_alpha_or_key_global(&eng->fb, &eng->win_img, 0, WIN_Y, win_alpha);
drew_win = 1;
}
if (!drew_win) {
int xx, yy;
for (yy = WIN_Y; yy < WIN_Y + WIN_H; yy++)
for (xx = 0; xx < OGS2_LOGICAL_W; xx++) {
uint16_t px = eng->fb.px[yy * OGS2_LOGICAL_W + xx];
int keep = 256 - win_alpha * 170 / 256;
int r = ((px >> 11) & 31) * keep / 256;
int g = ((px >> 5) & 63) * keep / 256;
int b = (px & 31) * keep / 256;
eng->fb.px[yy * OGS2_LOGICAL_W + xx] =
(uint16_t)((r << 11) | (g << 5) | b);
}
}
}
/* 窗口按钮在框图面内（FUN_00411ea0 贴入 SYSG001 面），
   故在脸图/文本之下；旧实现画在脸图之上 */
if (lower && eng->window_visible && eng->win_state != 1 && !eng->waiting_title && !eng->waiting_book && !eng->book_retained && (!eng->window_hidden || eng->window_fade_dir < 0) && !eng->waiting_menu) {
if (eng->cursor_state == 0) {
ogs2_pak_entry entry;
eng->cursor_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, "SYSG013", &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->cursor_img) == OGS2_OK)
eng->cursor_state = 1;
}
if (eng->cursor_state == 1) {
int bi;
for (bi = 1; bi <= 6; bi++) {
int state = eng->win_btn_state[bi];
if (bi == 1) state = eng->auto_mode ? 2 : (bi == eng->win_btn_hover ? 1 : 0);
else if (bi == 2) state = eng->skip_mode ? 2 : (bi == eng->win_btn_hover ? 1 : 0);
else if (bi == eng->win_btn_hover && state == 0) state = 1;
ogs2_fb_blit_rect_alpha_key(&eng->fb, &eng->cursor_img,
win_btn_dst[bi][0], win_btn_dst[bi][1] + 390,
win_btn_srcx[bi], 25 + 17 * state,
win_btn_dst[bi][2], win_btn_dst[bi][3], win_alpha);
}
}
}
/* 脸图属窗口层: flag!=1 转场隐藏窗口时脸图不浮在渐变上
   (原版 FUN_004075e0 隐藏窗口对象, flag=1 才 FUN_00411350 重绘) */
if (lower && eng->has_chara && eng->chara_visible &&
(!eng->window_hidden || eng->window_fade_dir < 0) &&
!(eng->effect_type >= 0 && eng->effect_flag != 1) &&
!eng->waiting_title && !eng->waiting_book && !eng->book_retained && !eng->waiting_menu)
ogs2_fb_blit_alpha(&eng->fb, &eng->chara, 0,
OGS2_LOGICAL_H - eng->chara.height,
eng->window_fade_dir > 0 ?
    (win_alpha + 16 > 255 ? 255 : win_alpha + 16) : win_alpha);
if (lower && eng->window_visible && eng->box.visible && eng->box.text && (!eng->window_hidden || eng->window_fade_dir < 0) && !eng->waiting_menu && !eng->waiting_title && !eng->waiting_book && !eng->book_retained) {
int x0 = ogs2_engine_msg_text_x(eng);
uint32_t argb = ogs2_engine_msg_color(eng);
int dim = eng->confirm_kind ? 96 : 256;
uint16_t color = ogs2_rgb565(((argb >> 16) & 255) * dim / 256,
((argb >> 8) & 255) * dim / 256, (argb & 255) * dim / 256);
int lines = 0;
if (eng->box.name) { /* 名字行瞬显：【名字】 */
uint8_t buf[512];
size_t n = 0;
if (eng->box.name_len + 8 < sizeof(buf)) {
/* 按编码写死 */
if (eng->settings.encoding == OGS2_ENCODING_UTF8) {
memcpy(buf, "\xE3\x80\x90", 3); n = 3;
memcpy(buf + n, eng->box.name, eng->box.name_len);
n += eng->box.name_len;
memcpy(buf + n, "\xE3\x80\x91", 3); n += 3;
} else if (eng->settings.encoding == OGS2_ENCODING_CP936) {
buf[n++] = 0xA1; buf[n++] = 0xBE;
memcpy(buf + n, eng->box.name, eng->box.name_len);
n += eng->box.name_len;
buf[n++] = 0xA1; buf[n++] = 0xBF;
} else {
buf[n++] = 0x81; buf[n++] = 0x79;
memcpy(buf + n, eng->box.name, eng->box.name_len);
n += eng->box.name_len;
buf[n++] = 0x81; buf[n++] = 0x7A;
}
lines = draw_text_run_alpha(eng, buf, n, 0, (size_t)-1,
x0, TEXT_Y, color, win_alpha);
} else {
lines = 1; /* 超長名字不畫但正文仍下移一行 */
}
}
{
size_t len1, len2;
const uint8_t *t1 = ogs2_engine_msg_text(eng, &len1);
const uint8_t *t2 = ogs2_engine_msg_text2(eng, &len2);
draw_text_run_alpha(eng, t1, len1, eng->msg_page_start,
ogs2_engine_msg_shown1(eng), x0,
TEXT_Y + lines * 26, color, win_alpha);
if (t2) { /* #B 第二流 y=508，独立颜色 */
uint32_t argb2 = ogs2_engine_msg_color2(eng);
uint16_t color2 = ogs2_rgb565(((argb2 >> 16) & 255) * dim / 256,
((argb2 >> 8) & 255) * dim / 256, (argb2 & 255) * dim / 256);
draw_text_run_alpha(eng, t2, len2, 0, ogs2_engine_msg_shown2(eng), x0,
TEXT_Y2, color2, win_alpha);
}
}
}
if (lower && eng->waiting_msg && eng->window_visible && (!eng->window_hidden || eng->window_fade_dir < 0) && !eng->auto_mode && eng->msg_opcode != 104 && !eng->waiting_title && !eng->waiting_book && !eng->book_retained && !eng->waiting_menu && eng->box.shown_chars >= msg_page_target(eng)) {
/* 等待光标（复逆确证）：图 SYSG013（FUN_004110e0 加载到
this+0x110），FUN_00411fa0 汇编 dst=(0x2b2,0x21c)=(690,540)
右下角、src=(帧*25,0) 25x25、模式 0x10000000 色键、每 6 tick
换帧共 4 帧、窗口可见门控 this+0x6c4；update FUN_004041a0
case 0x67/0x68/0x6b 逐字完成且无确认输入时调用 animate，
确认推进时 param=0 复位。坐标不是左下，690,540 无误。 */
if (eng->cursor_state == 0) {
ogs2_pak_entry entry;
eng->cursor_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, "SYSG013", &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->cursor_img) == OGS2_OK)
eng->cursor_state = 1;
}
if (eng->cursor_state == 1) {
ogs2_fb_blit_rect_alpha_key(&eng->fb, &eng->cursor_img, 690, 540,
25 * eng->cursor_frame, 0, 25, 25, win_alpha);
}
}
if (lower && eng->waiting_choice && !eng->waiting_title && !eng->waiting_book && !eng->backlog_active) {
uint32_t ci, count = ogs2_engine_choice_count(eng);
if (eng->choice_bg_state == 0) {
ogs2_pak_entry entry;
eng->choice_bg_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, "SYSG002", &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->choice_bg) == OGS2_OK)
eng->choice_bg_state = 1;
}
if (eng->choice_glow_state == 0) {
ogs2_pak_entry entry;
eng->choice_glow_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, "SYSG003", &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->choice_glow) == OGS2_OK)
eng->choice_glow_state = 1;
}
for (ci = 0; ci < count; ci++) {
int rx, ry, rw, rh, factor, dw, dh, dx, dy, alpha;
const uint8_t *text;
size_t len;
ogs2_engine_choice_rect(eng, ci, &rx, &ry, &rw, &rh);
/* 入场居中缩放+文字同 alpha；退出前半未选后半选中 */
factor = ogs2_engine_choice_factor(eng, ci);
if (factor <= 0)
continue;
dw = rw * factor / 256; if (dw < 1) dw = 1;
dh = rh * factor / 256; if (dh < 1) dh = 1;
dx = rx + (rw - dw) / 2;
dy = ry + (rh - dh) / 2;
alpha = factor > 255 ? 255 : factor;
if (eng->choice_bg_state == 1)
/* SYSG002 0x121：有平面逐像素×全局，无平面色键透出 */
ogs2_fb_blit_scaled_alpha_key(&eng->fb, &eng->choice_bg, dx, dy, dw, dh,
alpha);
else {
uint32_t col = ogs2_vm_choice_color(eng->vm, ci);
ogs2_fb_fill_rect(&eng->fb, dx, dy, dw, dh, ogs2_rgb565(20, 20, 60));
ogs2_fb_fill_rect(&eng->fb, dx, dy, 4, dh,
ogs2_rgb565((col >> 16) & 255, (col >> 8) & 255, col & 255));
}
if (ogs2_engine_choice_text(eng, ci, &text, &len) == OGS2_OK) {
uint32_t col = ogs2_vm_choice_color(eng->vm, ci);
/* 文字与底图同 factor 缩放（原版表面缩放，逐字形近似） */
draw_choice_text(eng, text, len, rx, ry, rw, rh, factor,
ogs2_rgb565((col >> 16) & 255, (col >> 8) & 255, col & 255),
alpha);
}
/* glow 压在文字之上加算（原版层序：底图->文字->SYSG003 光晕） */
if (effect_enabled(eng) && ci < 6 && eng->choice_glow_arr[ci] > 0 &&
eng->choice_glow_state == 1 &&
(!eng->choice_exiting || ci == eng->choice_exit_sel)) /* 退出仅选中肢光晕 */
ogs2_fb_blit_scaled_add(&eng->fb, &eng->choice_glow, dx, dy, dw, dh,
eng->choice_glow_arr[ci] > 255 ? 255 : eng->choice_glow_arr[ci]);
}
}
if (lower && eng->backlog_active) { /* SYSG400 门控下层含 backlog */
/* backlog 呈现（伪C FUN_0040d1d0/d4b0/d7d0/cd70/d010/d090 +
   汇编 0x40d337：进入时整帧快照以 mode 0x02000000、alpha=0x80
   自混合压暗一半，条目/面板再亮色画上；Wine 原版截图量测
   场景/按钮/当前正文亮度比约 0.49 确证。SYSG012 只贴源矩形
   (0,0,112,368) 到 dst(685,40)（汇编 0x40d3b8 mode 0x21），
   整图贴会把箭头/拇指源区（y>=368）多画到画面下部。
   条目 x=150/210、y=64+104i、3 条上旧下新，悬停色
   0xffff6262、常色白。 */
int shown, x0 = eng->backlog_ev ? TEXT_X_EV : TEXT_X;
if (eng->backlog_img_state == 0) {
ogs2_pak_entry entry;
eng->backlog_img_state = 2;
if (find_entry(eng, OGS2_PAK_GRP, SYSG_BACKLOG, &entry) == OGS2_OK &&
ogs2_grp_decode(entry.data, entry.size, &eng->backlog_img) == OGS2_OK)
eng->backlog_img_state = 1;
}
ogs2_fb_blend_color(&eng->fb, &eng->fb, 0, 128); /* 整帧压暗一半 */
if (eng->backlog_img_state == 1)
blit_rect_alpha_or_key(&eng->fb, &eng->backlog_img, 685, 40,
0, 0, 112, 368); /* 滚动条面板源矩形 alpha/色键 */
for (shown = 0; shown < 3; shown++) {
int bi = backlog_shown(eng, shown);
uint16_t col;
if (bi < 0)
continue;
col = shown == eng->backlog_hover ? ogs2_rgb565(255, 98, 98)
                                  : ogs2_rgb565(255, 255, 255);
draw_text_run_alpha_ex(eng, (const uint8_t *)eng->backlog[bi].text,
strlen(eng->backlog[bi].text), 0, (size_t)-1,
x0, 64 + shown * 104, col, 255, 1, 1, 0); /* 原版无阴影无行数上限 */
if (eng->backlog_snap[bi].vm_buf) { /* 回跳按钮（移植附加） */
int by = 64 + shown * 104 + 68;
ogs2_fb_fill_rect(&eng->fb, 695, by, 64, 30,
                  ogs2_rgb565(58, 50, 38));
ogs2_fb_fill_rect(&eng->fb, 695, by, 64, 1,
                  ogs2_rgb565(201, 162, 39));
draw_text_run_alpha_ex(eng, (const uint8_t *)"JUMP",
                       4, 0, (size_t)-1, 703, by + 3,
                       ogs2_rgb565(255, 255, 255), 255, 1, 1, 0);
}
}
if (eng->backlog_img_state == 1) {
int up_state = eng->backlog_arrow_state[0];
int down_state = eng->backlog_arrow_state[1];
/* 箭头状态 0 常/1 悬停/2 按下（src x=状态*17） */
if (eng->backlog_hold_dir < 0) up_state = 2;
else if (eng->backlog_hover == 3 && up_state == 0) up_state = 1;
if (eng->backlog_hold_dir > 0) down_state = 2;
else if (eng->backlog_hover == 4 && down_state == 0) down_state = 1;
/* 上下箭头逐像素 alpha（无 alpha 平面色键） */
blit_rect_alpha_or_key(&eng->fb, &eng->backlog_img, 759, 77,
up_state * 17, 0x170, 17, 17);
blit_rect_alpha_or_key(&eng->fb, &eng->backlog_img, 759, 352,
down_state * 17, 0x181, 17, 17);
if (eng->backlog_count > 3) {
/* 拇指：源 (0x36,0x170,19x19)，dst x=758，
   y=316-page*204/(count-3)（原版 FUN_0040cd70） */
int ty = 316 - eng->backlog_page * 204 / (eng->backlog_count - 3);
ogs2_fb_blit_rect_key(&eng->fb, &eng->backlog_img, 758, ty, /* 拇指色键 */
0x36, 0x170, 19, 19);
}
}
}
if (eng->confirm_kind)
draw_confirm(eng);
draw_top_menu(eng); /* 顶部条盖一切（原版显示面顶部 28px） */

return &eng->fb;
}

int ogs2_engine_msg_active(const ogs2_engine *eng)
{
return eng->waiting_msg && eng->box.text!= NULL;
}

/* #B 分流位置（字节偏移），无 #B 返回 text_len。# 不会出现在
   CP932/CP936 尾字节（>=0x40）或 UTF-8 续字节中，字节查找安全。 */
static size_t msg_b_split(const ogs2_engine *eng)
{
    size_t i;
    if (!eng->box.text)
        return 0;
    for (i = 0; i + 1 < eng->box.text_len; i++)
        if (eng->box.text[i] == '#' && eng->box.text[i + 1] == 'B')
            return i;
    return eng->box.text_len;
}

const uint8_t *ogs2_engine_msg_text(const ogs2_engine *eng, size_t *len)
{
if (len)
*len = msg_b_split(eng);
return eng->box.text;
}

const uint8_t *ogs2_engine_msg_text2(const ogs2_engine *eng, size_t *len)
{
    /* 第二流取最後一個 #B 之後（再次 #B 覆蓋，FUN_00413170） */
    size_t split = msg_b_last(eng);
    if (!eng->box.text || split >= eng->box.text_len) {
        if (len)
            *len = 0;
        return NULL;
    }
    if (len)
        *len = eng->box.text_len - split - 2;
    return eng->box.text + split + 2;
}

size_t ogs2_engine_msg_shown1(const ogs2_engine *eng)
{
    size_t t1, t2;
    msg_stream_totals(eng, &t1, &t2);
    return eng->box.shown_chars < t1 ? eng->box.shown_chars : t1;
}

size_t ogs2_engine_msg_page_start(const ogs2_engine *eng)
{
    return eng ? eng->msg_page_start : 0;
}

size_t ogs2_engine_msg_shown2(const ogs2_engine *eng)
{
    /* 並行逐字：第二流與第一流同 tick 推進（FUN_00413620） */
    size_t t1, t2;
    msg_stream_totals(eng, &t1, &t2);
    return eng->box.shown_chars < t2 ? eng->box.shown_chars : t2;
}

const uint8_t *ogs2_engine_msg_name(const ogs2_engine *eng, size_t *len)
{
if (len)
*len = eng->box.name_len;
return eng->box.name;
}

size_t ogs2_engine_msg_shown(const ogs2_engine *eng)
{
return eng->box.shown_chars;
}

uint32_t ogs2_engine_choice_count(const ogs2_engine *eng)
{
return eng->waiting_choice? ogs2_vm_choice_count(eng->vm): 0;
}

ogs2_err ogs2_engine_choice_text(const ogs2_engine *eng, uint32_t index,
const uint8_t **ptr, size_t *len)
{
return ogs2_vm_choice_text(eng->vm, index, ptr, len);
}

uint32_t ogs2_engine_choice_color(const ogs2_engine *eng, uint32_t index)
{
    /* SEL_ITEM 颜色（407020：type1 默认 0xa2a2a2、type0 默认
       0xfafafa、第三参自订），壳层文字叠加与核心同源。 */
    if (!eng || !eng->vm)
        return 0xA2A2A2u;
    return ogs2_vm_choice_color(eng->vm, index);
}

int ogs2_engine_done(const ogs2_engine *eng)
{
return eng->done;
}

const char *ogs2_engine_status(const ogs2_engine *eng)
{
return eng->status;
}

uint32_t ogs2_engine_image_fail_count(const ogs2_engine *eng)
{
    return eng ? eng->image_fail_count : 0;
}

const char *ogs2_engine_image_fail_name(const ogs2_engine *eng)
{
    return eng ? eng->image_fail_name : "";
}

int ogs2_engine_menu_active(const ogs2_engine *eng)
{
    return eng->waiting_menu;
}

int ogs2_engine_menu_visible(const ogs2_engine *eng)
{
    return eng ? eng->menu_visible : 0;
}

/* 原版 MSG 颜色（sub_413170 对整流 strstr 【俺】）：任意位置出现
   整流青 0xFF80F0F0，否则暖白 0xFFF0E6E6；两流独立判定。
   名字头已剥离，故名字==俺 或正文含【俺】均命中。 */
static int stream_has_ore(const ogs2_engine *eng,
                          const uint8_t *text, size_t len, int with_name)
{
    static const uint8_t pat_cp932[] = {0x81,0x79,0x89,0xB4,0x81,0x7A};
    /* CP936 模式是【俺】(A1BE B0B3 A1BF)：原版 FUN_00413170
       只 strstr CP932【俺】，汉化版未改模式，故【我】暖白
       （2027-01-01 对比图实测【我】青像素为 0）。 */
    static const uint8_t pat_cp936[] = {0xA1,0xBE,0xB0,0xB3,0xA1,0xBF};
    static const uint8_t pat_utf8[] = {0xE3,0x80,0x90,0xE4,0xBF,0xA8,
                                       0xE3,0x80,0x91};
    static const uint8_t ore_cp932[] = {0x89,0xB4};
    static const uint8_t ore_cp936[] = {0xB0,0xB3};
    static const uint8_t ore_utf8[] = {0xE4,0xBF,0xA8};
    const uint8_t *pat, *ore;
    size_t pat_len, ore_len, i;
    if (!eng)
        return 0;
    switch (eng->settings.encoding) {
    case OGS2_ENCODING_CP936:
        pat = pat_cp936; pat_len = sizeof(pat_cp936);
        ore = ore_cp936; ore_len = sizeof(ore_cp936);
        break;
    case OGS2_ENCODING_UTF8:
        pat = pat_utf8; pat_len = sizeof(pat_utf8);
        ore = ore_utf8; ore_len = sizeof(ore_utf8);
        break;
    default:
        pat = pat_cp932; pat_len = sizeof(pat_cp932);
        ore = ore_cp932; ore_len = sizeof(ore_cp932);
        break;
    }
    if (with_name && eng->box.name && eng->box.name_len == ore_len &&
        memcmp(eng->box.name, ore, ore_len) == 0)
        return 1;
    if (!text || len < pat_len)
        return 0;
    for (i = 0; i + pat_len <= len; i++)
        if (memcmp(text + i, pat, pat_len) == 0)
            return 1;
    return 0;
}

uint32_t ogs2_engine_msg_color(const ogs2_engine *eng)
{
    size_t len = 0;
    const uint8_t *text = eng ? ogs2_engine_msg_text(eng, &len) : NULL;
    return stream_has_ore(eng, text, len, 1)
               ? 0xFF80F0F0u : 0xFFF0E6E6u;
}

uint32_t ogs2_engine_msg_color2(const ogs2_engine *eng)
{
    size_t len = 0;
    const uint8_t *text = eng ? ogs2_engine_msg_text2(eng, &len) : NULL;
    return stream_has_ore(eng, text, len, 0)
               ? 0xFF80F0F0u : 0xFFF0E6E6u;
}

uint32_t ogs2_engine_menu_chip_count(const ogs2_engine *eng)
{
    return (uint32_t)eng->chip_count;
}

void ogs2_engine_menu_chip_rect(const ogs2_engine *eng, uint32_t index,
                                int *x, int *y, int *w, int *h)
{
    if (index >= (uint32_t)eng->chip_count) {
        *x = *y = *w = *h = 0;
        return;
    }
    *x = eng->chips[index].x;
    *y = eng->chips[index].y;
    *w = eng->chips[index].w;
    *h = eng->chips[index].h;
}

int ogs2_engine_book_active(const ogs2_engine *eng)
{
    return eng->waiting_book;
}

int ogs2_engine_book_hover(const ogs2_engine *eng)
{
    return eng ? eng->book_hover : -1;
}

int ogs2_engine_sysg400_active(const ogs2_engine *eng)
{
    return eng ? eng->sysg400_active : 0;
}

int ogs2_engine_sysg400_hover(const ogs2_engine *eng)
{
    return eng ? eng->sysg_hover : -1;
}

/* 键盘上下 warp（原版 FUN_004163c0/16400 在 chip 间移光标）：
   在退出 chip 与已解锁图块间循环，悬停随之切换。方向映射
   dir>0 下一个、dir<0 上一个（未确证，见 docs）。 */
void ogs2_engine_sysg400_move(ogs2_engine *eng, int dir)
{
    int ids[21], n = 0, i, cur = -1;
    if (!eng || !eng->sysg400_active || eng->effect_type >= 0 || !dir)
        return;
    ids[n++] = -2; /* 退出 chip */
    /* 注册序（FUN_0041cec0）：0,1,2-6（全解锁改 19）,7,8-12,13-18 */
    {
        static const int order[20] = {0,1,2,3,4,5,6,19,7,8,9,10,11,12,
                                      13,14,15,16,17,18};
        for (i = 0; i < 20; i++)
            if (eng->sysg_unlocked[order[i]])
                ids[n++] = order[i];
    }
    for (i = 0; i < n; i++)
        if (ids[i] == eng->sysg_cursor)
            cur = i;
    if (cur < 0)
        cur = 0; /* cursor 初值0=退出 chip */
    cur = (cur + (dir > 0 ? 1 : -1) + n) % n;
    eng->sysg_cursor = ids[cur];
    eng->sysg_exit_hover = ids[cur] == -2;
    if (ids[cur] != eng->sysg_hover) {
        eng->sysg_hover = ids[cur] >= 0 ? ids[cur] : -1;
        eng->sysg_desc_alpha = 0;
    }
    eng->frame_dirty = 1;
}

void ogs2_engine_book_rect(const ogs2_engine *eng, uint32_t index,
                           int *x, int *y, int *w, int *h)
{
    (void)eng;
    if (index >= 6) {
        *x = *y = *w = *h = 0;
        return;
    }
    *x = book_rects[index][0];
    *y = book_rects[index][1];
    *w = book_rects[index][2];
    *h = book_rects[index][3];
}

int ogs2_engine_title_active(const ogs2_engine *eng)
{
    return eng ? eng->waiting_title : 0;
}
int ogs2_engine_confirm_active(const ogs2_engine *eng)
{
    return eng ? eng->confirm_kind : 0;
}
int ogs2_engine_exit_requested(const ogs2_engine *eng)
{
    return eng ? eng->exit_requested : 0;
}

/* ---------- 存读档信息解析 + 旧自定格式迁移读取 ----------
   新写走原版格式（文件末尾 orig_*）；OGS2ENG1/2/3 只读。 */

int ogs2_engine_save_info_parse(const uint8_t *buf, size_t size,
                                ogs2_save_info *info)
{
    const uint8_t *m;
    int i;
    uint32_t f[7];
    if (!buf || !info)
        return 0;
    /* 原版 data%02d.sav：结构体 0x0010 章节 + 0x0004 日期六字段 */
    if (size >= 900 + 0x14 && memcmp(buf, "OGS2ENG", 7) != 0) {
        const uint8_t *st = buf + 900;
        info->exists = 1;
        info->chapter = (int32_t)((uint32_t)st[0x10] |
                                  ((uint32_t)st[0x11] << 8) |
                                  ((uint32_t)st[0x12] << 16) |
                                  ((uint32_t)st[0x13] << 24));
        info->year = st[4] | (st[5] << 8);
        info->month = st[6] | (st[7] << 8);
        info->day = st[8] | (st[9] << 8);
        info->hour = st[10] | (st[11] << 8);
        info->minute = st[12] | (st[13] << 8);
        return 1;
    }
    if (size < 36)
        return 0;
    m = buf + size - 36;
    if (memcmp(m, "OGS2META", 8) != 0)
        return 0;
    for (i = 0; i < 7; i++)
        f[i] = (uint32_t)m[8 + i * 4] | ((uint32_t)m[9 + i * 4] << 8) |
               ((uint32_t)m[10 + i * 4] << 16) |
               ((uint32_t)m[11 + i * 4] << 24);
    info->exists = 1;
    info->chapter = (int32_t)f[0];
    info->year = (int)f[1];
    info->month = (int)f[2];
    info->day = (int)f[3];
    info->hour = (int)f[4];
    info->minute = (int)f[5];
    return 1;
}

typedef struct eng_reader {
    const uint8_t *p;
    size_t left;
} eng_reader;

static int er_bytes(eng_reader *r, const uint8_t **out, size_t len)
{
    if (r->left < len)
        return 0;
    *out = r->p;
    r->p += len;
    r->left -= len;
    return 1;
}
static int er_u32(eng_reader *r, uint32_t *out)
{
    const uint8_t *b;
    if (!er_bytes(r, &b, 4))
        return 0;
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
    return 1;
}
static int er_str(eng_reader *r, const uint8_t **out, uint32_t *len)
{
    return er_u32(r, len) && er_bytes(r, out, *len);
}

static ogs2_err engine_load_legacy(ogs2_engine *eng,
                                   const uint8_t *buf, size_t size)
{
    eng_reader r;
    const uint8_t *magic, *str;
    uint32_t v[8], len, shown, visible, vm_len;
    uint32_t ext[16];
    const uint8_t *bg_str, *chara_str, *overlay_str = NULL;
    const uint8_t *name_str = NULL, *msg_str;
    uint32_t bg_len, chara_len, overlay_len = 0, name_len = 0, msg_len;
    int i, version;
    int prev_skip;
    ogs2_err err;
    if (!eng || !buf)
        return OGS2_ERR_INVAL;
    r.p = buf;
    r.left = size;
    if (!er_bytes(&r, &magic, 8))
        return OGS2_ERR_FORMAT;
    if (memcmp(magic, "OGS2ENG3", 8) == 0)
        version = 3;
    else if (memcmp(magic, "OGS2ENG2", 8) == 0)
        version = 2;
    else if (memcmp(magic, "OGS2ENG1", 8) == 0)
        version = 1;
    else
        return OGS2_ERR_FORMAT;
    for (i = 0; i < 8; i++)
        if (!er_u32(&r, &v[i]))
            return OGS2_ERR_TRUNCATED;
    if (v[0] > OGS2_ENCODING_UTF8 || v[2] > OGS2_SCALE_FIT)
        return OGS2_ERR_FORMAT;
    memset(ext, 0, sizeof(ext));
    if (version >= 2) {
        for (i = 0; i < 16; i++)
            if (!er_u32(&r, &ext[i]))
                return OGS2_ERR_TRUNCATED;
    }
    if (!er_str(&r, &bg_str, &bg_len) || bg_len >= sizeof(eng->bg_name))
        return OGS2_ERR_FORMAT;
    if (!er_str(&r, &chara_str, &chara_len) ||
        chara_len >= sizeof(eng->chara_name))
        return OGS2_ERR_FORMAT;
    if (version >= 2) {
        if (!er_str(&r, &overlay_str, &overlay_len) ||
            overlay_len >= sizeof(eng->overlay_name))
            return OGS2_ERR_FORMAT;
        if (!er_str(&r, &name_str, &name_len) || name_len > 4096)
            return OGS2_ERR_FORMAT;
    }
    if (!er_str(&r, &msg_str, &msg_len) || msg_len > 65536 ||
        !er_u32(&r, &shown) || !er_u32(&r, &visible))
        return OGS2_ERR_FORMAT;
    if (!er_u32(&r, &vm_len) || r.left < vm_len)
        return OGS2_ERR_TRUNCATED;
    if (version == 3) {
        /* 预校验 ENG3 尾部结构，坏档不改任何状态 */
        eng_reader t;
        uint32_t u, chip_n;
        int k, j;
        t.p = r.p + vm_len;
        t.left = r.left - vm_len;
        for (k = 0; k < 2; k++)
            if (!er_str(&t, &str, &len) || len >= 64)
                return OGS2_ERR_FORMAT;
        for (k = 0; k < 10; k++)
            if (!er_u32(&t, &u))
                return OGS2_ERR_FORMAT;
        for (k = 0; k < 2; k++)
            if (!er_str(&t, &str, &len) || len >= 64)
                return OGS2_ERR_FORMAT;
        for (k = 0; k < 8; k++) {
            if (!er_str(&t, &str, &len) || len >= 64)
                return OGS2_ERR_FORMAT;
            for (j = 0; j < 7; j++)
                if (!er_u32(&t, &u))
                    return OGS2_ERR_FORMAT;
        }
        for (k = 0; k < 3; k++)
            if (!er_u32(&t, &u))
                return OGS2_ERR_FORMAT;
        if (!er_u32(&t, &chip_n) || chip_n > MAX_CHIPS)
            return OGS2_ERR_FORMAT;
        for (k = 0; k < (int)chip_n; k++) {
            for (j = 0; j < 11; j++)
                if (!er_u32(&t, &u))
                    return OGS2_ERR_FORMAT;
            if (!er_str(&t, &str, &len) || len >= 64)
                return OGS2_ERR_FORMAT;
            if (!er_str(&t, &str, &len) || len >= 256)
                return OGS2_ERR_FORMAT;
        }
    }
    /* 全校验通过（含 VM 原子 load）后才提交引擎状态；文本副本
       先分配，malloc 失败不半提交。 */
    {
        uint8_t *nc = (uint8_t *)malloc(name_len ? name_len : 1);
        uint8_t *mc = (uint8_t *)malloc(msg_len ? msg_len : 1);
        if (!nc || !mc) {
            free(nc); free(mc);
            return OGS2_ERR_NOMEM;
        }
        if (name_len)
            memcpy(nc, name_str, name_len);
        if (msg_len)
            memcpy(mc, msg_str, msg_len);
        prev_skip = eng->skip_mode;
        err = ogs2_vm_load(eng->vm, r.p, vm_len);
        if (err != OGS2_OK) {
            free(nc); free(mc);
            return err;
        }
        free(eng->name_copy); eng->name_copy = nc;
        eng->name_copy_len = name_len;
        free(eng->msg_copy); eng->msg_copy = mc;
        eng->msg_copy_len = msg_len;
    }
    eng->settings.encoding = (ogs2_text_encoding)v[0];
    eng->settings.scale = (ogs2_scale_mode)v[2];
    eng->settings.volume = (int32_t)v[3];
    eng->waiting_msg = v[4] != 0;
    eng->waiting_choice = v[5] != 0;
    eng->wait_ms = (int32_t)v[6];
    eng->done = v[7] != 0;
    eng->waiting_se = 0;
    eng->waiting_title = 0;
    eng->waiting_book = 0;
    eng->book_retained = 0;
    eng->waiting_menu = 0;
    eng->menu_visible = 0;
    eng->effect_type = -1;
    eng->waiting_pause = 0; eng->pause_ms = -1;
    eng->anim_active = 0; eng->movie_active = 0; eng->onkey_active = 0;
    eng->wait_until_ms = -1; eng->pending_effect_type = -1;
    eng->hover_chip = -1; eng->choice_hover = -1; eng->choice_progress = 256;
    eng->choice_exiting = 0; eng->choice_cursor = 0;
    eng->win_btn_hover = 0;
    memset(eng->win_btn_state, 0, sizeof(eng->win_btn_state));
    eng->sysg400_active = 0; eng->thumb_count = 0;
    eng->bg_alpha = 255; eng->bg_black = 0; eng->anim_black_mask = 0;
    eng->flicker_active = 0; eng->flicker_mode = 0;
    eng->effect_hold = 0; eng->backlog_active = 0; eng->window_hidden = 0;
    eng->title_save_mode = 0; eng->title_confirm_slot = -1;
    eng->confirm_kind = 0; eng->confirm_hover = -1;
    eng->title_save_stay_until = 0;
    eng->title_hover = -1; eng->title_staged_valid = 0;
    eng->slider_drag = -1; eng->backlog_drag = 0;
    set_status(eng, "running");
    if (version >= 2) {
        eng->settings.bgm_volume = (int32_t)ext[0];
        eng->settings.se_volume = (int32_t)ext[1];
        eng->settings.voice_volume = (int32_t)ext[2];
        eng->settings.bgm_enabled = ext[3] != 0;
        eng->settings.se_enabled = ext[4] != 0;
        eng->settings.voice_enabled = ext[5] != 0;
        eng->settings.auto_speed_level =
            (int32_t)ext[6] < 1 ? 1 : (int32_t)ext[6] > 3 ? 3
                                                           : (int32_t)ext[6];
        eng->settings.text_speed_level =
            (int32_t)ext[7] < 0 ? 0 : (int32_t)ext[7] > 3 ? 3
                                                           : (int32_t)ext[7];
        eng->settings.fullscreen = ext[8] != 0;
        for (i = 0; i < 5; i++)
            eng->settings.switches[i] = ext[9 + i] != 0;
        eng->window_visible = ext[14] != 0;
        eng->overlay_alpha = (int32_t)ext[15];
        if (eng->overlay_alpha < 0)
            eng->overlay_alpha = 0;
        if (eng->overlay_alpha > 255)
            eng->overlay_alpha = 255;
    } else {
        eng->settings.text_speed_level =
            (int32_t)v[1] <= 0 ? 0 : (int32_t)v[1] / 20 > 3 ? 3
                                                             : (int32_t)v[1] / 20;
        eng->window_visible = eng->waiting_msg;
        eng->overlay_alpha = 255;
    }
    eng->settings.text_speed = text_speed_ms(&eng->settings);
    memcpy(eng->bg_name, bg_str, bg_len);
    eng->bg_name[bg_len] = '\0';
    memcpy(eng->chara_name, chara_str, chara_len);
    eng->chara_name[chara_len] = '\0';
    memcpy(eng->overlay_name, overlay_str ? overlay_str : (const uint8_t *)"",
           overlay_len);
    eng->overlay_name[overlay_len] = '\0';
    sync_prev_script(eng);
    /* 旧版档无字段一律回默认，不残留读档前状态：skip/auto/btn/
       chips/sprites/mask/menu 图集/音频登记/延迟音频/ctrl。
       v3 在下方按档恢复覆盖。 */
    eng->skip_mode = 0; set_auto_mode(eng, 0);
    eng->btn_enabled = 0; eng->ctrl_skip = 0;
    eng->chip_count = 0; eng->menu_flags = 0;
    eng->bgm_name[0] = eng->se_name[0] = eng->voice_name[0] = 0;
    eng->mask_name[0] = 0; eng->menu_atlas_name[0] = 0;
    eng->slot2_name[0] = eng->slot4_name[0] = 0;
    eng->has_mask = 0; eng->has_menu_atlas = 0;
    ogs2_image_free(&eng->mask);
    ogs2_image_free(&eng->menu_atlas);
    memset(eng->audio_name, 0, sizeof(eng->audio_name));
    memset(eng->audio_loop, 0, sizeof(eng->audio_loop));
    memset(eng->audio_vol, 0, sizeof(eng->audio_vol));
    memset(eng->audio_pan, 0, sizeof(eng->audio_pan));
    memset(eng->audio_loop_point, 0, sizeof(eng->audio_loop_point));
    memset(eng->deferred_bgm, 0, sizeof(eng->deferred_bgm));
    memset(eng->deferred_se, 0, sizeof(eng->deferred_se));
    snap_clear(&eng->pending_choice);
    clear_load_transient(eng);
    {
        int si;
        for (si = 0; si < 8; si++) {
            ogs2_image_free(&eng->sprites[si].img);
            ogs2_image_free(&eng->sprites[si].disp);
            eng->sprites[si].has_disp = 0;
            eng->sprites[si].has = eng->sprites[si].visible = 0;
            eng->sprites[si].alpha = 255; eng->sprites[si].blur = 0;
            eng->sprites[si].dst_x = eng->sprites[si].dst_y = 0;
            eng->sprites[si].src_x = eng->sprites[si].src_y = 0;
        }
    }
    r.p += vm_len;
    r.left -= vm_len;
    if (version == 3) {
        uint32_t u[10], chip_n;
        int k, j;
        er_str(&r, &str, &len);
        memcpy(eng->bgm_name, str, len); eng->bgm_name[len] = '\0';
        er_str(&r, &str, &len);
        memcpy(eng->se_name, str, len); eng->se_name[len] = '\0';
        for (k = 0; k < 10; k++)
            er_u32(&r, &u[k]);
        eng->skip_mode = u[0] ? 1 : 0;
        eng->auto_mode = u[1] != 0 && !eng->skip_mode; /* 互斥 */
        eng->btn_enabled = u[2] != 0;
        eng->bg_dst_x = (int32_t)u[3];
        eng->bg_dst_y = (int32_t)u[4];
        eng->bg_src_x = (int32_t)u[5];
        eng->bg_src_y = (int32_t)u[6];
        eng->overlay_x = (int32_t)u[7];
        eng->overlay_y = (int32_t)u[8];
        eng->chara_visible = u[9] != 0;
        er_str(&r, &str, &len);
        memcpy(eng->mask_name, str, len); eng->mask_name[len] = '\0';
        er_str(&r, &str, &len);
        memcpy(eng->menu_atlas_name, str, len);
        eng->menu_atlas_name[len] = '\0';
        for (k = 0; k < 8; k++) {
            sprite *sp = &eng->sprites[k];
            uint32_t f[7];
            char surf_name[64]; /* v3 存的是 surface 图名，非槽名 */
            er_str(&r, &str, &len);
            if (len >= sizeof(surf_name)) len = sizeof(surf_name) - 1;
            memcpy(surf_name, str, len); surf_name[len] = '\0';
            for (j = 0; j < 7; j++)
                er_u32(&r, &f[j]);
            sp->has = f[0] != 0;
            sp->visible = f[1] != 0;
            sp->blur = 0; /* 旧格式无 blur，不残留 */
            sp->alpha = (int32_t)f[2];
            sp->dst_x = (int32_t)f[3];
            sp->dst_y = (int32_t)f[4];
            sp->src_x = (int32_t)f[5];
            sp->src_y = (int32_t)f[6];
            if (sp->has && surf_name[0]) {
                int has = 0;
                char keep[64];
                snprintf(keep, sizeof(keep), "%s", surf_name);
                set_image(eng, &sp->img, &has, surf_name,
                          (const uint8_t *)keep, strlen(keep));
                sp->has = has;
            } else {
                ogs2_image_free(&sp->img);
                sp->has = 0;
            }
        }
        er_u32(&r, &u[0]); eng->menu_flags = (int32_t)u[0];
        er_u32(&r, &u[0]); eng->menu_visible = u[0] != 0;
        er_u32(&r, &u[0]); eng->waiting_menu = u[0] != 0;
        er_u32(&r, &chip_n);
        eng->chip_count = (int)chip_n;
        for (k = 0; k < (int)chip_n; k++) {
            chip *c = &eng->chips[k];
            uint32_t f[11];
            for (j = 0; j < 11; j++)
                er_u32(&r, &f[j]);
            c->states = (int32_t)f[0];
            c->x = (int32_t)f[1]; c->y = (int32_t)f[2];
            c->w = (int32_t)f[3]; c->h = (int32_t)f[4];
            for (j = 0; j < 3; j++) {
                c->src_x[j] = (int32_t)f[5 + j * 2];
                c->src_y[j] = (int32_t)f[6 + j * 2];
            }
            er_str(&r, &str, &len);
            memcpy(c->label, str, len); c->label[len] = '\0';
            er_str(&r, &str, &len);
            memcpy(c->desc_buf, str, len); c->desc_buf[len] = '\0';
            c->desc = len ? (const uint8_t *)c->desc_buf : NULL;
            c->desc_len = len;
            c->dead = c->states < 1 || c->states > 3;
            c->drawn = eng->menu_visible && !c->dead &&
                       !(eng->menu_flags & 0x01000000);
        }
        if (eng->mask_name[0])
            set_image(eng, &eng->mask, &eng->has_mask, eng->mask_name,
                      (const uint8_t *)eng->mask_name,
                      strlen(eng->mask_name));
        else { ogs2_image_free(&eng->mask); eng->has_mask = 0; }
        if (eng->menu_atlas_name[0])
            set_image(eng, &eng->menu_atlas, &eng->has_menu_atlas,
                      eng->menu_atlas_name,
                      (const uint8_t *)eng->menu_atlas_name,
                      strlen(eng->menu_atlas_name));
    }
    /* 恢复画面与对话框 */
    ogs2_audio_stop_all(eng->audio);
    ogs2_engine_apply_volume(eng);
    if (version == 3 && eng->bgm_name[0])
        play_audio(eng, OGS2_AUDIO_BGM, (const uint8_t *)eng->bgm_name,
                   strlen(eng->bgm_name), 1);
    if (eng->bg_name[0])
        set_image(eng, &eng->bg, &eng->has_bg, eng->bg_name,
                  (const uint8_t *)eng->bg_name, strlen(eng->bg_name));
    else {
        ogs2_image_free(&eng->bg);
        eng->has_bg = 0;
    }
    if (version < 3)
        eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
    if (eng->chara_name[0]) {
        set_image(eng, &eng->chara, &eng->has_chara, eng->chara_name,
                  (const uint8_t *)eng->chara_name, strlen(eng->chara_name));
        if (version < 3)
            eng->chara_visible = eng->has_chara;
    } else {
        ogs2_image_free(&eng->chara);
        eng->has_chara = 0;
    }
    if (eng->overlay_name[0]) {
        set_image(eng, &eng->overlay, &eng->has_overlay, eng->overlay_name,
                  (const uint8_t *)eng->overlay_name,
                  strlen(eng->overlay_name));
        if (eng->has_overlay)
            ogs2_image_add_edge_alpha(&eng->overlay);
        if (version < 3) {
            eng->overlay_x = 25;
            eng->overlay_y = 20;
        }
    } else {
        ogs2_image_free(&eng->overlay);
        eng->has_overlay = 0;
    }
    /* surface 与可见层对齐（v3 sprite surface 已按档恢复的不覆盖） */
    if (eng->has_bg && !eng->sprites[0].has)
        surface_sync(eng, 0, &eng->bg);
    if (eng->has_chara && !eng->sprites[1].has)
        surface_sync(eng, 1, &eng->chara);
    if (eng->has_overlay && !eng->sprites[3].has)
        surface_sync(eng, 3, &eng->overlay);
    if (eng->has_mask && !eng->sprites[5].has)
        surface_sync(eng, 5, &eng->mask);
    if (eng->msg_copy_len > 0) {
        ogs2_textbox_set(&eng->box, eng->msg_copy, eng->msg_copy_len,
                         eng->settings.encoding);
        eng->msg_opcode = 103;
        msg_recompute_total(eng);
        if (eng->name_copy_len > 0) {
            eng->box.name = eng->name_copy;
            eng->box.name_len = eng->name_copy_len;
        }
        eng->box.shown_chars = shown <= eng->box.total_chars
                                   ? shown : eng->box.total_chars;
        msg_page_setup(eng);
        while (!msg_page_is_last(eng) &&
               eng->box.shown_chars > eng->msg_page_end) {
            eng->msg_page_start = eng->msg_page_end;
            eng->msg_page_end = msg_page_compute(eng, eng->msg_page_start);
        }
        eng->box.base_chars = eng->box.shown_chars;
        eng->box.visible = visible != 0;
        eng->window_visible = 1;
    } else {
        ogs2_textbox_clear(&eng->box);
        eng->box.visible = 0;
        if (version < 2)
            eng->window_visible = 0;
    }
    /* 读档：切已读表到存档脚本；首条 MSG 去重（原版 e40）；
       恢复的 MSG 索引未知，推进不标记。backlog 本体由存档路
       序列化恢复（另一路），此处只置去重标志。 */
    read_switch(eng);
    eng->backlog_dedup_next = 1;
    eng->msg_text_index = -1;
    /* 读档清零：cfg13/15、btn_enabled、G500、G50 条件镜像、
       timer 基准；TITLE 帧存档清 backlog。 */
    clear_cfg_13_15(eng);
    set_auto_mode(eng, eng->auto_mode); /* cfg13/15 与恢复值同步 */
    eng->win_btn_state[2] = eng->skip_mode ? 2 : 0;
    eng->btn_enabled = 0;
    ogs2_vm_set_var(eng->vm, 8, 500, 0);
    if (eng->skip_mode)
        mirror_g50_on(eng, eng->skip_mode);
    else
        mirror_g50_off(eng, prev_skip);
    eng->timer_base_ms = eng->elapsed_ms;
    {
        int32_t keep_flags = eng->menu_flags; /* 存档恢复的 flags 保留 */
        int keep_hover = eng->hover_chip;
        clear_transient_ui(eng);
        eng->menu_flags = keep_flags;
        eng->hover_chip = keep_hover;
    }
    if (strcmp(ogs2_vm_script_name(eng->vm), "TITLE") == 0) {
        memset(eng->backlog, 0, sizeof(eng->backlog));
        eng->backlog_count = 0; eng->backlog_next = 0;
        eng->backlog_page = 0; eng->backlog_dedup_next = 0;
    }
    set_status(eng, eng->done ? "ended" : "running");
    eng->frame_dirty = 1;
    return OGS2_OK;
}

int ogs2_engine_msg_text_x(const ogs2_engine *eng)
{
    if (eng && (eng->bg_name[0] == 'E' || eng->bg_name[0] == 'e') &&
        (eng->bg_name[1] == 'V' || eng->bg_name[1] == 'v'))
        return TEXT_X_EV;
    return TEXT_X;
}

void ogs2_engine_hover(ogs2_engine *eng, int x, int y)
{
    int i, found = -1;
    if (!eng)
        return;
    if (x < 0 || y < 0) {
        eng->slider_drag = -1;
        eng->slider_hold = -1;
        eng->ptr_valid = 0;
    } else {
        eng->ptr_x = x; eng->ptr_y = y; eng->ptr_valid = 1;
        if (eng->slider_drag >= 0 && eng->waiting_title == 2 &&
            !eng->confirm_kind)
            /* 偏移拖动：值=start+(x-start_x)*256/242 */
            slider_set_v(eng, eng->slider_drag,
                         eng->slider_drag_start_v +
                         (x - eng->slider_drag_start_x) * 256 / 242);
        if (eng->slider_hold >= 0 && eng->slider_hold_track)
            eng->slider_hold_x = x;
    }
    /* ONKEY kind2：游戏模式内鼠标位移才重置 idle（原版比对坐标，
       系统画面不跑）；同坐标重复 hover/离场不重置 */
    if (!eng->waiting_title && !eng->confirm_kind &&
        x >= 0 && y >= 0 &&
        (x != eng->last_hover_x || y != eng->last_hover_y)) {
        eng->last_hover_x = x;
        eng->last_hover_y = y;
        eng->onkey_idle_ms = eng->elapsed_ms;
    }
    /* 桌面顶边悬停（原版窗口消息 y<28 开、y>=28 关）：触屏
       hover 是手指位置，不自动弹，改走顶部下拉 show(1)。 */
    if (!eng->touch_mode && !eng->top_pending_cmd) {
        if (x >= 0 && x < OGS2_LOGICAL_W && y >= 0 && y < 28) {
            if (ogs2_engine_top_menu_show(eng, 1)) {
                int item = top_hit(eng, x, y);
                if (item != eng->top_hover) {
                    eng->top_hover = item;
                    eng->frame_dirty = 1;
                }
                /* 不 return：下层 hover 照常更新（选择肢/BOOK 移出清） */
            }
        } else if (eng->top_visible) {
            top_hide(eng);
        }
    } else if (eng->top_visible && !eng->top_pending_cmd &&
               x >= 0 && y >= 0 && y < 28) {
        int item = top_hit(eng, x, y);
        if (item != eng->top_hover) {
            eng->top_hover = item;
            eng->frame_dirty = 1;
        }
    }
    if (eng->effect_type >= 0 &&
        (eng->waiting_title || eng->confirm_kind))
        return; /* 转场期悬停冻结 */
    if (eng->confirm_kind) {
        int hov = in_rect(x, y, 316, 290, 60, 27) ? 0
                : in_rect(x, y, 418, 290, 70, 27) ? 1 : -1;
        if (hov != eng->confirm_hover) {
            eng->confirm_hover = hov;
            if (hov >= 0)
                eng->confirm_cursor = hov; /* 移出保留 cursor */
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->backlog_active) {
        int x0 = eng->backlog_ev ? TEXT_X_EV : TEXT_X;
        if (x < 0 || y < 0) {
            eng->backlog_drag = 0;
            found = -1;
        } else if (eng->backlog_drag && eng->backlog_count > 3) {
            /* 拖动（原版 FUN_0040cf60）：page=(start_y-y)*(count-3)/204
               +start_page，钳制 0..count-3 */
            int page = (eng->backlog_drag_y - y) *
                           (eng->backlog_count - 3) / 204 +
                       eng->backlog_drag_page;
            if (page < 0) page = 0;
            if (page > eng->backlog_count - 3)
                page = eng->backlog_count - 3;
            if (page != eng->backlog_page) {
                eng->backlog_page = page;
                eng->frame_dirty = 1;
            }
            return;
        } else if (x >= 760 && x <= 775 && y >= 78 && y <= 93 &&
                   eng->backlog_page < eng->backlog_count - 3) {
            found = 3; /* 上箭头（可向旧才亮，原版 FUN_0040d110 门） */
        } else if (x >= 760 && x <= 775 && y >= 353 && y <= 368 &&
                   eng->backlog_page > 0) {
            found = 4; /* 下箭头（可向新才亮） */
        } else {
            int shown;
            for (shown = 0; shown < 3; shown++) {
                int bi = backlog_shown(eng, shown);
                if (bi >= 0 && x > x0 && x < x0 + 528 &&
                    y >= 64 + shown * 104 &&
                    y < 64 + (shown + 1) * 104 &&
                    eng->backlog[bi].voice[0]) {
                    found = shown; /* 仅有语音条目悬停（40d500） */
                    break;
                }
            }
        }
        if (eng->backlog_hold_dir &&
            found != (eng->backlog_hold_dir < 0 ? 3 : 4)) {
            eng->backlog_hold_dir = 0; /* 按住移出：清状态/间隔 */
            eng->backlog_hold_interval = 10;
        }
        eng->backlog_arrow_state[0] =
            eng->backlog_hold_dir < 0 ? 2 : found == 3 ? 1 : 0;
        eng->backlog_arrow_state[1] =
            eng->backlog_hold_dir > 0 ? 2 : found == 4 ? 1 : 0;
        if (found != eng->backlog_hover) {
            eng->backlog_hover = found;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (!eng->waiting_title && !eng->waiting_book && !eng->backlog_active &&
        !eng->sysg400_active && !eng->window_hidden &&
        eng->elapsed_ms >= eng->win_btn_cooldown_until) {
        int btn = win_btn_hit(eng, x, y);
        if (btn && !win_btn_enabled(eng, btn))
            btn = 0; /* 悬停逐钮谓词，冷却冻结悬停 */
        if (btn != eng->win_btn_hover) {
            eng->win_btn_hover = btn;
            eng->frame_dirty = 1;
        }
    }
    if (eng->sysg400_active) {
        /* 鉴赏叠在选择/BOOK 上时先于其 hover（退出恢复下层） */
        int id, exit_hover;
        if (eng->effect_type >= 0)
            return; /* 转场期不输入 */
        id = sysg400_hit(eng, x, y);
        exit_hover = in_rect(x, y, 686, 556, 100, 34);
        if (id != eng->sysg_hover) {
            eng->sysg_hover = id;
            eng->sysg_desc_alpha = 0; /* 说明条重新淡入 */
            eng->frame_dirty = 1;
        }
        if (exit_hover != eng->sysg_exit_hover) {
            eng->sysg_exit_hover = exit_hover;
            eng->frame_dirty = 1;
        }
        if (exit_hover)
            eng->sysg_cursor = -2;
        else if (id >= 0)
            eng->sysg_cursor = id; /* 移出保留 cursor */
        return;
    }
    if (eng->waiting_title == 1) {
        if (eng->title_save_stay_until)
            return;
        if (eng->title_confirm_slot >= 0) {
            if (in_rect(x, y, 316, 290, 60, 27))
                found = 101;
            else if (in_rect(x, y, 418, 290, 70, 27))
                found = 102;
        } else {
            /* chip 集（FUN_00418c40）：槽位（存档全部/读档已有）
               ->非当前页页签->返回；槽位不可见无高亮 */
            int codes[32], n = title_cursor_codes(eng, codes), ci;
            for (ci = 0; ci < n; ci++) {
                int rx, ry, rw, rh;
                if (title_code_rect(eng, codes[ci], &rx, &ry, &rw, &rh) &&
                    in_rect(x, y, rx, ry, rw, rh)) {
                    found = codes[ci];
                    break;
                }
            }
        }
        if (found != eng->title_hover) {
            eng->title_hover = found;
            if (found >= 0)
                eng->title_cursor = found;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_title == 2) {
        /* chip 集 23 项（FUN_0041a810）：滑杆-/+、音频开关、
           全屏/单选/五开关仅未选侧、确认；已选侧不命中 */
        int codes[32], n = title_cursor_codes(eng, codes), ci;
        for (ci = 0; ci < n; ci++) {
            int rx, ry, rw, rh;
            if (title_code_rect(eng, codes[ci], &rx, &ry, &rw, &rh) &&
                in_rect(x, y, rx, ry, rw, rh)) {
                found = codes[ci];
                break;
            }
        }
        if (found != eng->title_hover) {
            eng->title_hover = found;
            if (found >= 0)
                eng->title_cursor = found;
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_choice) {
        if (eng->choice_progress < 256 || eng->choice_exiting)
            return;
        uint32_t ci, count = ogs2_engine_choice_count(eng);
        for (ci = 0; ci < count; ci++) {
            int rx, ry, rw, rh;
            ogs2_engine_choice_rect(eng, ci, &rx, &ry, &rw, &rh);
            if (x > rx + 4 && x < rx + rw - 4 &&
                y > ry + 2 && y < ry + rh - 2) {
                found = (int)ci; /* 命中取第一个（FUN_00415140） */
                break;
            }
        }
        if (found != eng->choice_hover) {
            eng->choice_hover = found; /* 未命中清 -1；hover 不写
                键盘 cursor（410ac0 type1 只写 +0xc，cursor 只由
                方向键 410bf0/410c50 修改） */
            /* glow 步长逐肢保留，悬停切换不重置（FUN_00414de0） */
            eng->frame_dirty = 1;
        }
        return;
    }
    if (eng->waiting_book) {
        if (eng->effect_type >= 0)
            return; /* 入场转场期不输入 */
        for (i = 0; i < eng->book_chips; i++) {
            const int *r = book_rects[i];
            if (in_rect(x, y, r[0], r[1], r[2], r[3])) {
                found = i;
                break;
            }
        }
        book_set_hover(eng, found);
        return;
    }
    if (!eng->waiting_menu)
        return;
    if (eng->effect_type >= 0)
        return; /* MENU_RUN 转场期不更新 hover（原版 stage0） */
    for (i = 0; i < eng->chip_count; i++) {
        chip *c = &eng->chips[i];
        if (!c->dead && chip_hit(eng, c, x, y)) {
            found = i;
            break;
        }
    }
    if (found != eng->hover_chip) {
        eng->hover_chip = found;
        if (found >= 0) {
            eng->menu_cursor = found;
            eng->menu_desc_suppressed = 0;
            eng->chips[found].drawn = 1; /* 抑制位只画 hover 过的 */
        } else {
            /* 移出清空说明文，不回默认（FUN_00416270/4106b0） */
            eng->menu_desc_suppressed = 1;
        }
        eng->frame_dirty = 1;
    }
}

static void book_set_hover(ogs2_engine *eng, int found)
{
    if (found == eng->book_hover)
        return;
    eng->book_hover = found;
    if (found >= 0)
        eng->book_cursor = found; /* 移出保留 cursor */
    eng->frame_dirty = 1;
    if (found >= 0) {
        eng->book_fade_until = 0;
        play_ui_se(eng, "nse612");
        play_audio_chan(eng, OGS2_AUDIO_BGM, 0,
                        (const uint8_t *)"lse532", 6, 1, 0, 0, 0x29800);
    } else if (eng->bgm_name[0]) {
        ogs2_audio_fade_chan(eng->audio, OGS2_AUDIO_BGM, 0, 0,
                             6000, 256 * 20); /* 256帧淡出停 */
        eng->book_fade_until = eng->elapsed_ms + 256 * 20;
    }
}

int ogs2_engine_menu_hover(const ogs2_engine *eng)
{
    return eng ? eng->hover_chip : -1;
}

void ogs2_engine_release(ogs2_engine *eng)
{
    if (!eng)
        return;
    if (eng->slider_drag >= 0)
        slider_preview(eng, eng->slider_drag, 0);
    else if (eng->slider_hold >= 0 && !eng->slider_hold_track)
        slider_preview(eng, eng->slider_hold, 1);
    eng->slider_drag = -1;
    eng->slider_hold = -1;
    eng->backlog_drag = 0;
    if (eng->backlog_hold_dir) {
        eng->backlog_hold_dir = 0;
        eng->backlog_arrow_state[0] = eng->backlog_hover == 3 ? 1 : 0;
        eng->backlog_arrow_state[1] = eng->backlog_hover == 4 ? 1 : 0;
        eng->frame_dirty = 1;
    }
}

/* TITLE chip 编码与原版注册序一致：
   TITLE_A（FUN_00418c40）：槽位 200+i（存档全部 20、读档仅
   已有档）->非当前页页签 0..4->返回 100；确认框 101/102。
   TITLE_B（FUN_0041a810）23 chip：主-/+、BGM-/+、BGM开关、
   语音-/+、语音开关、SE-/+、SE开关、全屏未选侧、单选A未选
   2 项、单选B未选 3 项、五开关未选侧、确认 60。
   滑杆 -/+ 编码 70+2i/71+2i（不可见 chip，无高亮）。 */
static int title_cursor_codes(const ogs2_engine *eng, int *codes)
{
    int n = 0, i;
    if (eng->waiting_title == 1) {
        if (eng->title_confirm_slot >= 0) {
            codes[n++] = 101; codes[n++] = 102;
        } else {
            for (i = 0; i < 20; i++) {
                if (!eng->title_save_mode) {
                    ogs2_save_info info;
                    memset(&info, 0, sizeof(info));
                    info.chapter = -1;
                    if (!eng->save_info_cb ||
                        !eng->save_info_cb(eng->save_user,
                                           eng->title_page * 20 + i,
                                           &info) || !info.exists)
                        continue;
                }
                codes[n++] = 200 + i;
            }
            for (i = 0; i < 5; i++)
                if (i != eng->title_page)
                    codes[n++] = i;
            codes[n++] = 100;
        }
    } else if (eng->waiting_title == 2) {
        const ogs2_settings *st = eng->title_staged_valid
                                  ? &eng->title_staged : &eng->settings;
        for (i = 0; i < 4; i++) {
            codes[n++] = 70 + 2 * i;
            codes[n++] = 71 + 2 * i;
            if (i > 0)
                codes[n++] = 10 + i - 1; /* BGM/语音/SE 开关 */
        }
        codes[n++] = st->fullscreen ? 21 : 20;
        for (i = 0; i < 3; i++)
            if (3 - i != st->auto_speed_level)
                codes[n++] = 30 + i;
        for (i = 0; i < 4; i++)
            if (3 - i != st->text_speed_level)
                codes[n++] = 40 + i;
        for (i = 0; i < 5; i++)
            codes[n++] = (st->switches[i] ^ (i == 0)) ? 55 + i : 50 + i;
        codes[n++] = 60;
    }
    return n;
}
static int title_code_rect(const ogs2_engine *eng, int code,
                           int *x, int *y, int *w, int *h)
{
    static const int switch_y[5] = {386, 416, 446, 478, 510};
    static const int gx[4] = {368, 450, 534, 620};
    static const int gw[4] = {64, 64, 64, 94};
    static const int rows[4] = {119, 161, 187, 212};
    (void)eng;
    if (code >= 200 && code < 220) {
        int i = code - 200;
        *x = 107 + 313 * (i / 10); *y = 150 + 34 * (i % 10);
        *w = 274; *h = 30;
    } else if (code >= 0 && code < 5) {
        *x = title_tab_xy[code][0]; *y = title_tab_xy[code][1];
        *w = 30; *h = 54;
    } else if (code == 100) { *x = 626; *y = 504; *w = 68; *h = 22; }
    else if (code == 101) { *x = 316; *y = 290; *w = 60; *h = 27; }
    else if (code == 102) { *x = 418; *y = 290; *w = 70; *h = 27; }
    else if (code >= 70 && code < 78) {
        int i = (code - 70) / 2;
        *x = (code & 1) ? 604 : 316; *y = rows[i] - 3; *w = 30; *h = 20;
    } else if (code >= 10 && code < 13) {
        *x = 642; *y = 156 + 26 * (code - 10); *w = 74; *h = 24;
    } else if (code == 20) { *x = 358; *y = 248; *w = 104; *h = 24; }
    else if (code == 21) { *x = 484; *y = 248; *w = 104; *h = 24; }
    else if (code >= 30 && code < 33) {
        *x = gx[code - 30]; *y = 292; *w = gw[code - 30]; *h = 24;
    } else if (code >= 40 && code < 44) {
        *x = gx[code - 40]; *y = 321; *w = gw[code - 40]; *h = 24;
    } else if (code >= 50 && code < 55) {
        *x = 392; *y = switch_y[code - 50]; *w = 50; *h = 20;
    } else if (code >= 55 && code < 60) {
        *x = 515; *y = switch_y[code - 55]; *w = 50; *h = 20;
    } else if (code == 60) { *x = 648; *y = 544; *w = 68; *h = 24; }
    else return 0;
    return 1;
}
static int title_code_center(const ogs2_engine *eng, int code,
                             int *cx, int *cy)
{
    int x, y, w, h;
    if (!title_code_rect(eng, code, &x, &y, &w, &h))
        return 0;
    *cx = x + w / 2; *cy = y + h / 2;
    return 1;
}

int ogs2_engine_cursor_move(ogs2_engine *eng, int dir)
{
    if (!eng || eng->done || !dir)
        return 0;
    dir = dir > 0 ? 1 : -1;
    if (eng->top_visible && eng->top_key_mode && !eng->top_pending_cmd) {
        int cur = eng->top_hover, k;
        for (k = 0; k < 5; k++) {
            cur = (cur + dir + 5) % 5;
            if (top_item_enabled(eng, cur))
                break;
        }
        if (top_item_enabled(eng, cur) && cur != eng->top_hover) {
            eng->top_hover = cur;
            eng->frame_dirty = 1;
        }
        return 1; /* 掌机/PS2 方向键选五项 */
    }
    if (eng->effect_type >= 0 &&
        (eng->waiting_title || eng->confirm_kind))
        return 1; /* 系统画面转场期光标冻结 */
    /* 方向光标原版语义（FUN_004163c0/16400）：chip 对象 cursor
       初值0、hover 移出保留，prev/next 相对 cursor 环绕并 warp。
       故无 hover 时下=1、上=末项，不是下=首项。 */
    if (eng->confirm_kind) {
        eng->confirm_cursor = (eng->confirm_cursor + dir + 2) % 2;
        eng->confirm_hover = eng->confirm_cursor;
        eng->frame_dirty = 1;
        return 1;
    }
    if (eng->waiting_title) {
        int codes[32], n, i, cur = 0;
        if (eng->title_save_stay_until)
            return 1; /* 存后停留不移光标 */
        n = title_cursor_codes(eng, codes);
        if (!n)
            return 1;
        for (i = 0; i < n; i++)
            if (codes[i] == eng->title_cursor)
                cur = i;
        cur = (cur + dir + n) % n;
        eng->title_cursor = codes[cur];
        eng->title_hover = codes[cur];
        eng->frame_dirty = 1;
        return 1;
    }
    if (eng->sysg400_active) {
        ogs2_engine_sysg400_move(eng, dir);
        return 1;
    }
    if (eng->backlog_active)
        return 0; /* backlog 方向由壳层/wheel 逐条滚动，不移下层光标 */
    if (eng->waiting_book) {
        int n = eng->book_chips, cur;
        if (eng->effect_type >= 0 || n <= 0)
            return 1;
        cur = eng->book_cursor;
        if (cur < 0 || cur >= n)
            cur = 0;
        cur = (cur + dir + n) % n;
        book_set_hover(eng, cur);
        return 1;
    }
    if (eng->waiting_choice) {
        ogs2_engine_choice_move(eng, dir);
        return 1;
    }
    if (eng->waiting_menu) {
        int n = eng->chip_count, cur, k;
        if (!n || eng->effect_type >= 0)
            return 1; /* MENU_RUN 转场期不移光标（原版 stage0） */
        cur = eng->hover_chip >= 0 ? eng->hover_chip : eng->menu_cursor;
        if (cur < 0 || cur >= n)
            cur = 0;
        for (k = 0; k < n; k++) {
            cur = (cur + dir + n) % n;
            if (!eng->chips[cur].dead)
                break;
        }
        if (eng->chips[cur].dead)
            return 1; /* 全死 chip 不动 */
        eng->menu_cursor = cur;
        eng->hover_chip = cur;
        eng->menu_desc_suppressed = 0;
        eng->chips[cur].drawn = 1;
        eng->frame_dirty = 1;
        return 1;
    }
    return 0;
}

int ogs2_engine_cursor_confirm(ogs2_engine *eng)
{
    if (!eng || eng->done)
        return 0;
    if (eng->top_visible && eng->top_key_mode && !eng->top_pending_cmd) {
        if (eng->top_hover >= 0 &&
            top_item_enabled(eng, eng->top_hover)) {
            top_press(eng, eng->top_hover);
            return 1;
        }
        return 0;
    }
    if (eng->confirm_kind) {
        if (eng->confirm_hover == 0) {
            ogs2_engine_tap(eng, 346, 303);
            return 1;
        }
        if (eng->confirm_hover == 1) {
            ogs2_engine_tap(eng, 453, 303);
            return 1;
        }
        return 0;
    }
    if (eng->waiting_title) {
        int cx, cy;
        if (eng->title_save_stay_until) {
            ogs2_engine_tap(eng, 0, 0);
            return 1;
        }
        if (!title_code_center(eng, eng->title_hover, &cx, &cy))
            return 0;
        ogs2_engine_tap(eng, cx, cy);
        return 1;
    }
    if (eng->sysg400_active) {
        if (eng->effect_type >= 0)
            return 0;
        if (eng->sysg_exit_hover) {
            ogs2_engine_tap(eng, 736, 573);
            return 1;
        }
        return eng->sysg_hover >= 0 ? 1 : 0; /* 图块确认无动作 */
    }
    if (eng->waiting_book) {
        const int *r;
        if (eng->effect_type >= 0 || eng->book_hover < 0 ||
            eng->book_hover >= eng->book_chips)
            return 0;
        r = book_rects[eng->book_hover];
        ogs2_engine_tap(eng, r[0] + r[2] / 2, r[1] + r[3] / 2);
        return 1;
    }
    if (eng->waiting_choice)
        return ogs2_engine_choice_confirm(eng);
    if (eng->waiting_menu) {
        chip *c;
        if (eng->hover_chip < 0 || eng->hover_chip >= eng->chip_count)
            return 0;
        c = &eng->chips[eng->hover_chip];
        if (c->dead)
            return 0;
        {   /* 冷门坐标极端：中心 int64 钳制防溢出 */
            int64_t cx = (int64_t)c->x + c->w / 2;
            int64_t cy = (int64_t)c->y + c->h / 2;
            ogs2_engine_tap(eng,
                            cx < -10000 ? -10000 : cx > 10000 ? 10000
                                                              : (int)cx,
                            cy < -10000 ? -10000 : cy > 10000 ? 10000
                                                              : (int)cy);
        }
        return 1;
    }
    if (eng->backlog_active) {
        int x0 = eng->backlog_ev ? TEXT_X_EV : TEXT_X;
        if (eng->backlog_hover == 3) {
            ogs2_engine_tap(eng, 767, 85);
            return 1;
        }
        if (eng->backlog_hover == 4) {
            ogs2_engine_tap(eng, 767, 360);
            return 1;
        }
        if (eng->backlog_hover >= 0 && eng->backlog_hover < 3) {
            ogs2_engine_tap(eng, x0 + 100,
                            64 + eng->backlog_hover * 104 + 50);
            return 1;
        }
        return 0;
    }
    return 0;
}

int ogs2_engine_choice_hover(const ogs2_engine *eng)
{
    return eng ? eng->choice_hover : -1;
}

void ogs2_engine_choice_move(ogs2_engine *eng, int dir)
{
    uint32_t count;
    if (!eng || !eng->waiting_choice)
        return;
    if (eng->choice_progress < 256 || eng->choice_exiting)
        return;
    count = ogs2_engine_choice_count(eng);
    if (count == 0)
        return;
    /* cursor 初值 0：下->1，上->末（环绕） */
    eng->choice_cursor =
        (eng->choice_cursor + (dir >= 0 ? 1 : -1)) % (int)count;
    if (eng->choice_cursor < 0)
        eng->choice_cursor += (int)count;
    if (eng->choice_cursor != eng->choice_hover)
        eng->choice_hover = eng->choice_cursor;
    eng->frame_dirty = 1;
}

int ogs2_engine_choice_factor(const ogs2_engine *eng, uint32_t index)
{
    int half;
    if (!eng || !eng->waiting_choice)
        return 256;
    if (!eng->choice_exiting)
        return eng->choice_progress;
    half = eng->choice_exit_total / 2;
    if ((int)index == eng->choice_exit_sel)
        return eng->choice_exit_progress <= half
                   ? 256
                   : 256 - (eng->choice_exit_progress - half) * 256 / half;
    if (eng->choice_exit_progress >= half)
        /* case3 fa8=256 帧未选肢不重贴快照，上一帧 factor=8
           残影保留到退出结束；step256 时未选肢从未画出，无残影 */
        return eng->choice_exit_step == 8 ? 8 : 0;
    return 256 - eng->choice_exit_progress * 256 / half;
}

int ogs2_engine_choice_glow(const ogs2_engine *eng, uint32_t index)
{
    if (!eng || index >= 6)
        return 0;
    return eng->choice_glow_arr[index];
}

int ogs2_engine_choice_confirm(ogs2_engine *eng)
{
    int rx, ry, rw, rh;
    if (!eng || !eng->waiting_choice || eng->choice_hover < 0 ||
        eng->choice_progress < 256 || eng->choice_exiting)
        return 0; /* 确认只选 hover */
    ogs2_engine_choice_rect(eng, (uint32_t)eng->choice_hover,
                            &rx, &ry, &rw, &rh);
    ogs2_engine_tap(eng, rx + rw / 2, ry + rh / 2);
    return eng->choice_exiting;
}

const uint8_t *ogs2_engine_menu_desc(const ogs2_engine *eng, size_t *len)
{
    if (len)
        *len = 0;
    if (!eng || !eng->menu_visible || !(eng->menu_flags & 0x1000) ||
        eng->backlog_active || eng->waiting_title || eng->waiting_book ||
        eng->book_retained || eng->sysg400_active)
        return NULL;
    if (eng->hover_chip >= 0 && eng->chips[eng->hover_chip].desc) {
        if (len)
            *len = eng->chips[eng->hover_chip].desc_len;
        return eng->chips[eng->hover_chip].desc;
    }
    if (eng->menu_default_desc_len && !eng->menu_desc_suppressed) {
        if (len)
            *len = eng->menu_default_desc_len;
        return (const uint8_t *)eng->menu_default_desc;
    }
    return NULL;
}

void ogs2_engine_menu_desc_pos(const ogs2_engine *eng, int *x, int *y)
{
    int mode = eng ? ((eng->menu_flags >> 1) & 1) : 0;
    if (x) *x = mode ? 60 : 235;
    if (y) *y = mode ? 525 : 500;
}


/* logo 根因（exe 初始化确证）：原版启动读 System.sav 后清
   G[70..79]=0，再进 TITLE 脚本；TITLE 中 IF G70==0 播 SYSGLOGO
   后置 G70=1，故 logo 每次冷启动都播，与是否首运行无关。
   G[100] 才是首运行标志：==0 时置 1 跳 MAINLOOP 进正篇（OP），
   ==1 时 logo 后进主菜单。旧结论「logo 仅首运行、System.sav
   持久化 G70 后不再播」错误（docs 三处已更正）。
   读入成功后清 G70..79，并把 sys_flags_saved 同步为读入后的
   位图（G70 已清、G100 原样），使 update 首帧不连写 System.sav；
   脚本再置 G70=1 时才新置位落盘一次。 */
static void system_load_clear_logo_flags(ogs2_engine *eng)
{
    int i;
    int32_t g100 = 0;
    for (i = 70; i <= 79; i++)
        ogs2_vm_set_var(eng->vm, 8, i, 0);
    ogs2_vm_get_var(eng->vm, 8, 100, &g100);
    eng->sys_flags_saved = g100 ? 2 : 0;
    apply_local_time_g51_55(eng); /* 读 System 后写本地时间 */
}

static ogs2_err engine_system_load_legacy(ogs2_engine *eng,
                                          const uint8_t *buf, size_t size)
{
    size_t pos = 8;
    int i;
    uint32_t vals[18];
    if (!eng || !buf || size < 8 + 18 * 4 + 5000 * 4 ||
        memcmp(buf, "OGS2SYS1", 8) != 0)
        return OGS2_ERR_FORMAT;
    for (i = 0; i < 18; i++) {
        vals[i] = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
                  ((uint32_t)buf[pos + 2] << 16) |
                  ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
    }
    eng->settings.encoding = (ogs2_text_encoding)vals[0];
    eng->settings.text_speed = (int)vals[1];
    eng->settings.scale = (int)vals[2];
    eng->settings.volume = (int)vals[3];
    eng->settings.bgm_volume = (int)vals[4];
    eng->settings.se_volume = (int)vals[5];
    eng->settings.voice_volume = (int)vals[6];
    eng->settings.bgm_enabled = (int)vals[7];
    eng->settings.se_enabled = (int)vals[8];
    eng->settings.voice_enabled = (int)vals[9];
    eng->settings.auto_speed_level =
        (int)vals[10] < 1 ? 1 : (int)vals[10] > 3 ? 3 : (int)vals[10];
    eng->settings.text_speed_level =
        (int)vals[11] > 3 ? 3 : (int)vals[11];
    eng->settings.text_speed = text_speed_ms(&eng->settings);
    eng->settings.fullscreen = (int)vals[12];
    for (i = 0; i < 5; i++)
        eng->settings.switches[i] = (int)vals[13 + i];
    for (i = 0; i < 5000; i++) {
        uint32_t v = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
                     ((uint32_t)buf[pos + 2] << 16) |
                     ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        ogs2_vm_set_var(eng->vm, 8, i, (int32_t)v);
    }
    if (size >= pos + 20 && memcmp(buf + pos, "OGS2SYS2", 8) == 0) {
        uint32_t page, shadow, bits;
        pos += 8;
        page = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
               ((uint32_t)buf[pos + 2] << 16) | ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        shadow = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
                 ((uint32_t)buf[pos + 2] << 16) | ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        bits = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
               ((uint32_t)buf[pos + 2] << 16) | ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        eng->title_page = page <= 4 ? (int)page : 0;
        eng->settings.text_shadow = shadow != 0;
        (void)bits; /* 旧全局已读表不迁移，忽略（改 MSRF 分表） */
    }
    ogs2_engine_apply_volume(eng);
    system_load_clear_logo_flags(eng); /* legacy 迁移读入同样清 */
    return OGS2_OK;
}

void ogs2_engine_debug_state(const ogs2_engine *eng, char *buf, size_t cap)
{
    if (!eng || !buf || cap == 0) return;
    snprintf(buf, cap,
        "msg=%d choice=%d menu=%d book=%d title=%d pause=%d se=%d/%d "
        "effect=%d/%d pending=%d anim=%d/%d movie=%d wait_until=%lld "
        "wait_ms=%d onkey=%d/%d elapsed=%lld script=%s",
        eng->waiting_msg, eng->waiting_choice, eng->waiting_menu,
        eng->waiting_book, eng->waiting_title, eng->waiting_pause,
        eng->waiting_se, eng->waiting_se_chan, eng->effect_type,
        eng->effect_progress, eng->pending_effect_type, eng->anim_active,
        eng->anim_type, eng->movie_active,
        (long long)eng->wait_until_ms, eng->wait_ms, eng->onkey_active,
        eng->onkey_kind, (long long)eng->elapsed_ms,
        ogs2_vm_script_name(eng->vm));
}

/* ---------- 原版存档格式（System.sav / data%02d.sav） ----------
   布局见 docs/format-notes.md（审计伪C结论）。新写一律原版格式；
   旧自定格式 OGS2ENG1/2/3、OGS2SYS1 只保留迁移读取。
   段变换：G 段与 backlog 段先 LZSS 后 XOR(buf[i]^=i&0xFF)；
   V/S 段只 LZSS 不 XOR。读时逆序：先 XOR 再 LZSS 解压。 */

#define ORIG_HEAD_SIZE 900u        /* 0x384 */
#define ORIG_CONFIG_OFF 0x10u
#define ORIG_CONFIG_SIZE 800u
#define ORIG_G_PLAIN 20000u        /* G[5000] i32 */
#define ORIG_VS_PLAIN 84000u       /* V[5000] i32 + S[500]x128 */
#define ORIG_BACKLOG_PLAIN 84804u  /* u32 环索引 + 200x424 */
#define ORIG_STRUCT_SIZE 0x5AC4u
#define ORIG_FRAME_SIZE 0x4C0u
#define ORIG_GOSUB_SLOTS 16
#define ORIG_LAYER_SLOTS 6
#define ORIG_LAYER_SIZE 0xCCu

static uint32_t orig_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void orig_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void orig_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static int orig_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}
/* 定长 char 字段写入（截断保 NUL）；读出到 dst（cap 含 NUL）。 */
static void orig_put_name(uint8_t *dst, size_t field, const char *src)
{
    size_t len = src ? strlen(src) : 0;
    if (len > field - 1)
        len = field - 1;
    memset(dst, 0, field);
    if (len)
        memcpy(dst, src, len);
}
static void orig_get_name(const uint8_t *src, size_t field, char *dst,
                          size_t cap)
{
    size_t len = 0;
    while (len < field && src[len])
        len++;
    if (len > cap - 1)
        len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* 段编码：plain -> LZSS -> (可选 XOR)。返回 malloc 字节，*out_len。 */
static uint8_t *orig_encode_segment(const uint8_t *plain, size_t plain_len,
                                    int do_xor, size_t *out_len)
{
    size_t need = 0, written = 0;
    uint8_t *buf;
    if (ogs2_lzss_compress(plain, plain_len, NULL, 0, &need) != OGS2_OK)
        return NULL;
    buf = (uint8_t *)malloc(need ? need : 1);
    if (!buf)
        return NULL;
    if (ogs2_lzss_compress(plain, plain_len, buf, need, &written) !=
            OGS2_OK ||
        written != need) {
        free(buf);
        return NULL;
    }
    if (do_xor)
        ogs2_xor_inplace(buf, need);
    *out_len = need;
    return buf;
}

/* 段解码：(可选 XOR) -> LZSS -> 定长明文。plain 须恰好 plain_len，
   长度不符视为格式错误（原版定长结构体）。 */
static ogs2_err orig_decode_segment(const uint8_t *seg, size_t seg_len,
                                    int do_xor, uint8_t *plain,
                                    size_t plain_len)
{
    uint8_t *tmp = NULL;
    const uint8_t *src = seg;
    size_t out = 0;
    ogs2_err err;
    if (do_xor) {
        tmp = (uint8_t *)malloc(seg_len ? seg_len : 1);
        if (!tmp)
            return OGS2_ERR_NOMEM;
        memcpy(tmp, seg, seg_len);
        ogs2_xor_inplace(tmp, seg_len);
        src = tmp;
    }
    err = ogs2_lzss_decompress(src, seg_len, plain, plain_len, &out);
    free(tmp);
    if (err != OGS2_OK)
        return err == OGS2_ERR_RANGE ? OGS2_ERR_FORMAT : err;
    return out == plain_len ? OGS2_OK : OGS2_ERR_FORMAT;
}

/* ----- config 800B <-> ogs2_settings -----
   开关字节 0..127 默认全 1，例外置 0：0,3,4,13,14,15,28,32,33,34,36；
   128..255 默认全 1，例外 151=0。已定位：5 特效、6 光标 warp、
   9 阴影、11 五开关之一、12 已读 skip、13 auto 镜像、14 auto
   窗口按钮禁用条件、15 auto∧14 镜像、16 选择后停 skip（极性
   与 switches[0] 相反）、24 BGM 启用、25 SE、26 语音。
   i32：256=180、260 文字速度档、264 自动等待档、268 主音量
   （直值 0..256，真实档 256=满格；settings.volume 为百分比，
   换算 volume*256/100，非整百分比回写有量化误差）、272/276 混音（未定位，原样保留）、
   280 BGM 偏移（滑杆-256）、284 SE、288 语音、336=2、340=0、344=1、
   348..371 六个 99、404=1、408 TITLE_A 页码；544 64B 字符串；
   608/640/672/704 各 32B 字体名（前两 "Default"）。
   未知字节原样保留（读旧文件）或默认填充（新文件）。encoding/scale/
   fullscreen 为移植设置，原版 config 未定位，不入原版格式。 */
static void orig_config_default(uint8_t *cfg)
{
    static const uint8_t zero0[] = {0, 3, 4, 13, 14, 15, 28,
                                    32, 33, 34, 36};
    size_t i;
    memset(cfg, 0, ORIG_CONFIG_SIZE);
    memset(cfg, 1, 256);
    for (i = 0; i < sizeof(zero0); i++)
        cfg[zero0[i]] = 0;
    cfg[151] = 0;
    orig_wr32(cfg + 256, 180);
    orig_wr32(cfg + 260, 2);
    orig_wr32(cfg + 264, 2);
    orig_wr32(cfg + 268, (uint32_t)(80 * 256 / 100)); /* 直值 */
    orig_wr32(cfg + 280, (uint32_t)-40);
    orig_wr32(cfg + 284, (uint32_t)-20);
    orig_wr32(cfg + 288, 0);
    orig_wr32(cfg + 336, 2);
    orig_wr32(cfg + 340, 0);
    orig_wr32(cfg + 344, 1);
    for (i = 0; i < 6; i++)
        orig_wr32(cfg + 348 + i * 4, 99);
    orig_wr32(cfg + 404, 1);
    orig_wr32(cfg + 408, 0);
    orig_put_name(cfg + 608, 32, "Default");
    orig_put_name(cfg + 640, 32, "Default");
}

static void orig_config_to_settings(const uint8_t *cfg, ogs2_engine *eng)
{
    ogs2_settings *s = &eng->settings;
    s->switches[0] = cfg[16] == 0; /* 字节16 极性相反 */
    s->switches[1] = cfg[12] != 0;
    s->switches[2] = cfg[5] != 0;
    s->switches[3] = cfg[6] != 0;
    s->switches[4] = cfg[11] != 0;
    s->text_shadow = cfg[9] != 0;
    s->bgm_enabled = cfg[24] != 0;
    s->se_enabled = cfg[25] != 0;    /* 原版 PLAY 判开关 25=SE */
    s->voice_enabled = cfg[26] != 0; /* 26=VOICE（FUN_00424050/424250） */
    s->text_speed_level = orig_clamp((int32_t)orig_rd32(cfg + 260), 0, 3);
    s->auto_speed_level = orig_clamp((int32_t)orig_rd32(cfg + 264), 1, 3);
    s->volume = orig_clamp((int32_t)orig_rd32(cfg + 268), 0, 256) *
                100 / 256;
    s->bgm_volume = orig_clamp((int32_t)orig_rd32(cfg + 280) + 256, 0, 256);
    s->se_volume = orig_clamp((int32_t)orig_rd32(cfg + 284) + 256, 0, 256);
    s->voice_volume = orig_clamp((int32_t)orig_rd32(cfg + 288) + 256, 0, 256);
    s->text_speed = text_speed_ms(s);
    eng->title_page = orig_clamp((int32_t)orig_rd32(cfg + 408), 0, 4);
}

static void orig_settings_to_config(const ogs2_engine *eng, uint8_t *cfg)
{
    const ogs2_settings *s = &eng->settings;
    cfg[16] = s->switches[0] ? 0 : 1;
    cfg[12] = s->switches[1] ? 1 : 0;
    cfg[5] = s->switches[2] ? 1 : 0;
    cfg[6] = s->switches[3] ? 1 : 0;
    cfg[11] = s->switches[4] ? 1 : 0;
    cfg[9] = s->text_shadow ? 1 : 0;
    cfg[24] = s->bgm_enabled ? 1 : 0;
    cfg[25] = s->se_enabled ? 1 : 0;
    cfg[26] = s->voice_enabled ? 1 : 0;
    orig_wr32(cfg + 260, (uint32_t)s->text_speed_level);
    orig_wr32(cfg + 264, (uint32_t)s->auto_speed_level);
    orig_wr32(cfg + 268, (uint32_t)(s->volume * 256 / 100));
    orig_wr32(cfg + 280, (uint32_t)(s->bgm_volume - 256));
    orig_wr32(cfg + 284, (uint32_t)(s->se_volume - 256));
    orig_wr32(cfg + 288, (uint32_t)(s->voice_volume - 256));
    orig_wr32(cfg + 408, (uint32_t)orig_clamp(eng->title_page, 0, 4));
}

/* ----- System.sav -----
   900B 头 + extra 段 + G 段。头：0x000 16B "Yami SAVE" 补 0；
   0x010 800B config；0x330 8B 未知保留；0x338 u32 G 段长 XOR 0xFF；
   0x33C u32 extra 长明文；0x340 68B 未知保留；0x384 extra 原样；
   其后 G 段（LZSS+XOR，明文 G[5000] i32）。读不校验 magic。 */
static ogs2_err orig_system_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                                 size_t *out_size)
{
    uint8_t *plain = NULL, *seg = NULL, *out = NULL;
    size_t seg_len = 0, total;
    int32_t *g = NULL;
    int i;
    ogs2_err err = OGS2_ERR_NOMEM;

    plain = (uint8_t *)malloc(ORIG_G_PLAIN);
    g = (int32_t *)malloc(5000 * sizeof(int32_t));
    if (!plain || !g)
        goto done;
    if (ogs2_vm_export_state(eng->vm, NULL, g, NULL, NULL, NULL) != OGS2_OK)
        goto done;
    for (i = 0; i < 5000; i++)
        orig_wr32(plain + i * 4, (uint32_t)g[i]);
    seg = orig_encode_segment(plain, ORIG_G_PLAIN, 1, &seg_len);
    if (!seg)
        goto done;
    total = ORIG_HEAD_SIZE + eng->sys_extra_len + seg_len;
    *out_size = total;
    if (!buf) {
        err = OGS2_OK;
        goto done;
    }
    if (cap < total) {
        err = OGS2_ERR_RANGE;
        goto done;
    }
    out = buf;
    memset(out, 0, ORIG_HEAD_SIZE);
    memcpy(out, "Yami SAVE", 9);
    if (eng->sys_config_valid)
        memcpy(out + ORIG_CONFIG_OFF, eng->sys_config, ORIG_CONFIG_SIZE);
    else
        orig_config_default(out + ORIG_CONFIG_OFF);
    orig_settings_to_config(eng, out + ORIG_CONFIG_OFF);
    /* 头尾未知区原样保留，长度字段重算覆盖 */
    memcpy(out + 0x330, eng->sys_head_tail, sizeof(eng->sys_head_tail));
    orig_wr32(out + 0x338, (uint32_t)seg_len ^ 0xFFu);
    orig_wr32(out + 0x33C, (uint32_t)eng->sys_extra_len);
    if (eng->sys_extra_len)
        memcpy(out + ORIG_HEAD_SIZE, eng->sys_extra, eng->sys_extra_len);
    memcpy(out + ORIG_HEAD_SIZE + eng->sys_extra_len, seg, seg_len);
    err = OGS2_OK;
done:
    free(plain);
    free(g);
    free(seg);
    return err;
}

static ogs2_err orig_system_load(ogs2_engine *eng, const uint8_t *buf,
                                 size_t size)
{
    uint32_t g_len, extra_len;
    uint8_t *plain = NULL;
    int32_t *g = NULL;
    ogs2_err err;
    int i;

    if (size < ORIG_HEAD_SIZE)
        return OGS2_ERR_FORMAT;
    g_len = orig_rd32(buf + 0x338) ^ 0xFFu;
    extra_len = orig_rd32(buf + 0x33C);
    if ((uint64_t)ORIG_HEAD_SIZE + extra_len + g_len > size)
        return OGS2_ERR_TRUNCATED;
    plain = (uint8_t *)malloc(ORIG_G_PLAIN);
    g = (int32_t *)malloc(5000 * sizeof(int32_t));
    if (!plain || !g) {
        free(plain);
        free(g);
        return OGS2_ERR_NOMEM;
    }
    err = orig_decode_segment(buf + ORIG_HEAD_SIZE + extra_len, g_len, 1,
                              plain, ORIG_G_PLAIN);
    if (err == OGS2_OK) {
        uint8_t *extra = NULL;
        if (extra_len) {
            extra = (uint8_t *)malloc(extra_len);
            if (!extra)
                err = OGS2_ERR_NOMEM;
            else
                memcpy(extra, buf + ORIG_HEAD_SIZE, extra_len);
        }
        if (err == OGS2_OK) {
            for (i = 0; i < 5000; i++)
                g[i] = (int32_t)orig_rd32(plain + i * 4);
            err = ogs2_vm_import_state(eng->vm, NULL, g, NULL, NULL, 0);
        }
        if (err == OGS2_OK) {
            /* 全成功才提交保留区，失败不半提交 */
            memcpy(eng->sys_config, buf + ORIG_CONFIG_OFF,
                   ORIG_CONFIG_SIZE);
            eng->sys_config_valid = 1;
            memcpy(eng->sys_head_tail, buf + 0x330,
                   sizeof(eng->sys_head_tail));
            free(eng->sys_extra);
            eng->sys_extra = extra;
            eng->sys_extra_len = extra_len;
        } else {
            free(extra);
        }
    }
    free(plain);
    free(g);
    if (err != OGS2_OK)
        return err;
    orig_config_to_settings(eng->sys_config, eng);
    ogs2_engine_apply_volume(eng);
    system_load_clear_logo_flags(eng);
    return OGS2_OK;
}

ogs2_err ogs2_engine_system_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                                 size_t *out_size)
{
    ogs2_err err;
    int cheat;
    if (!eng || !out_size)
        return OGS2_ERR_INVAL;
    cheat = eng->cg_cheat_active;
    if (cheat)
        cg_cheat_restore(eng); /* 作弊全解锁不写存档 */
    err = orig_system_save(eng, buf, cap, out_size);
    if (cheat) { /* 写完恢复临时全解锁状态 */
        int i;
        eng->cg_cheat_active = 1;
        ogs2_vm_set_var(eng->vm, 8, 2566, 1);
        for (i = 0; i < 165; i++)
            ogs2_vm_set_var(eng->vm, 8, 3000 + i, 1);
    }
    return err;
}

ogs2_err ogs2_engine_system_load(ogs2_engine *eng, const uint8_t *buf,
                                 size_t size)
{
    if (!eng || !buf)
        return OGS2_ERR_INVAL;
    if (size >= 8 && memcmp(buf, "OGS2SYS1", 8) == 0) {
        ogs2_err err = engine_system_load_legacy(eng, buf, size);
        if (err == OGS2_OK) {
            /* 迁移后按原版格式回写：保留区重置为默认 config，
               当前 settings 在 save 时映射进 config */
            eng->sys_config_valid = 0;
            memset(eng->sys_head_tail, 0, sizeof(eng->sys_head_tail));
            free(eng->sys_extra);
            eng->sys_extra = NULL;
            eng->sys_extra_len = 0;
        }
        return err;
    }
    return orig_system_load(eng, buf, size);
}

/* ----- data%02d.sav -----
   900B 头（magic "LOCALDATA" 16B 补 0，余清零；0x338 u32 恒 0、
   0x33C u32 V/S 段长、0x340 u32 backlog 段长，均为明文，真实档
   确证；旧版移植误写 0x338/0x33C 的档读时兼容）+ 0x5AC4 明文
   结构体 + V/S 段（LZSS 不 XOR，明文 V[5000] i32 后 S[500]x128）
   + backlog 段（LZSS+XOR，明文 u32 环索引 + 200x424；环索引=
   最新条槽号，条目按槽号原位存放，真实档确证）。
   结构体：0x0000 u16x2 标志（0xFFFF,0xFFFF 或 0,0xFFFF，语义
   未知，模板保留）；0x0004 u16x6 年月日时分秒；0x0010 i32
   章节=V50；0x0014 128B 零；0x0094 当前脚本帧 0x4C0；0x0554
   GOSUB 栈 16x0x4C0（深度外过期槽模板保留）；0x5154 图层槽
   6x0xCC（+0 char16 名、+0x10 i16 模式 BG=0/CHARA=2/overlay=2、
   +0x20 源 RECT、+0x30 目标 RECT，CHARA 槽 RECT 全零）；
   0x561C i32 GOSUB 深度；0x5624 128B 窗口状态（模板保留）；
   0x56A4 字体名 2x16（真实档为空）；0x56C4 64B 零；0x5704 BGM
   槽 2x80；0x57A4 SE 5x80；0x5934 语音 5x80（槽：+0 char16 名、
   +0x10 u32 淡变标志、+0x14 loop、+0x18 声像、+0x1C 音量、
   +0x20 loopPoint，+0x2C/+0x44/+0x4C 等未知 dword 模板保留）。
   脚本帧 0x4C0：+0 指令索引、+4 IP 字节偏移、+8/+0xC 返回
   索引/字节偏移、+0x10/+0x14 单槽 GOSUB 返回（推断）、+0x28
   IF 深度、+0x2C IF 栈 128 项（每项 taken 0/1，FUN_00402460/
   4024d0 确证）、+0x470 char16 脚本名、+0x480 char64 文本
   （模板保留）。+4=ip 字节偏移、+0x10/+0x14=GOSUB 返回
   索引/字节偏移、+8/+0xC=快存点索引/偏移（模板保留）。
   帧栈映射：当前帧入 0x0094，其余帧（调用者）入 GOSUB 栈区，
   深度字段写调用者帧数。读入结构体存为模板，写出覆盖已知
   字段、未知区原样回写（同 System config 策略）。 */

static void orig_write_frame(uint8_t *dst, const uint8_t *tmpl,
                             const ogs2_vm_frame_state *fr)
{
    uint32_t j;
    int keep = 0;
    if (tmpl && orig_rd32(tmpl) == fr->ip) {
        char name[64];
        orig_get_name(tmpl + 0x470, 16, name, sizeof(name));
        keep = strcmp(name, fr->name) == 0;
    }
    if (keep)
        memcpy(dst, tmpl, ORIG_FRAME_SIZE); /* +8/+0xC 快存点/+0x480 保留 */
    else
        memset(dst, 0, ORIG_FRAME_SIZE);
    orig_wr32(dst + 0x00, fr->ip);
    /* +4=ip 字节偏移、+0x10=GOSUB 返回索引、+0x14=其字节偏移
       （原版 ctx FUN_0040fac0/case 0x8f；真实档 +4=1096 等）。
       旧实现 +4 写索引、+0x14 写 valid 标志，PC 原版读入后
       RETSUB 字节偏移错位。 */
    orig_wr32(dst + 0x04, fr->ip_offset);
    orig_wr32(dst + 0x10, fr->gosub_valid ? fr->gosub_ip : 0);
    orig_wr32(dst + 0x14, fr->gosub_valid ? fr->gosub_offset : 0);
    orig_wr32(dst + 0x28, fr->if_count);
    memset(dst + 0x2C, 0, 128 * 4);
    /* IF 栈每项=taken 0/1（原版 FUN_00402460 push 0、分支命中
       FUN_004024d0 置 1；深度 f1 不入 ctx）。旧实现写深度、
       读 taken 恒 1，嵌套未命中分支读档后 ELIF/ELSE 走错。 */
    for (j = 0; j < fr->if_count && j < 128; j++)
        orig_wr32(dst + 0x2C + j * 4, fr->if_taken[j] ? 1 : 0);
    orig_put_name(dst + 0x470, 16, fr->name);
}

static void orig_read_frame(const uint8_t *src, ogs2_vm_frame_state *fr)
{
    uint32_t j, n;
    memset(fr, 0, sizeof(*fr));
    fr->ip = orig_rd32(src + 0x00);
    fr->ip_offset = orig_rd32(src + 0x04);
    fr->gosub_ip = orig_rd32(src + 0x10);
    fr->gosub_offset = orig_rd32(src + 0x14);
    /* 无 valid 标志：返回索引/偏移任一非零视为有 GOSUB 槽
       （旧移植档 +0x14=1 亦兼容） */
    fr->gosub_valid = fr->gosub_ip != 0 || fr->gosub_offset != 0;
    n = orig_rd32(src + 0x28);
    if (n > OGS2_VM_STATE_IFS)
        n = OGS2_VM_STATE_IFS;
    fr->if_count = n;
    for (j = 0; j < n; j++) {
        fr->if_taken[j] = orig_rd32(src + 0x2C + j * 4) != 0;
        fr->if_depth[j] = j + 1; /* 深度不入档，按层序近似 */
    }
    orig_get_name(src + 0x470, 16, fr->name, sizeof(fr->name));
}

static void orig_write_layer(uint8_t *dst, const uint8_t *tmpl,
                             const char *name, int16_t mode,
                             int sx, int sy, int dx, int dy, int w, int h)
{
    if (tmpl)
        memcpy(dst, tmpl, ORIG_LAYER_SIZE); /* 模式/未知区保留 */
    else {
        memset(dst, 0, ORIG_LAYER_SIZE);
        /* 真实档：有名 CHARA/overlay mode=2，空槽 mode=0 */
        orig_wr16(dst + 0x10, (uint16_t)(name && name[0] ? mode : 0));
    }
    orig_put_name(dst, 16, name);
    if (w > 0 && h > 0) {
        /* +0x20 源 RECT、+0x30 目标 RECT（真实档确证）；
           尺寸未知（图片未加载）时保留模板 RECT */
        orig_wr32(dst + 0x20, (uint32_t)sx);
        orig_wr32(dst + 0x24, (uint32_t)sy);
        orig_wr32(dst + 0x28, (uint32_t)sx + (uint32_t)w);
        orig_wr32(dst + 0x2C, (uint32_t)sy + (uint32_t)h);
        orig_wr32(dst + 0x30, (uint32_t)dx);
        orig_wr32(dst + 0x34, (uint32_t)dy);
        orig_wr32(dst + 0x38, (uint32_t)dx + (uint32_t)w);
        orig_wr32(dst + 0x3C, (uint32_t)dy + (uint32_t)h);
    }
}

static void orig_write_audio_slot(uint8_t *dst, const uint8_t *tmpl,
                                  const char *name, int loop,
                                  int vol, int pan, int32_t loop_point)
{
    if (tmpl)
        memcpy(dst, tmpl, 80); /* +0x10 标志/未知 dword 保留 */
    else
        memset(dst, 0, 80);
    orig_put_name(dst, 16, name);
    orig_wr32(dst + 0x14, loop ? 1 : 0);
    orig_wr32(dst + 0x18, (uint32_t)pan); /* 槽 +0x18=pan +0x1C=vol（登记函数确证） */
    orig_wr32(dst + 0x1C, (uint32_t)vol);
    orig_wr32(dst + 0x20, (uint32_t)loop_point);
}

static ogs2_err orig_data_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                               size_t *out_size)
{
    uint8_t *st = NULL, *vs_plain = NULL, *bl_plain = NULL;
    uint8_t *vs_seg = NULL, *bl_seg = NULL, *sbuf = NULL;
    int32_t *v = NULL;
    ogs2_vm_frame_state *frames = NULL;
    uint32_t frame_count = 0;
    size_t vs_len = 0, bl_len = 0, total;
    ogs2_err err = OGS2_ERR_NOMEM;
    int i;

    st = (uint8_t *)calloc(1, ORIG_STRUCT_SIZE);
    vs_plain = (uint8_t *)malloc(ORIG_VS_PLAIN);
    bl_plain = (uint8_t *)calloc(1, ORIG_BACKLOG_PLAIN);
    v = (int32_t *)malloc(5000 * sizeof(int32_t));
    sbuf = (uint8_t *)malloc(500 * 128);
    frames = (ogs2_vm_frame_state *)calloc(OGS2_VM_STATE_FRAMES,
                                           sizeof(ogs2_vm_frame_state));
    if (!st || !vs_plain || !bl_plain || !v || !sbuf || !frames)
        goto done;
    if (ogs2_vm_export_state(eng->vm, v, NULL, sbuf, frames,
                             &frame_count) != OGS2_OK || frame_count == 0)
        goto done;
    /* 菜单等待中存档：顶帧回退 MENU_INIT，读档重新收集 chip
       （原版结构体无菜单状态；同选择肢 SEL_START 回退策略，
       否则读档落在 MENU_RUN 之后、选择结果永不写入） */
    if (eng->waiting_menu && eng->menu_init_script[0] &&
        strcmp(frames[frame_count - 1].name,
               eng->menu_init_script) == 0 &&
        eng->menu_init_ip < frames[frame_count - 1].ip) {
        frames[frame_count - 1].ip = eng->menu_init_ip;
        frames[frame_count - 1].ip_offset =
            ogs2_vm_top_instr_offset(eng->vm, eng->menu_init_ip);
    }

    /* 结构体头：模板为底（标志/未知区保留），无模板写默认标志 */
    if (eng->data_struct)
        memcpy(st, eng->data_struct, ORIG_STRUCT_SIZE);
    /* 标志原版每次重写（FUN_0040f230）：[0]=BTN_EN?0xFFFF:0，
       [1]=0xFFFF。真实档 data00 FFFF/FFFF、data100 0000/FFFF。 */
    orig_wr16(st + 0x0000, eng->btn_enabled ? 0xFFFF : 0);
    orig_wr16(st + 0x0002, 0xFFFF);
    {
        time_t now = time(NULL);
        struct tm *tp = localtime(&now);
        if (tp) {
            orig_wr16(st + 0x0004, (uint16_t)(tp->tm_year + 1900));
            orig_wr16(st + 0x0006, (uint16_t)(tp->tm_mon + 1));
            orig_wr16(st + 0x0008, (uint16_t)tp->tm_mday);
            orig_wr16(st + 0x000A, (uint16_t)tp->tm_hour);
            orig_wr16(st + 0x000C, (uint16_t)tp->tm_min);
            orig_wr16(st + 0x000E, (uint16_t)tp->tm_sec);
        }
    }
    orig_wr32(st + 0x0010, (uint32_t)v[50]); /* 章节=V50 */
    /* 当前帧 + 调用者帧入 GOSUB 栈区（深度外过期槽模板保留） */
    orig_write_frame(st + 0x0094,
                     eng->data_struct ? eng->data_struct + 0x0094 : NULL,
                     &frames[frame_count - 1]);
    for (i = 0; i + 1 < (int)frame_count && i < ORIG_GOSUB_SLOTS; i++)
        orig_write_frame(st + 0x0554 + i * ORIG_FRAME_SIZE,
                         eng->data_struct
                             ? eng->data_struct + 0x0554 +
                                   i * ORIG_FRAME_SIZE
                             : NULL,
                         &frames[i]);
    orig_wr32(st + 0x561C, frame_count - 1); /* GOSUB 深度=调用者数 */
    /* 图层槽 0..5 与 surface 槽同号：0 BG / 1 CHARA / 2 / 3 overlay /
       4 第二脸图 / 5 mask。名写槽名（SPRITE 换 surface 不改名，
       存档恢复按名重载 surface，sprite 图不入档，同原版）；
       矩形/尺寸取该槽 surface（0/3 取可见层同图）。 */
    {
        const uint8_t *tm = eng->data_struct;
        orig_write_layer(st + 0x5154 + 0 * ORIG_LAYER_SIZE,
                         tm ? tm + 0x5154 + 0 * ORIG_LAYER_SIZE : NULL,
                         eng->bg_name, 0,
                         eng->bg_src_x, eng->bg_src_y,
                         eng->bg_dst_x, eng->bg_dst_y,
                         eng->has_bg ? eng->bg.width : 0,
                         eng->has_bg ? eng->bg.height : 0);
        orig_write_layer(st + 0x5154 + 1 * ORIG_LAYER_SIZE,
                         tm ? tm + 0x5154 + 1 * ORIG_LAYER_SIZE : NULL,
                         eng->chara_name, 2, 0, 0, 0, 0, 0, 0);
        orig_write_layer(st + 0x5154 + 2 * ORIG_LAYER_SIZE,
                         tm ? tm + 0x5154 + 2 * ORIG_LAYER_SIZE : NULL,
                         eng->slot2_name,
                         0, eng->sprites[2].src_x, eng->sprites[2].src_y,
                         eng->sprites[2].dst_x, eng->sprites[2].dst_y,
                         eng->sprites[2].has ? eng->sprites[2].img.width
                                             : 0,
                         eng->sprites[2].has ? eng->sprites[2].img.height
                                             : 0);
        orig_write_layer(st + 0x5154 + 3 * ORIG_LAYER_SIZE,
                         tm ? tm + 0x5154 + 3 * ORIG_LAYER_SIZE : NULL,
                         eng->overlay_name, 2, 0, 0,
                         eng->overlay_x, eng->overlay_y,
                         eng->has_overlay ? eng->overlay.width : 0,
                         eng->has_overlay ? eng->overlay.height : 0);
        orig_write_layer(st + 0x5154 + 4 * ORIG_LAYER_SIZE,
                         tm ? tm + 0x5154 + 4 * ORIG_LAYER_SIZE : NULL,
                         eng->slot4_name,
                         0, eng->sprites[4].src_x, eng->sprites[4].src_y,
                         eng->sprites[4].dst_x, eng->sprites[4].dst_y,
                         eng->sprites[4].has ? eng->sprites[4].img.width
                                             : 0,
                         eng->sprites[4].has ? eng->sprites[4].img.height
                                             : 0);
        orig_write_layer(st + 0x5154 + 5 * ORIG_LAYER_SIZE,
                         tm ? tm + 0x5154 + 5 * ORIG_LAYER_SIZE : NULL,
                         eng->mask_name, 0, 0, 0, 0, 0, 0, 0);
    }
    /* 窗口状态 128B + 字体名 2x16：模板保留；无模板全零
       （真实档字体名为空，窗口可见性读档按 backlog 恢复） */
    /* 音频槽 */
    for (i = 0; i < 2; i++)
        orig_write_audio_slot(st + 0x5704 + i * 80,
                              eng->data_struct
                                  ? eng->data_struct + 0x5704 + i * 80
                                  : NULL,
                              eng->audio_name[OGS2_AUDIO_BGM][i],
                              eng->audio_loop[OGS2_AUDIO_BGM][i],
                              eng->audio_vol[OGS2_AUDIO_BGM][i],
                              eng->audio_pan[OGS2_AUDIO_BGM][i],
                              eng->audio_loop_point[OGS2_AUDIO_BGM][i]);
    for (i = 0; i < 5; i++)
        orig_write_audio_slot(st + 0x57A4 + i * 80,
                              eng->data_struct
                                  ? eng->data_struct + 0x57A4 + i * 80
                                  : NULL,
                              eng->audio_name[OGS2_AUDIO_SE][i],
                              eng->audio_loop[OGS2_AUDIO_SE][i],
                              eng->audio_vol[OGS2_AUDIO_SE][i],
                              eng->audio_pan[OGS2_AUDIO_SE][i],
                              eng->audio_loop_point[OGS2_AUDIO_SE][i]);
    for (i = 0; i < 5; i++)
        orig_write_audio_slot(st + 0x5934 + i * 80,
                              eng->data_struct
                                  ? eng->data_struct + 0x5934 + i * 80
                                  : NULL,
                              eng->audio_name[OGS2_AUDIO_VOICE][i],
                              eng->audio_loop[OGS2_AUDIO_VOICE][i],
                              eng->audio_vol[OGS2_AUDIO_VOICE][i],
                              eng->audio_pan[OGS2_AUDIO_VOICE][i],
                              eng->audio_loop_point[OGS2_AUDIO_VOICE][i]);

    /* V/S 明文：V 前 S 后（真实档往返确证） */
    for (i = 0; i < 5000; i++)
        orig_wr32(vs_plain + i * 4, (uint32_t)v[i]);
    memcpy(vs_plain + 20000, sbuf, 500 * 128);

    /* backlog 明文：环索引=最新条槽号 + 200 条原位槽
       （text384+voice32+text_idx+voice_idx，真实档确证）。
       空槽清零；无条目环索引写 0（未确证）。 */
    orig_wr32(bl_plain, eng->backlog_count > 0
                            ? (uint32_t)((eng->backlog_next + 199) % 200)
                            : 0);
    for (i = 0; i < eng->backlog_count && i < 200; i++) {
        int src = (eng->backlog_next - eng->backlog_count + i) % 200;
        uint8_t *e;
        if (src < 0)
            src += 200;
        e = bl_plain + 4 + src * 424;
        memcpy(e, eng->backlog[src].text, 384);
        memcpy(e + 384, eng->backlog[src].voice, 32);
        orig_wr32(e + 416, (uint32_t)eng->backlog[src].text_idx);
        orig_wr32(e + 420, (uint32_t)eng->backlog[src].voice_idx);
    }

    vs_seg = orig_encode_segment(vs_plain, ORIG_VS_PLAIN, 0, &vs_len);
    bl_seg = orig_encode_segment(bl_plain, ORIG_BACKLOG_PLAIN, 1, &bl_len);
    if (!vs_seg || !bl_seg)
        goto done;
    total = ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE + vs_len + bl_len;
    *out_size = total;
    if (!buf) {
        err = OGS2_OK;
        goto done;
    }
    if (cap < total) {
        err = OGS2_ERR_RANGE;
        goto done;
    }
    memset(buf, 0, ORIG_HEAD_SIZE);
    memcpy(buf, "LOCALDATA", 9);
    /* 0x338 恒 0（memset 已清），长度在 0x33C/0x340（真实档） */
    orig_wr32(buf + 0x33C, (uint32_t)vs_len);
    orig_wr32(buf + 0x340, (uint32_t)bl_len);
    memcpy(buf + ORIG_HEAD_SIZE, st, ORIG_STRUCT_SIZE);
    memcpy(buf + ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE, vs_seg, vs_len);
    memcpy(buf + ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE + vs_len, bl_seg, bl_len);
    err = OGS2_OK;
done:
    free(st);
    free(vs_plain);
    free(bl_plain);
    free(vs_seg);
    free(bl_seg);
    free(sbuf);
    free(v);
    free(frames);
    return err;
}

static ogs2_err orig_data_load(ogs2_engine *eng, const uint8_t *buf,
                               size_t size)
{
    const uint8_t *st;
    uint32_t vs_len, bl_len, depth, i;
    uint8_t *vs_plain = NULL, *bl_plain = NULL;
    int32_t *v = NULL;
    ogs2_vm_frame_state *frames = NULL;
    uint32_t frame_count = 0;
    int prev_skip = eng->skip_mode;
    int title_frame = 0;
    char layer_name[ORIG_LAYER_SLOTS][64];
    int layer_rect[ORIG_LAYER_SLOTS][4]; /* 源/目标 RECT left,top */
    uint8_t *tmpl = NULL;
    char audio_name[3][5][64];
    int audio_loop[3][5], audio_vol[3][5], audio_pan[3][5];
    int32_t audio_lp[3][5];
    uint32_t audio_flags[3][5];
    ogs2_err err;

    if (size < ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE)
        return OGS2_ERR_FORMAT;
    /* 真实档：0x338=0、0x33C=V/S 长、0x340=backlog 长。
       旧版移植误写 0x338/0x33C（0x340=0），兼容读入。 */
    if (orig_rd32(buf + 0x338) == 0 || orig_rd32(buf + 0x340) != 0) {
        vs_len = orig_rd32(buf + 0x33C);
        bl_len = orig_rd32(buf + 0x340);
    } else {
        vs_len = orig_rd32(buf + 0x338);
        bl_len = orig_rd32(buf + 0x33C);
    }
    if ((uint64_t)ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE + vs_len + bl_len > size)
        return OGS2_ERR_TRUNCATED;
    st = buf + ORIG_HEAD_SIZE;

    vs_plain = (uint8_t *)malloc(ORIG_VS_PLAIN);
    bl_plain = (uint8_t *)malloc(ORIG_BACKLOG_PLAIN);
    v = (int32_t *)malloc(5000 * sizeof(int32_t));
    frames = (ogs2_vm_frame_state *)calloc(OGS2_VM_STATE_FRAMES,
                                           sizeof(ogs2_vm_frame_state));
    if (!vs_plain || !bl_plain || !v || !frames) {
        err = OGS2_ERR_NOMEM;
        goto done;
    }
    err = orig_decode_segment(buf + ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE,
                              vs_len, 0, vs_plain, ORIG_VS_PLAIN);
    if (err != OGS2_OK)
        goto done;
    err = orig_decode_segment(buf + ORIG_HEAD_SIZE + ORIG_STRUCT_SIZE +
                                  vs_len,
                              bl_len, 1, bl_plain, ORIG_BACKLOG_PLAIN);
    if (err != OGS2_OK)
        goto done;
    for (i = 0; i < 5000; i++)
        v[i] = (int32_t)orig_rd32(vs_plain + i * 4);

    /* 帧栈：GOSUB 栈区调用者帧 + 当前帧 */
    depth = (uint32_t)orig_rd32(st + 0x561C);
    if (depth > ORIG_GOSUB_SLOTS - 1)
        depth = ORIG_GOSUB_SLOTS - 1;
    for (i = 0; i < depth; i++) {
        orig_read_frame(st + 0x0554 + i * ORIG_FRAME_SIZE,
                        &frames[frame_count]);
        if (frames[frame_count].name[0])
            frame_count++;
    }
    orig_read_frame(st + 0x0094, &frames[frame_count]);
    if (!frames[frame_count].name[0]) {
        err = OGS2_ERR_FORMAT;
        goto done;
    }
    frame_count++;
    if (frame_count > OGS2_VM_STATE_FRAMES)
        frame_count = OGS2_VM_STATE_FRAMES;
    title_frame = strcmp(frames[frame_count - 1].name, "TITLE") == 0;

    for (i = 0; i < ORIG_LAYER_SLOTS; i++) {
        const uint8_t *slot = st + 0x5154 + i * ORIG_LAYER_SIZE;
        orig_get_name(slot, 16, layer_name[i], sizeof(layer_name[i]));
        layer_rect[i][0] = (int32_t)orig_rd32(slot + 0x20);
        layer_rect[i][1] = (int32_t)orig_rd32(slot + 0x24);
        layer_rect[i][2] = (int32_t)orig_rd32(slot + 0x30);
        layer_rect[i][3] = (int32_t)orig_rd32(slot + 0x34);
    }
    {
        static const struct { int kind, count; uint32_t off; } groups[3] = {
            {OGS2_AUDIO_BGM, 2, 0x5704},
            {OGS2_AUDIO_SE, 5, 0x57A4},
            {OGS2_AUDIO_VOICE, 5, 0x5934},
        };
        int gi, ci;
        memset(audio_name, 0, sizeof(audio_name));
        for (gi = 0; gi < 3; gi++)
            for (ci = 0; ci < groups[gi].count; ci++) {
                const uint8_t *slot = st + groups[gi].off + ci * 80;
                int kind = groups[gi].kind;
                orig_get_name(slot, 16, audio_name[kind][ci],
                              sizeof(audio_name[kind][ci]));
                audio_flags[kind][ci] = orig_rd32(slot + 0x10);
                audio_loop[kind][ci] = (int32_t)orig_rd32(slot + 0x14) != 0;
                audio_pan[kind][ci] = (int32_t)orig_rd32(slot + 0x18);
                audio_vol[kind][ci] = (int32_t)orig_rd32(slot + 0x1C);
                audio_lp[kind][ci] = (int32_t)orig_rd32(slot + 0x20);
            }
    }

    tmpl = (uint8_t *)malloc(ORIG_STRUCT_SIZE);
    if (!tmpl) {
        err = OGS2_ERR_NOMEM;
        goto done;
    }
    memcpy(tmpl, st, ORIG_STRUCT_SIZE);

    /* VM 原子导入（V/S/帧；G 保持 System 现值） */
    err = ogs2_vm_import_state(eng->vm, v, NULL, vs_plain + 20000,
                               frames, frame_count);
    if (err != OGS2_OK)
        goto done;

    /* ---- 提交引擎状态 ---- */
    free(eng->data_struct);
    eng->data_struct = tmpl;
    tmpl = NULL;
    eng->waiting_msg = 0;
    eng->waiting_choice = 0;
    eng->waiting_menu = 0;
    eng->menu_visible = 0;
    eng->waiting_book = 0;
    eng->book_retained = 0;
    eng->waiting_title = 0;
    eng->title_save_mode = 0;
    eng->title_confirm_slot = -1;
    eng->title_save_stay_until = 0;
    eng->waiting_pause = 0;
    eng->pause_ms = -1;
    eng->waiting_se = 0;
    eng->waiting_voice = 0;
    eng->effect_type = -1;
    eng->pending_effect_type = -1;
    eng->anim_active = 0;
    eng->movie_active = 0;
    eng->onkey_active = 0;
    eng->wait_until_ms = -1;
    eng->wait_ms = 0;
    eng->hover_chip = -1;
    eng->choice_hover = -1;
    eng->choice_progress = 256;
    eng->choice_exiting = 0;
    eng->choice_cursor = 0;
    eng->chip_count = 0;
    eng->thumb_count = 0;
    eng->sysg400_active = 0;
    eng->bg_alpha = 255;
    eng->bg_black = 0;
    eng->anim_black_mask = 0;
    eng->flicker_active = 0;
    eng->backlog_active = 0;
    eng->window_hidden = 0;
    eng->skip_mode = 0;
    set_auto_mode(eng, 0);
    eng->ctrl_skip = 0;
    clear_load_transient(eng);
    snap_clear(&eng->pending_choice);
    free(eng->name_copy); eng->name_copy = NULL; eng->name_copy_len = 0;
    eng->done = 0;
    /* 读档清零：cfg13/15、btn、G500、G50 条件清、timer、瞬时 UI */
    clear_cfg_13_15(eng);
    eng->btn_enabled = 0;
    ogs2_vm_set_var(eng->vm, 8, 500, 0);
    mirror_g50_off(eng, prev_skip);
    eng->timer_base_ms = eng->elapsed_ms;
    clear_transient_ui(eng);
    eng->overlay_alpha = 255;
    sync_prev_script(eng);
    /* 切已读表到存档脚本、恢复 MSG 索引未知：推进时不得用
       读档前脚本的表/索引误标已读（legacy 路径同此）。 */
    read_switch(eng);
    eng->msg_text_index = -1;

    /* backlog：环索引=最新条槽号，条目原位入环（真实档确证），
       读档首条去重。next=最新+1，追加覆盖最旧。 */
    memset(eng->backlog, 0, sizeof(eng->backlog));
    eng->backlog_count = 0;
    eng->backlog_next = 0;
    eng->backlog_page = 0;
    eng->backlog_dedup_next = title_frame ? 0 : 1;
    if (!title_frame) { /* TITLE 帧存档 backlog 清，不恢复 */
        /* 原版 FUN_00414b40 按环序（最旧->最新）逐条 add，
           压实到槽 0..n-1、环索引=n-1；旧实现原位保留，
           空洞槽会显示空条目且再存档槽位与原版不一致。 */
        uint32_t ring = orig_rd32(bl_plain) % 200;
        uint32_t k;
        for (k = 0; k < 200; k++) {
            uint32_t slot = (ring + 1 + k) % 200;
            const uint8_t *e = bl_plain + 4 + slot * 424;
            int dst;
            if (!e[0])
                continue;
            dst = eng->backlog_count++;
            memcpy(eng->backlog[dst].text, e, 384);
            eng->backlog[dst].text[383] = '\0';
            memcpy(eng->backlog[dst].voice, e + 384, 32);
            eng->backlog[dst].voice[31] = '\0';
            eng->backlog[dst].text_idx = (int32_t)orig_rd32(e + 416);
            eng->backlog[dst].voice_idx = (int32_t)orig_rd32(e + 420);
        }
        eng->backlog_next = eng->backlog_count % 200;
    }

    /* 图层恢复（槽序同写出推断） */
    ogs2_audio_stop_all(eng->audio);
    memset(eng->audio_name, 0, sizeof(eng->audio_name));
    memset(eng->audio_loop, 0, sizeof(eng->audio_loop));
    memset(eng->audio_vol, 0, sizeof(eng->audio_vol));
    memset(eng->audio_pan, 0, sizeof(eng->audio_pan));
    memset(eng->audio_loop_point, 0, sizeof(eng->audio_loop_point));
    memset(eng->deferred_bgm, 0, sizeof(eng->deferred_bgm));
    memset(eng->deferred_se, 0, sizeof(eng->deferred_se));
    eng->bgm_name[0] = eng->se_name[0] = eng->voice_name[0] = 0;
    if (layer_name[0][0]) {
        set_image(eng, &eng->bg, &eng->has_bg, eng->bg_name,
                  (const uint8_t *)layer_name[0], strlen(layer_name[0]));
        if (!eng->has_bg) /* 图片缺失保留登记名供回写 */
            snprintf(eng->bg_name, sizeof(eng->bg_name), "%s",
                     layer_name[0]);
        eng->bg_src_x = layer_rect[0][0];
        eng->bg_src_y = layer_rect[0][1];
        eng->bg_dst_x = layer_rect[0][2];
        eng->bg_dst_y = layer_rect[0][3];
    } else {
        ogs2_image_free(&eng->bg);
        eng->has_bg = 0;
        eng->bg_name[0] = 0;
        eng->bg_dst_x = eng->bg_dst_y = eng->bg_src_x = eng->bg_src_y = 0;
    }
    if (layer_name[1][0]) {
        set_image(eng, &eng->chara, &eng->has_chara, eng->chara_name,
                  (const uint8_t *)layer_name[1], strlen(layer_name[1]));
        if (!eng->has_chara)
            snprintf(eng->chara_name, sizeof(eng->chara_name), "%s",
                     layer_name[1]);
        eng->chara_visible = eng->has_chara;
    } else {
        ogs2_image_free(&eng->chara);
        eng->has_chara = 0;
        eng->chara_name[0] = 0;
        eng->chara_visible = 0;
    }
    {
        int si;
        for (si = 0; si < 8; si++) {
            ogs2_image_free(&eng->sprites[si].img);
            ogs2_image_free(&eng->sprites[si].disp);
            eng->sprites[si].has_disp = 0;
            eng->sprites[si].has = 0;
            eng->sprites[si].visible = 0;
            eng->sprites[si].alpha = 255;
            eng->sprites[si].blur = 0;
            eng->sprites[si].dst_x = eng->sprites[si].dst_y = 0;
            eng->sprites[si].src_x = eng->sprites[si].src_y = 0;
        }
    }
    eng->slot2_name[0] = 0;
    if (layer_name[2][0]) {
        /* FUN_0040f650 slot2 只加载 surface 不绘制 */
        set_image(eng, &eng->sprites[2].img, &eng->sprites[2].has,
                  eng->slot2_name, (const uint8_t *)layer_name[2],
                  strlen(layer_name[2]));
        if (!eng->sprites[2].has)
            snprintf(eng->slot2_name, sizeof(eng->slot2_name),
                     "%s", layer_name[2]);
        eng->sprites[2].visible = 0;
        eng->sprites[2].alpha = 255; eng->sprites[2].blur = 0;
        eng->sprites[2].src_x = layer_rect[2][0];
        eng->sprites[2].src_y = layer_rect[2][1];
        eng->sprites[2].dst_x = layer_rect[2][2];
        eng->sprites[2].dst_y = layer_rect[2][3];
    }
    if (layer_name[3][0]) {
        set_image(eng, &eng->overlay, &eng->has_overlay, eng->overlay_name,
                  (const uint8_t *)layer_name[3], strlen(layer_name[3]));
        if (eng->has_overlay)
            ogs2_image_add_edge_alpha(&eng->overlay);
        if (!eng->has_overlay)
            snprintf(eng->overlay_name, sizeof(eng->overlay_name), "%s",
                     layer_name[3]);
        eng->overlay_x = layer_rect[3][2];
        eng->overlay_y = layer_rect[3][3];
    } else {
        ogs2_image_free(&eng->overlay);
        eng->has_overlay = 0;
        eng->overlay_name[0] = 0;
        eng->overlay_x = eng->overlay_y = 0;
    }
    eng->slot4_name[0] = 0;
    if (layer_name[4][0]) {
        /* slot4 第二脸图：加载+显示（40f650 FUN_004154b0） */
        set_image(eng, &eng->sprites[4].img, &eng->sprites[4].has,
                  eng->slot4_name, (const uint8_t *)layer_name[4],
                  strlen(layer_name[4]));
        if (!eng->sprites[4].has)
            snprintf(eng->slot4_name, sizeof(eng->slot4_name),
                     "%s", layer_name[4]);
        eng->sprites[4].visible = eng->sprites[4].has;
        eng->sprites[4].alpha = 255; eng->sprites[4].blur = 0;
        eng->sprites[4].src_x = layer_rect[4][0];
        eng->sprites[4].src_y = layer_rect[4][1];
        eng->sprites[4].dst_x = layer_rect[4][2];
        eng->sprites[4].dst_y = layer_rect[4][3];
    }
    if (layer_name[5][0]) {
        set_image(eng, &eng->mask, &eng->has_mask, eng->mask_name,
                  (const uint8_t *)layer_name[5], strlen(layer_name[5]));
        if (!eng->has_mask)
            snprintf(eng->mask_name, sizeof(eng->mask_name), "%s",
                     layer_name[5]);
    } else {
        ogs2_image_free(&eng->mask);
        eng->has_mask = 0;
        eng->mask_name[0] = 0;
    }
    if (eng->has_bg) {
        surface_sync(eng, 0, &eng->bg);
        eng->sprites[0].dst_x = eng->bg_dst_x;
        eng->sprites[0].dst_y = eng->bg_dst_y;
        eng->sprites[0].src_x = eng->bg_src_x;
        eng->sprites[0].src_y = eng->bg_src_y;
    }
    if (eng->has_chara) surface_sync(eng, 1, &eng->chara);
    if (eng->has_overlay) {
        surface_sync(eng, 3, &eng->overlay);
        eng->sprites[3].dst_x = eng->overlay_x;
        eng->sprites[3].dst_y = eng->overlay_y;
        eng->sprites[3].src_x = layer_rect[3][0];
        eng->sprites[3].src_y = layer_rect[3][1];
    }
    if (eng->has_mask) surface_sync(eng, 5, &eng->mask);
    eng->has_menu_atlas = 0;
    eng->menu_atlas_name[0] = 0;
    ogs2_image_free(&eng->menu_atlas);

    /* 音频恢复：BGM/SE 名非空且 loop!=0 且 !(flags&0x1000) 才恢复，
       语音不恢复（原版）。登记表同步恢复供再次存档。 */
    {
        int kind, ci, counts[3] = {2, 5, 5};
        for (kind = 0; kind < 3; kind++)
            for (ci = 0; ci < counts[kind]; ci++) {
                /* 名空槽的 loop/vol/pan/loopPoint 亦登记供回写
                   （真实档 BGM0 名空而 loop=1） */
                snprintf(eng->audio_name[kind][ci],
                         sizeof(eng->audio_name[kind][ci]), "%s",
                         audio_name[kind][ci]);
                eng->audio_loop[kind][ci] = audio_loop[kind][ci];
                eng->audio_vol[kind][ci] = audio_vol[kind][ci];
                eng->audio_pan[kind][ci] = audio_pan[kind][ci];
                eng->audio_loop_point[kind][ci] = audio_lp[kind][ci];
                if (audio_name[kind][ci][0] &&
                    kind != OGS2_AUDIO_VOICE && audio_loop[kind][ci] &&
                    !(audio_flags[kind][ci] & 0x1000u))
                    play_audio_chan(eng, (ogs2_audio_kind)kind, ci,
                                    (const uint8_t *)audio_name[kind][ci],
                                    strlen(audio_name[kind][ci]), 1,
                                    audio_vol[kind][ci],
                                    audio_pan[kind][ci], audio_lp[kind][ci]);
            }
    }
    ogs2_engine_apply_volume(eng);

    /* 对话框：以 backlog 末条为当前 MSG 等待点按（原版窗口状态布局
       未知；ip 已在 MSG 之后，点按推进下一条）。无 backlog 则直接
       由 update 推进 VM。 */
    if (eng->backlog_count > 0) {
        int bi = (eng->backlog_next + 199) % 200;
        size_t blen = strlen(eng->backlog[bi].text);
        free(eng->msg_copy);
        eng->msg_copy = (uint8_t *)malloc(blen + 1);
        if (eng->msg_copy) {
            memcpy(eng->msg_copy, eng->backlog[bi].text, blen);
            eng->msg_copy_len = blen;
            ogs2_textbox_set(&eng->box, eng->msg_copy, eng->msg_copy_len,
                             eng->settings.encoding);
            eng->msg_opcode = 103;
            msg_recompute_total(eng);
            eng->box.shown_chars = eng->box.total_chars;
            msg_page_setup(eng);
            while (!msg_page_is_last(eng) &&
                   eng->box.shown_chars > eng->msg_page_end) {
                eng->msg_page_start = eng->msg_page_end;
                eng->msg_page_end = msg_page_compute(eng, eng->msg_page_start);
            }
            eng->box.base_chars = eng->box.shown_chars;
            eng->box.visible = 1;
            eng->window_visible = 1;
            eng->waiting_msg = 1;
        }
    } else {
        free(eng->msg_copy); eng->msg_copy = NULL; eng->msg_copy_len = 0;
        ogs2_textbox_clear(&eng->box);
        eng->box.visible = 0;
        eng->window_visible = 0;
    }
    set_status(eng, "running");
    eng->frame_dirty = 1;
    err = OGS2_OK;
done:
    free(tmpl);
    free(vs_plain);
    free(bl_plain);
    free(v);
    free(frames);
    return err;
}

ogs2_err ogs2_engine_save(ogs2_engine *eng, uint8_t *buf, size_t cap,
                          size_t *out_size)
{
    if (!eng || !out_size)
        return OGS2_ERR_INVAL;
    if (eng->cg_cheat_active) {
        ogs2_err err;
        int i;
        cg_cheat_restore(eng);
        err = orig_data_save(eng, buf, cap, out_size);
        eng->cg_cheat_active = 1;
        ogs2_vm_set_var(eng->vm, 8, 2566, 1);
        for (i = 0; i < 165; i++)
            ogs2_vm_set_var(eng->vm, 8, 3000 + i, 1);
        return err;
    }
    return orig_data_save(eng, buf, cap, out_size);
}

ogs2_err ogs2_engine_load(ogs2_engine *eng, const uint8_t *buf, size_t size)
{
    if (!eng || !buf)
        return OGS2_ERR_INVAL;
    if (size >= 8 && (memcmp(buf, "OGS2ENG3", 8) == 0 ||
                      memcmp(buf, "OGS2ENG2", 8) == 0 ||
                      memcmp(buf, "OGS2ENG1", 8) == 0)) {
        ogs2_err err = engine_load_legacy(eng, buf, size);
        if (err == OGS2_OK) { /* 迁移回写不带原版结构体模板 */
            free(eng->data_struct);
            eng->data_struct = NULL;
        }
        return err;
    }
    return orig_data_load(eng, buf, size);
}

/* ----- SAVE/MSRF.DAT 已读 bitset（格式层） -----
   头 u32 条目数 + u32 8；条目 24B：char16 脚本名 + u32 bitset 长
   + u32 偏移（相对 bitset 区首）；其后各条目 bitset 拼接。
   真实档确证（261 条，引擎版 ogs2_engine_msrf_* 与格式层同布局）。 */


ogs2_err ogs2_msrf_encode(const ogs2_msrf_entry *entries,
                                 uint32_t count, uint8_t *buf, size_t cap,
                                 size_t *out_size)
{
    size_t total = 8 + (size_t)count * 24;
    size_t off;
    uint32_t i;
    if (!out_size || (count && !entries))
        return OGS2_ERR_INVAL;
    for (i = 0; i < count; i++)
        total += entries[i].bits_len;
    *out_size = total;
    if (!buf)
        return OGS2_OK;
    if (cap < total)
        return OGS2_ERR_RANGE;
    orig_wr32(buf, count);
    orig_wr32(buf + 4, 8); /* 原版头第二字恒 8 */
    off = 0; /* 条目偏移相对 bitset 区首 */
    for (i = 0; i < count; i++) {
        uint8_t *e = buf + 8 + i * 24;
        orig_put_name(e, 16, entries[i].name);
        orig_wr32(e + 16, entries[i].bits_len);
        orig_wr32(e + 20, (uint32_t)off);
        if (entries[i].bits_len)
            memcpy(buf + 8 + (size_t)count * 24 + off, entries[i].bits,
                   entries[i].bits_len);
        off += entries[i].bits_len;
    }
    return OGS2_OK;
}

ogs2_err ogs2_msrf_decode(const uint8_t *buf, size_t size,
                                 ogs2_msrf_entry *entries, uint32_t cap,
                                 uint32_t *out_count)
{
    uint32_t count, i;
    if (!buf || !out_count || size < 8)
        return OGS2_ERR_FORMAT;
    count = orig_rd32(buf);
    if (8 + (uint64_t)count * 24 > size)
        return OGS2_ERR_TRUNCATED;
    *out_count = count;
    if (!entries)
        return OGS2_OK;
    if (cap < count)
        return OGS2_ERR_RANGE;
    for (i = 0; i < count; i++) {
        const uint8_t *e = buf + 8 + i * 24;
        uint32_t len = orig_rd32(e + 16);
        uint32_t off = orig_rd32(e + 20);
        size_t bits_base = 8 + (size_t)count * 24;
        if ((uint64_t)bits_base + off + len > size)
            return OGS2_ERR_TRUNCATED;
        orig_get_name(e, 16, entries[i].name, sizeof(entries[i].name));
        entries[i].bits = buf + bits_base + off;
        entries[i].bits_len = len;
    }
    return OGS2_OK;
}
