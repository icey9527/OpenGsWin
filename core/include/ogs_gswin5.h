#ifndef OGS_GSWIN5_H
#define OGS_GSWIN5_H

#include "opengswin2.h"
#include "ogs2_render.h"
#include "ogs2_text.h"

/* 后端 attach（core/gswin5/backend.c）：脚本包+入口脚本（ini 指定）。 */
ogs2_err ogs5_backend_attach(void *impl, const uint8_t *pak_data,
                             size_t pak_size, const char *entry_script);
/* 资源包（图/音 DataPack5，可多次调用，后加优先；data 由调用方持有）。
   脚本包本身也自动作为资源查找的最后一档。 */
ogs2_err ogs5_backend_add_pak(void *impl, const uint8_t *pak_data,
                              size_t pak_size);
/* 壳层多包启动：datas/sizes 按低->高优先（资源根顺序，根内文件
   名序）。含入口脚本的包里取最高优先者作脚本包，其余作资源包
   按序追加（资源上限内保留高优先者）；无包含入口返回
   OGS2_ERR_RANGE 且不启动。script_index 非 NULL 时回填脚本包
   下标（失败为 -1）。data 由调用方持有。 */
ogs2_err ogs5_backend_attach_paks(void *impl,
                                  const uint8_t *const *datas,
                                  const size_t *sizes, int count,
                                  const char *entry_script,
                                  int *script_index);
/* 壳层主音量百分比 0..100（脚本 CFG 音量在其下叠加）。 */
void ogs5_backend_set_volume(void *impl, int percent);
/* 字形图集（调用方持有，可为 NULL=占位方块）与文本编码
   （ogs2_text_encoding；外传中文版为 CP936，由 ini/壳层指定）。 */
void ogs5_backend_set_atlas(void *impl, const ogs2_atlas *atlas);
void ogs5_backend_set_encoding(void *impl, int encoding);
/* 音频拉取：44100Hz 16-bit 立体声，frames 帧写入 out（2*frames 个）。 */
void ogs5_backend_audio_render(void *impl, int16_t *out, size_t frames);
/* 存读回调（壳层落盘用）：is_load=0 存档、1 读档、2 探测
   槽位文件是否存在（LOAD_RUN 填 var4[20+k] 启用判定，
   返回 1=有档），slot 为槽号。
   SAVE_SLOT 时后端先做进程内快照再回调，壳层在回调里调
   ogs5_backend_save_bytes 取 data%03d.sav 字节落盘；
   LOAD_SLOT 时先回调，壳层读文件调 ogs5_backend_load_bytes
   填回快照槽，后端随后恢复。无回调时快照仍可进程内存/读。 */
typedef int (*ogs5_save_cb)(void *user, int slot, int is_load);
void ogs5_backend_set_save_cb(void *impl, ogs5_save_cb cb, void *user);
/* 快照槽 -> 原版 data%03d.sav 容器字节（8 段/段大小/LZSS+加密
   与原版一致；段3=var4、段4=str40 与原版同布局，段0 首 128B
   为当前脚本名同原版，其后为移植状态标记段，见 docs/gswin5.md。
   out 由调用方 free。槽无快照返回 OGS2_ERR_RANGE。 */
ogs2_err ogs5_backend_save_bytes(void *impl, int slot,
                                 uint8_t **out, size_t *out_size);
/* data%03d.sav 字节 -> 快照槽（不立即恢复，LOAD_SLOT 随后恢复；
   快存快读壳层可直接调 ogs5_backend_snapshot_load）。
   带移植标记的档完整恢复；原版 PC 档无标记时部分恢复
   （var4/str40 + 段0 脚本名从头执行），state.last_load_partial=1。 */
ogs2_err ogs5_backend_load_bytes(void *impl, int slot,
                                 const uint8_t *data, size_t size);
int ogs5_backend_snapshot_load(void *impl, int slot);
/* 系统文件落盘/读回（壳层 SAVE/ 目录）：SysFlag.dat
   （var2+str20，296000B 明文同原版）、SysEnv.dat（config）、
   SysMsgFlag.dat（已读 bitset）。bytes 的 out 由调用方 free；
   load 失败不改当前状态。 */
