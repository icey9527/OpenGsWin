#ifndef OGS2_VM_H
#define OGS2_VM_H

#include "ogs2_scw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* SCW 脚本虚拟机。字符串一律按原始字节保存（CP932/CP936/UTF-8 由
   ogs2_settings.encoding 决定解码层如何解释），VM 不假设定长编码。
   资源名无扩展名：脚本名、语音名都按原样交给宿主精确查找，
   类型由 magic 嗅探或 opcode 上下文判定，不按扩展名推断。 */

typedef struct ogs2_vm ogs2_vm;

typedef enum ogs2_vm_status {
    OGS2_VM_OK = 0,    /* 执行了一条普通指令 */
    OGS2_VM_EVENT,     /* MSG/WAIT 类指令，事件在 ogs2_vm_event 里 */
    OGS2_VM_STUB,      /* 未实现 opcode 已打桩跳过（有计数，不静默） */
    OGS2_VM_CHOICE,    /* SEL_END，等待 ogs2_vm_choose */
    OGS2_VM_DONE,      /* END 或 RET_SCR 栈空 */
    OGS2_VM_ERROR      /* ogs2_vm_last_error 给出原因 */
} ogs2_vm_status;

typedef struct ogs2_vm_event {
    uint32_t opcode;
    int32_t arg;            /* WAIT 毫秒数等，无参数为 -1 */
    const uint8_t *text;    /* MSG 正文 / 脚本名 / 标签名，原始字节 */
    size_t text_len;
    const uint8_t *aux;     /* MSG 语音名（无扩展名），无则 NULL */
    size_t aux_len;
    /* 打桩 opcode 的已求值参数：首个字符串参数进 text（如 BG/CHARA 资源名、
       MENU_BTN 标签），第二个进 aux（MENU_BTN 说明文），
       整数参数按序进 args（字符串参数位置填 0）。 */
    int32_t args[32];
    uint8_t text_buf[512];
    uint8_t aux_buf[512];
    uint32_t arg_count;
    /* 参数存在位图：脚本省略的参数（节点数 -1）对应位为 0，args 填 0。
       宿主必须用它区分「省略」与「显式 0」——如 CHARA visible 省略
       表示默认显示，读成 0 会让立绘全消失（真机 bug 根因）。 */
    uint32_t arg_present;
    int32_t text_index;     /* MSG 正文字符串索引（已读 bitset 用），其余 -1 */
} ogs2_vm_event;

/* 宿主按名加载脚本（名字无扩展名，精确匹配）。返回的 scw 由宿主持有，
   VM 运行期间必须保持有效（宿主做缓存）。 */
typedef ogs2_err (*ogs2_vm_load_script)(void *user,
                                        const uint8_t *name, size_t name_len,
                                        const ogs2_scw **out_scw);

typedef struct ogs2_vm_host {
    void *user;
    ogs2_vm_load_script load_script;
} ogs2_vm_host;

ogs2_vm *ogs2_vm_new(const ogs2_vm_host *host);
void ogs2_vm_free(ogs2_vm *vm);
void ogs2_vm_set_seed(ogs2_vm *vm, uint32_t seed);

/* 按名启动（走宿主 load_script），或直接给定已加载脚本。 */
ogs2_err ogs2_vm_start(ogs2_vm *vm, const char *script_name);
ogs2_err ogs2_vm_start_scw(ogs2_vm *vm, const ogs2_scw *scw);

/* 执行一条指令。EVENT/STUB 时 ev 填好（ev 可为 NULL）。 */
ogs2_vm_status ogs2_vm_step(ogs2_vm *vm, ogs2_vm_event *ev);
ogs2_err ogs2_vm_last_error(const ogs2_vm *vm);

/* 连续执行至多 max_steps 条；每条 EVENT/STUB/CHOICE 调 cb（可为 NULL），
   cb 返回 0 则停。返回最终状态，steps_done 回填实际步数。 */
typedef int (*ogs2_vm_event_cb)(void *user, ogs2_vm_status status,
                                const ogs2_vm_event *ev);
ogs2_vm_status ogs2_vm_run(ogs2_vm *vm, uint32_t max_steps,
                           ogs2_vm_event_cb cb, void *cb_user,
                           uint32_t *steps_done);

/* 选择肢（SEL_END 后有效）。文本为原始字节，不打印由调用方决定。 */
uint32_t ogs2_vm_choice_count(const ogs2_vm *vm);
int ogs2_vm_choice_enabled(const ogs2_vm *vm, uint32_t index);
uint32_t ogs2_vm_choice_color(const ogs2_vm *vm, uint32_t index);
/* 选择肢文本原始字节，越界返回 OGS2_ERR_RANGE。 */
ogs2_err ogs2_vm_choice_text(const ogs2_vm *vm, uint32_t index,
                             const uint8_t **ptr, size_t *len);