ogs2_err ogs5_backend_sysflag_bytes(void *impl, uint8_t **out,
                                    size_t *out_size);
ogs2_err ogs5_backend_sysflag_load(void *impl, const uint8_t *data,
                                   size_t size);
ogs2_err ogs5_backend_sysenv_bytes(void *impl, uint8_t **out,
                                   size_t *out_size);
ogs2_err ogs5_backend_sysenv_load(void *impl, const uint8_t *data,
                                  size_t size);
ogs2_err ogs5_backend_msgflag_bytes(void *impl, uint8_t **out,
                                    size_t *out_size);
ogs2_err ogs5_backend_msgflag_load(void *impl, const uint8_t *data,
                                   size_t size);
/* 回想条目文本（index 0=最新页第一条，与后端渲染同几何：
   每页 5 条，y=56+k*102）。无图集壳层（PSV TTF 叠字）用。
   成功返回 1 并填 text/voice（可为 NULL 缓冲跳过）。 */
int ogs5_backend_backlog_entry(void *impl, int index,
                               char *text, size_t text_cap,
                               char *voice, size_t voice_cap);
/* 选择肢文本（SEL 等待中 index 项）；成功返回 1。 */
int ogs5_backend_sel_text(void *impl, int index, char *text,
                          size_t text_cap);
/* 按住快进（Ctrl）：与 command 9 的 skip 开关叠加，松开即停。 */
void ogs5_backend_set_ctrl_skip(void *impl, int on);

typedef enum ogs5_wait_kind {
    OGS5_WAIT_NONE = 0, OGS5_WAIT_MSG, OGS5_WAIT_TIMER, OGS5_WAIT_KEY,
    OGS5_WAIT_MENU, OGS5_WAIT_SEL, OGS5_WAIT_SE, OGS5_WAIT_STAFF
} ogs5_wait_kind;
typedef struct ogs5_backend_state {
    int wait_kind;          /* ogs5_wait_kind */
    int done;
    int menu_buttons;       /* 当前菜单按钮数 */
    int sel_items;          /* 当前选择肢数 */
    int sel_hover;          /* SEL 光标，-1 无 */
    int msg_id;             /* 最近 MSG/MSG_V 的 id，无为 -1 */
    char scene[128];        /* 最近 SCENE 标题 */
    char msg_text[512];     /* 最近 MSG 原文（GBK 字节） */
    uint64_t events;        /* 已处理事件数 */
    uint64_t missing_res;   /* 资源包中找不到的图/音次数 */
    uint64_t unknown_ops;   /* 未命名 opcode 次数 */
    int last_save_slot;     /* 最近 SAVE_SLOT/LOAD_SLOT 槽号，无为 -1 */
    int backlog_active;     /* 回想界面打开中 */
    int backlog_count;      /* 回想条目数 */
    int auto_mode;          /* 自动播放开 */
    int skip_mode;          /* 快进开（含 Ctrl 按住） */
    int last_load_partial;  /* 最近读档为原版 PC 档部分恢复 */
} ogs5_backend_state;
void ogs5_backend_get_state(void *impl, ogs5_backend_state *out);
/* opcode 元信息（99 个已命名）：category 见 ogs5_op_category。 */
typedef enum ogs5_op_category {
    OGS5_CAT_SYSTEM = 0, OGS5_CAT_SPRITE, OGS5_CAT_MSG, OGS5_CAT_FLOW,
    OGS5_CAT_AUDIO, OGS5_CAT_MENU, OGS5_CAT_UI
} ogs5_op_category;
typedef struct ogs5_op_info {
    uint16_t opcode;
    const char *name;
    int category;
    int wait; /* 1=执行后阻塞等待（时间/输入/声音） */
} ogs5_op_info;
const ogs5_op_info *ogs5_opcode_info(uint16_t opcode);
const ogs5_op_info *ogs5_opcode_table(size_t *count);