ogs2_err ogs2_vm_choose(ogs2_vm *vm, uint32_t index);
/* 跳到当前脚本标签（MENU_RUN 点击 chip 后用，原版 sub_405c20）。 */
ogs2_err ogs2_vm_jump_label(ogs2_vm *vm, const uint8_t *name, size_t len);

/* 变量访问：kind 4=V、8=G（整数），16=S（字符串字节）。 */
ogs2_err ogs2_vm_get_var(const ogs2_vm *vm, int kind, int32_t index,
                         int32_t *out);
ogs2_err ogs2_vm_set_var(ogs2_vm *vm, int kind, int32_t index, int32_t value);
ogs2_err ogs2_vm_get_str_var(const ogs2_vm *vm, int32_t index,
                             const uint8_t **ptr, size_t *len);
/* 引擎槽名镜像写 S[slot]（原版 FUN_00410120->004019e0）。 */
ogs2_err ogs2_vm_set_str_var(ogs2_vm *vm, int32_t index,
                             const uint8_t *ptr, size_t len);

/* 执行/打桩计数（opcode >= 1024 返回 0）。 */
uint32_t ogs2_vm_exec_count(const ogs2_vm *vm, uint32_t opcode);
uint32_t ogs2_vm_stub_count(const ogs2_vm *vm, uint32_t opcode);
uint32_t ogs2_vm_unknown_count(const ogs2_vm *vm);
uint32_t ogs2_vm_name_lookup_miss(const ogs2_vm *vm);
const char *ogs2_vm_script_name(const ogs2_vm *vm);
/* 脚本装载代次：start/JUMP_SCR/CALL_SCR/读档装帧每次 +1，RET_SCR
   不变。宿主据此检测「同名脚本重入」（如 TITLE 内再跳 TITLE，
   原版 FUN_00401b20 每次装载 TITLE 都复位）。 */
uint32_t ogs2_vm_script_gen(const ogs2_vm *vm);
/* 当前脚本字符串总数（已读分表尺寸，原版 FUN_00401b20 this+0xd70）。 */
uint32_t ogs2_vm_string_count(const ogs2_vm *vm);

/* 存读档：自定格式（旧档迁移读取用；新写走原版格式，见 engine）。
   序列化 VM 全部状态：V/G/S 变量、脚本调用栈+指令位置、GOSUB/IF 栈、
   选择肢状态、随机种子。buf 为 NULL 时只算大小（*out_size）。
   读档需宿主 load_script 能按名加载栈中脚本。 */
ogs2_err ogs2_vm_save(const ogs2_vm *vm, uint8_t *buf, size_t cap,
                      size_t *out_size);
ogs2_err ogs2_vm_load(ogs2_vm *vm, const uint8_t *buf, size_t size);

/* 原版存档格式用的全量状态快照：V/G 各 5000 个 i32，S 为 500 槽×128B
   定长字节（NUL 终止，超长截断），脚本帧栈（当前帧在末尾）含指令
   索引/IF 栈/GOSUB 单槽。export 的任一指针可为 NULL 表示不取；
   frames 非 NULL 时 *frame_count 回填帧数（缓冲须容 16 帧）。
   选择肢等待中导出时顶帧 ip 回退到 SEL_START（原版结构体无选择肢
   状态，读档后重新收集选择肢）。import 中 NULL 表示该部分不变
   （frames 为 NULL 时帧栈不变）；原子提交，失败不破坏当前状态，
   帧中脚本须能经宿主 load_script 按名加载且 ip 不越界。 */
#define OGS2_VM_STATE_FRAMES 16
#define OGS2_VM_STATE_IFS 127
typedef struct ogs2_vm_frame_state {
    char name[64];
    uint32_t ip;
    uint32_t ip_offset;    /* ip 指令在 code 中的字节偏移（帧 +4） */
    uint32_t gosub_ip;
    uint32_t gosub_offset; /* GOSUB 返回指令字节偏移（帧 +0x14） */
    int gosub_valid;
    uint32_t if_count;
    uint32_t if_depth[OGS2_VM_STATE_IFS];
    uint8_t if_taken[OGS2_VM_STATE_IFS];
} ogs2_vm_frame_state;
ogs2_err ogs2_vm_export_state(const ogs2_vm *vm, int32_t *v5000,
                              int32_t *g5000, uint8_t *s500x128,
                              ogs2_vm_frame_state *frames,
                              uint32_t *frame_count);
/* 顶帧脚本中指令 ip 的字节偏移（菜单等待存档回退 MENU_INIT 用）；
   越界/无帧返回 0。 */
uint32_t ogs2_vm_top_instr_offset(const ogs2_vm *vm, uint32_t ip);
ogs2_err ogs2_vm_import_state(ogs2_vm *vm, const int32_t *v5000,
                              const int32_t *g5000,
                              const uint8_t *s500x128,
                              const ogs2_vm_frame_state *frames,
                              uint32_t frame_count);

#ifdef __cplusplus
}
#endif

#endif