#ifdef __cplusplus
extern "C" {
#endif

/* GsWin5（外传《コゲとリリスのナハトムジーク》）具体实现接口。
   格式出处：yami gswin5 分支工具（scw5.py / GswPak）与 opcode5
   分支伪 C（LILITH.EXE 调度器 0x41D1B5、update 0x41BF08、
   DataPack5 loader 0x4320E0），并经 Ghidra 全量反编译核对。
   通用算法（LZSS、RGB565 渲染、音频、文本）复用 core/common 规划
   下的现有实现；本头只暴露 GsWin5 专属的包/脚本/图片/VM。 */

/* ---- DataPack5 ----
   头 0x48：magic "DataPack5"@0、GameId@0x10（"LILITH"）、
   version 0x00050001@0x30、索引压缩长@0x34、条目数@0x3C、
   数据区偏移@0x40、索引偏移@0x44（原版索引在数据区末尾，
   工具封包亦可放尾部；两种布局都按字段读）。
   压缩长为 0 时直存，否则按 @0x38 低字节还原后 LZSS；5.x 每条 0x68，旧版 0x48：名 0x40、
   相对偏移@0x40、大小@0x44，其余字段原版保留（本实现忽略）。
   data 由调用方持有，pak 只持有解压后的索引。 */
typedef struct ogs5_pak {
    const uint8_t *data;
    size_t size;
    uint32_t count;
    uint32_t data_off;
    uint32_t index_stride;
    uint8_t *index;
    char game_id[17];
} ogs5_pak;

typedef struct ogs5_pak_entry {
    char name[65];
    const uint8_t *data;
    size_t size;
} ogs5_pak_entry;

ogs2_err ogs5_pak_open(const uint8_t *data, size_t size, ogs5_pak *pak);
void ogs5_pak_close(ogs5_pak *pak);
ogs2_err ogs5_pak_entry_at(const ogs5_pak *pak, uint32_t index,
                           ogs5_pak_entry *entry);
/* 按名查找（ASCII 大小写不敏感），找不到返回 OGS2_ERR_RANGE。 */
ogs2_err ogs5_pak_find(const ogs5_pak *pak, const char *name,
                       ogs5_pak_entry *entry);

/* ---- Scw5.x ----
   头 0x1C8：magic "Scw5.x"@0、version 0x05000000@0x10、
   压缩标志@0x14（0xFFFFFFFF=压缩）、raw 长@0x18、压缩长@0x1C、
   u1@0x20、指令数@0x24、字符串数@0x28、标签数@0x2C、
   opcode 区长@0x30、字符串区1长@0x34、字符串区2长@0x38、
   desc@0xC8（0x100 字节）。
   载荷均先 XOR（byte[i]^=i&0xFF），仅压缩时再 LZSS；还原后依次：
   指令表（每项 8B：偏移/大小）、字符串表（8B：偏移/长度含 NUL）、
   标签表（8B：名偏移/指令偏移）、opcode 区、字符串区1、区2。
   指令：opcode u16@0、大小 u16@2、保留@4、序号 u16@6、
   扩展头 4*u32@8、体@24。参数为 token 流：每参 0xFF00+计数 u16，
   后跟计数个 (kind u32, val i32)；省略参为 0xFFF0,0。
   IF/ELIF/ELSE 体首 16B 为控制头（自身序号/嵌套层/下一分支序号/0）。
   token kind：1=整数、0x10=字符串索引、0x100=标签（字符串索引），
   其余 kind 为表达式节点（见 docs/gswin5.md 普查与伪 C 核对）。 */
typedef struct ogs5_scw {
    uint8_t *raw; /* 解压后载荷，持有 */
    size_t raw_size;
    uint32_t inst_count;
    uint32_t str_count;
    uint32_t label_count;
    const uint8_t *inst_table;
    const uint8_t *str_table;
    const uint8_t *label_table;
    const uint8_t *opc;
    size_t opc_size;
    const uint8_t *str1;
    size_t str1_size;
    const uint8_t *str2;
    size_t str2_size;
    char desc[0x101];
} ogs5_scw;

ogs2_err ogs5_scw_load(const uint8_t *data, size_t size, ogs5_scw *scw);
void ogs5_scw_free(ogs5_scw *scw);
/* 字符串 i（NUL 结尾，指向 scw 内部）；越界返回 NULL。 */
const char *ogs5_scw_str(const ogs5_scw *scw, uint32_t index);
/* 标签名 -> 指令序号；找不到返回 -1。 */
int ogs5_scw_label(const ogs5_scw *scw, const char *name);

typedef struct ogs5_token {
    uint32_t kind;
    int32_t val;
} ogs5_token;

#define OGS5_MAX_ARGS 32
#define OGS5_MAX_TOKENS 64

typedef struct ogs5_inst {
    uint16_t opcode;
    uint32_t index;      /* 指令序号 */
    uint32_t hdr_extra[4];
    int ctrl[4];         /* IF/ELIF/ELSE 控制头，其余全 0 */
    int arg_count;
    int arg_omitted[OGS5_MAX_ARGS]; /* 1=省略参（0xFFF0） */
    int arg_tok_count[OGS5_MAX_ARGS];
    ogs5_token args[OGS5_MAX_ARGS][OGS5_MAX_TOKENS];
} ogs5_inst;

/* 解码第 index 条指令；参数超上限返回 OGS2_ERR_RANGE。 */
ogs2_err ogs5_scw_inst(const ogs5_scw *scw, uint32_t index, ogs5_inst *inst);
const char *ogs5_opcode_name(uint16_t opcode); /* 未命名返回 NULL */

/* ---- IMG5 ----
   头 0x74 无 magic：@0 标志（工具写 0x40000）、压缩长@4、raw 长@8、
   数据偏移@0xC（=0x74）、宽@0x14、高@0x18、bpp@0x1C（8/24/32）。
   载荷 LZSS（压缩长为 0 时未压缩）；8bpp 调色板 1024B BGRA+索引，
   24bpp BGR，32bpp BGRA。解码结果同 ogs2_image（RGB565+alpha 平面，
   alpha 约定同 GsWin2：8bpp 调色板第4字节丢弃、24bpp 无 alpha、
   32bpp 原样、全零=无 alpha 信息）。 */
int ogs5_img_is(const uint8_t *data, size_t size);
ogs2_err ogs5_img_decode(const uint8_t *data, size_t size, ogs2_image *img);


/* ---- 存档（data%03d.sav / SysFlag.dat）----
   载荷 = 经典 LZSS（同包/脚本）后加密：buf[i] ^= (i&0xFF) & key，
   key=rand()&0xFF 存头 0x28（FUN_00430940；写 FUN_0040d63c、
   读 FUN_0040dc11，SysFlag 写 FUN_0040d4e6/读 FUN_0040d380）。
   data 头 0x40+段数*4+0x1C0：magic "LILITH LocalData"@0、
   段数@0x20、key@0x28、原始长@0x2C、压缩长@0x30、段大小表@0x40、
   其后标志/时间/标题（GBK）原样保留回写。段序（FUN_00424719）：
   脚本状态 17412 / 10080 / 图层 808120 / kind4 变量 40000 /
   kind0x40 字符串 256000 / 150532 / 调用栈（可变）/ 2176。
   SysFlag 头 0x40：magic "LILITH SysData"、key@0x28、原始长@0x2C、
   压缩长@0x30、头长@0x34。SysEnv.dat/SysMsgFlag.dat 无压缩。 */
#define OGS5_SAVE_MAX_SEG 16
typedef struct ogs5_save {
    uint32_t seg_count;
    uint32_t seg_sizes[OGS5_SAVE_MAX_SEG];
    uint8_t key;
    uint8_t *header;     /* 持有，含标题/时间，回写原样保留 */
    size_t header_len;
    uint8_t *plain;      /* 解密解压后全部段拼接，持有 */
    size_t plain_len;
} ogs5_save;

void ogs5_save_crypt(uint8_t *buf, size_t len, uint8_t key);
ogs2_err ogs5_save_parse(const uint8_t *data, size_t size, ogs5_save *save);
const uint8_t *ogs5_save_segment(const ogs5_save *save, uint32_t index,
                                 size_t *out_len);
/* 以给定 key 重压加密写回（同 key 与原文件逐字节一致）；
   out_data 由调用方 free。 */
ogs2_err ogs5_save_build(const ogs5_save *save, uint8_t key,
                         uint8_t **out_data, size_t *out_size);
void ogs5_save_free(ogs5_save *save);
ogs2_err ogs5_sysflag_parse(const uint8_t *data, size_t size,
                            uint8_t **out_plain, size_t *out_len,
                            uint8_t header_out[0x40]);
ogs2_err ogs5_sysflag_build(const uint8_t header[0x40],
                            const uint8_t *plain, size_t plain_len,
                            uint8_t key, uint8_t **out_data,
                            size_t *out_size);

/* ---- SysEnv.dat（设置，无压缩；读 FUN_0040cdd4 / 写 FUN_0040d2eb /
   默认 FUN_0040d1bd）----
   头 0x40：magic "LILITH SysData"@0、配置项数 47@0x20、字体表长
   0x4000@0x24；其后 47 个 i32 配置（0x40..0xFB）+ 字体名表
   128 槽 x128B（0xFC..0x40FB），总长 16636。原版读时只查项数
   ==47，不查 magic；不符则用默认配置（字体名默认 5 个由
   FUN_0040dedf 填，字符串不在伪C，此处清零由壳层填）。 */
#define OGS5_SYSENV_CONFIG 47
#define OGS5_SYSENV_FONTS 0x4000
#define OGS5_SYSENV_SIZE (0x40 + OGS5_SYSENV_CONFIG * 4 + OGS5_SYSENV_FONTS)
typedef struct ogs5_sysenv {
    uint8_t header[0x40]; /* 原样保留回写（magic/项数/表长重算） */
    int32_t config[OGS5_SYSENV_CONFIG];
    uint8_t fonts[OGS5_SYSENV_FONTS];
} ogs5_sysenv;
void ogs5_sysenv_defaults(ogs5_sysenv *env);
/* 项数不符/文件过短：env 置默认并返回 OGS2_OK（原版行为）；
   defaulted 非 NULL 时回填是否用了默认。 */
ogs2_err ogs5_sysenv_parse(const uint8_t *data, size_t size,
                           ogs5_sysenv *env, int *defaulted);
ogs2_err ogs5_sysenv_build(const ogs5_sysenv *env, uint8_t *out,
                           size_t cap, size_t *out_size);

/* ---- SysMsgFlag.dat（已读分表，无压缩；写 FUN_0041721f /
   读 FUN_00417444）----
   头 0x18：char16 "MsgReadFlag" + u32 记录数 + u32 0；记录
   {char32 脚本名, u32 bitset 字节长}；其后各 bitset 拼接
   （尾随 u32 是 bitset 长，样本全 0=尚无已读数据）。 */
typedef struct ogs5_msgflag_entry {
    char name[33];
    uint32_t bits_len;
    const uint8_t *bits; /* parse 时指向输入缓冲；build 时指向调用方 */
} ogs5_msgflag_entry;
ogs2_err ogs5_msgflag_parse(const uint8_t *data, size_t size,
                            ogs5_msgflag_entry *entries, uint32_t cap,
                            uint32_t *out_count);
ogs2_err ogs5_msgflag_build(const ogs5_msgflag_entry *entries,
                            uint32_t count, uint8_t *out, size_t cap,
                            size_t *out_size);

/* ---- VM ----
   变量（CScVariantAnalyzer 0x44FEE0/0x450150/0x4501A0/0x450200）：
   kind2 / kind4 各 int[10000]，kind0x20 / kind0x40 各字符串[500][512]。
   参数求值是逆波兰栈（FUN_004506A0/FUN_00450BC0）：kind1 推整数、
   kind2/4/0x20/0x40 把栈顶索引转变量引用、kind0x10 推字符串、
   kind0x100 推标签字符串、kind0x1000 运算符（20+ 21- 22一元- 23*
   24/ 25| 26& 27^ 39= 43% 44~ 45< 46<= 47> 48>= 49!= 50==
   51>> 52<< 53+= 54-= 55*= 56/= 57>>= 58<<= 59&= 60|= 61^=
   62&& 63||，除零/取模零原版跳过不写）。
   流程：GOTO_LBL 压栈调用子脚本、CALL_SCR 不压栈替换当前脚本
   （普查+伪 C 确证，与名字直觉相反）、RET_SCR 弹栈、
   RET_MAIN/RET_RESET 清栈。入口脚本由 ini/壳层指定，不硬编码。 */
#define OGS5_VAR_COUNT 10000
#define OGS5_STR_COUNT 500
#define OGS5_STR_SIZE 512
#define OGS5_CALL_MAX 16 /* 当前帧+原版最多15层压栈(FUN_00419abf) */
#define OGS5_SEL_MAX 32

typedef struct ogs5_value {
    int type;        /* 0=无 1=int 2=字符串 3=标签 */
    int32_t i;
    const char *s;   /* 指向脚本字符串表或变量字符串 */
    int var_kind;    /* 变量引用 kind（2/4/0x20/0x40），否则 0 */
    int var_index;
    char buf[OGS5_STR_SIZE]; /* 字符串拼接结果自有缓冲，s 可指向此 */
} ogs5_value;

typedef struct ogs5_event {
    uint16_t opcode;
    const char *name;          /* 未命名为 NULL */
    char script[65];
    uint32_t inst_index;
    int arg_count;
    int arg_omitted[OGS5_MAX_ARGS];
    ogs5_value args[OGS5_MAX_ARGS];
    int wait;                  /* 1=需壳层等待（MSG/WAIT/选择/菜单等） */
} ogs5_event;

typedef struct ogs5_if_state {
    uint8_t depth;
    uint8_t taken[31];
} ogs5_if_state;

typedef struct ogs5_frame {
    char script[65];
    ogs5_scw scw;
    uint32_t ip;
    ogs5_if_state caller_if;
} ogs5_frame;

typedef struct ogs5_vm {
    const ogs5_pak *pak;       /* 脚本包，调用方持有 */
    ogs5_frame frames[OGS5_CALL_MAX];
    int depth;
    int32_t var2[OGS5_VAR_COUNT];
    int32_t var4[OGS5_VAR_COUNT];
    char *str20;               /* 500*512，calloc */
    char *str40;
    int done;
    uint64_t steps;
    uint64_t stub_count;       /* 以事件抛给壳层的 opcode 计数 */
    /* 选择肢收集（SEL_START..SEL_END） */
    int sel_active;
    int sel_count;
    char sel_text[OGS5_SEL_MAX][128];
    char sel_label[OGS5_SEL_MAX][128];
    int sel_waiting;
    char scene[128];           /* 最近 SCENE 标题 */
    char entry[65];            /* ENTRY_SCR 登记的入口脚本 */
    int if_stack[32];          /* IF 分支已执行标志栈（原版上限31） */
    int if_depth;
    uint64_t missing_scripts;  /* GOTO_LBL/CALL_SCR 目标缺失次数（容忍跳过） */
    int reset_pending;         /* ENTRY/RET_RESET 后后端 reset_all 待执行 */
} ogs5_vm;

ogs2_err ogs5_vm_init(ogs5_vm *vm, const ogs5_pak *pak);
void ogs5_vm_free(ogs5_vm *vm);
/* 载入入口脚本（名字由 ini/壳层给）；清调用栈。 */
ogs2_err ogs5_vm_start(ogs5_vm *vm, const char *entry_script);
/* 执行一步：流程类内部处理，其余以事件返回（wait 标记需等待类）。
   返回 OGS2_OK 且 ev->opcode!=0 为事件；opcode=0 时 done 表示结束，
   否则为连续 4096 条内部指令后让出本帧，下次调用从当前 IP 继续。 */
ogs2_err ogs5_vm_step(ogs5_vm *vm, ogs5_event *ev);
/* 选择肢等待时选第 index 项跳标签。 */
ogs2_err ogs5_vm_choose(ogs5_vm *vm, int index);
/* 压栈调用子脚本（引擎 UI 用：TITLE_OPT/SAVE_DRAW 等）；缺失返回错误。 */
ogs2_err ogs5_vm_push_script(ogs5_vm *vm, const char *script);
/* 当前脚本内跳标签（菜单 ONKEY/CANCEL 用）。 */
ogs2_err ogs5_vm_jump_label(ogs5_vm *vm, const char *label);
/* 弹栈返回调用方脚本（CFG_LAYER 606 系统画面结束用）；
   depth<=1 时不弹根帧，返回 OGS2_ERR_RANGE。 */
ogs2_err ogs5_vm_pop_script(ogs5_vm *vm);
/* 求值一个参数（供测试/壳层）；省略参返回 type=0。 */
ogs2_err ogs5_vm_eval(ogs5_vm *vm, const ogs5_scw *scw,
                      const ogs5_inst *inst, int arg, ogs5_value *out);

#ifdef __cplusplus
}
#endif
#endif
