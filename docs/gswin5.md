# GsWin5

出处：yami `gswin5`/`opcode5` 分支工具 + LILITH.EXE Ghidra 全量反编译
（2532/2532 函数，伪 C 在本地逆向目录，不进仓库）+ 外传 SCR 包普查。
游戏名/入口脚本/编码走 game.ini，代码不硬编码（见 docs/launcher.md）。

## 格式（确证）

- DataPack5：头 0x48、5.x 条目 0x68（旧分支 0x48）、名 0x40，索引位置由 @0x44 指定。
  @0x34 为 0 时索引直存，否则按 @0x38 低字节做可选变换后 LZSS。`core/gswin5/pak5.c`
- Scw5.x：头 0x1C8、表项 8B、opcode u16、参数 token 流
  （0xFF00+计数，kind/val 8B，0xFFF0 省略），载荷均先 XOR，仅压缩时再 LZSS。
  指令头 +4 u16 是源码行号、+8 u32 块深度。`core/gswin5/scw5.c`
- IMG5：头 0x74 无 magic，8/24/32bpp 与 LZSS 载荷同 GsWin2 GRP；
  alpha 约定同 GsWin2（色键=左上角等）。`core/gswin5/img5.c`
- 外传 SCR 包普查：63 脚本、10,745 指令、8,831 字符串、321 标签；
  实际用到恰好 99 opcode 与 scw5.py 命名一一对应（调度器 239 case，
  另 140 个本包未用未命名，通用 GsWin5 需再逆）。
  字符串为中文版 GBK（cp932 解码失败 2,016 条），编码由 ini 指定。

## 表达式（CScVariantAnalyzer 0x44FEE0 起）

逆波兰栈求值。变量：kind2/kind4 各 int[10000]，
kind0x20/kind0x40 各字符串[500][512]。
token：1 推整数、2/4/0x20/0x40 栈顶索引转变量引用、
0x10 字符串、0x100 标签、0x1000 运算符：
20+ 21- 22一元- 23* 24/ 25| 26& 27^ 39= 43% 44~ 45> 46>=
47< 48<= 49!= 50== 51>> 52<< 53+= 54-= 55*= 56/= 57>>=
（45-48 大小号与直觉相反：伪C 比较 helper 以栈顶为左操作数，
CG/BGM 鉴赏 NEXT/PREV 回绕脚本确证，2027-01-02 修正）
58<<= 59&= 60|= 61^= 62&& 63||。除零/取模零原版跳过不写。

## VM（core/gswin5/vm5.c）

内部处理：END/SET/FLAG_FILL/STR_FILL/GOTO/GOTO_IF/IF/ELIF/ELSE/
ENDIF（taken 栈）/GOTO_LBL（压栈调用子脚本）/CALL_SCR（不压栈替换）/
ENTRY_SCR/RET_SCR/RET_MAIN/RET_RESET/SEL_START/SEL_ITEM/SEL_END。
注意 GOTO_LBL 与 CALL_SCR 语义与名字直觉相反（普查+伪 C 确证）。
每次 `ogs5_vm_step` 最多迭代 4096 条内部指令，不递归。返回成功但
`opcode == 0` 时，以 `vm.done` 区分结束和暂时让出，后者下一帧继续。
其余 opcode 以事件抛给后端（core/gswin5/backend.c）接线，见下表。
后端 attach 脚本包+入口脚本后 update 推进、tap/hover/cancel/wheel
推进等待与菜单；资源包经 ogs5_backend_add_pak 追加（后加优先），
图 IMG5/GRP、音 OGG/WAVE 按名查找，缺失占位不崩并计数。
音频经 ogs5_backend_audio_render 拉取（BGM/SE/语音通道化混音复用
core 音频），字形图集/编码经 set_atlas/set_encoding（默认 CP936）。

## 存档（core/gswin5/save5.c）

载荷与包/脚本同一经典 LZSS（CGsLZSS FUN_00430bb0/00430e50），
之后多一层加密 FUN_00430940：`buf[i] ^= (i & 0xFF) & key`，
key=rand()&0xFF 存头 0x28；读档先同式解密再解压。
data%03d.sav 头 0x40+段数*4+0x1C0（magic/段数/key/原始长/
压缩长/段表/标志/时间/GBK 标题），8 段：脚本状态 17412、
10080、图层 808120、kind4 变量 40000、kind0x40 字符串
256000、150532、调用栈（可变）、2176。SysFlag.dat 头 0x40
同式加密压缩；SysEnv.dat/SysMsgFlag.dat 无压缩。
2026-12-31：SysEnv（47 配置+0x4000 字体表，总长 16636，项数
不符用默认）与 SysMsgFlag（记录尾随 u32 确证为 bitset 字节长）
解析/构建已实现（ogs5_sysenv_*/ogs5_msgflag_*，见
docs/ui-menu-save-audit.md）；字体名默认 5 个字符串不在伪C，
清零待壳层填，未硬编码样本值。
真实 PC 档验证：8 个 data*.sav + SysFlag.dat 解密解压恰好
消费全部载荷、输出恰为原始大小，同 key 重压回写与原文件
逐字节一致。

## 后端接线（core/gswin5/backend.c，99 opcode 逐个对账）

当前实现（伪 C dispatch case + 真包参数普查；非全部等价，详见 `gpt-review.md`）：
MENU_BTN 的 chip 源矩形（常态/悬停）、MENU_ONKEY kind=0 禁用、
SPR_PARAM param 1..42 与 param11 绘制优先级（小者在前）、
BG/BG_FADE/SPR_SHOW 阻塞，FADE 启动、0x0156 等待，MSG id+文本/MSG_V +语音名、
SE 通道 31 为 UI、SND_FADE 目标衰减量、SYS_SET/CFG_VAL 的
config<->var4 搬运、TITLE_OPT/SAVE_DRAW/LOAD_UI 压栈系统脚本。
图层 0..1023、800x600 RGB565、脏帧跳过渲染；菜单/选择肢/消息窗
tap 命中，hover 悬停源矩形+TITLE_SE，cancel 走 MENU_CANCEL 标签。
引擎 UI 图（原版 FUN_00412516 写死加载，2027-01-02 真包实测）：
对话框 SYSMSGWND 部件左角 src(0,504,94x142)->(16,443)、右角
src(94,504)->(688,443)、按钮条首行 src(188,536,568x24)->
(114,562)，中间半透明黑底 16,443,768x142，名字在正文【】内
不另画牌。按钮条按 alpha 列段实测接线（dst y562 h24）：
▶x115、>>x137、<<x159、LOADx181 w36、SAVEx219 w36、▲x258、
▼x282、●x306（其余 w20）；LOAD/SAVE 压栈 SysLoadMode/
SysSaveMode，▶/>> 切 auto/skip，<< /▲ 开回想，● 隐藏 UI
（LOAD/SAVE 外图标语义为推断），悬停取第二行 src y558 蓝切片。
选择肢底板 SYSSELWND1/2（常态深紫/悬停白）543x36
居中 x128、bh36 间隔8，悬停白板文字深色（各壳叠字同口径，
iOS/安卓选择肢与回想叠字同日补齐，此前只有 MSG）。资源缺失
回退纯色板。Linux 无 WM 全屏窗口尺寸兜底、resize 重绘、
renderer 输出尺寸 dst 与事件坐标换算同日修复（Xvfb 1024 真跑
logo->标题->START->正文->选择肢截图验证）。
系统画面（2027-01-02 真包脚本结构确证）：SysConfigMode/
SysLoadMode/SysSaveMode 把 800x600 全屏图载入层 46、chip 载入
层 47，再以 SPR_PARAM 625,6,46 让层 625 引用背景图；param6
引用即显示，否则只剩标题背景与按钮金色圆点。CONFIG/BGM 的
SELECT_NEXT 分别落在 CFG_UI/BGM_UI，二者是再次等待菜单而非
直接穿过。系统画面 EXIT 段以 CFG_LAYER 606 收尾；CONFIG 的
606 后直接接开关 handler、无 END/RET，故 606 必须藏 624/625
并弹栈，否则落入 handler 与 SELECT_NEXT/EXIT 死循环，Esc/
右键退不出。返回正文时恢复压栈前 ui_hidden/win_visible，
避免退出脚本 UI_MODE 藏起对话框后回不来。CG 已解锁槽以
MENU_GROUP field9=8 指定 SysCGModeThumb 为图源层；忽略它会
从 chip 图按缩略图矩形取图而花屏。CONFIG 音量 knob/增减钮
带 MENU_FLAG flag3=32 且标签落点与 OK/END 重合，点按不跳
标签以免误退出；拖动调音量尚未接线。消息速度 var4[54]：
0=NOWAIT/1=速い/2=普通/3=遅い；auto 速度 var4[63]：
0=速い/1=普通/2=遅い（具体 ms 为移植缺省）。Linux 壳
TTF 叠字不在后端 fb 内，贴屏不能只比 fb：auto 同 BG 推进
下一句时 fb 可不变，只比 fb 会停在旧句（A 键看似不推进，
trace 实际 msg 已前进），叠字激活且 gen 变化必须 present。
标题終了先黑屏
再 SE_WAIT_ALL、TITLE_EXIT；音频不渲染时 SE 等待加 15s
超时兜底，避免黑屏卡死。
存读：进程内快照（调用栈脚本+ip、var4/str40/if/sel/entry、场景、BG 名；var2 不回滚）保证
无壳层回调也可存/读，回调 ogs5_save_cb 供壳层落盘。
回归：合成脚本（IF/ELIF/ELSE、菜单禁用按钮、选择肢、存读重放）
+ 真实 SCR 包自动游玩 SysEntry->logo->SysTitle(5 按钮) START->
opening MSG，unknown opcode=0（tests/gswin5_test.c）。

推断/近似（无图音包与原版实测，未确证）：BG 落 591 层、
BG_FADE slot 落 590/589、CHR_POS 立绘层 390+slot、动画 type
归类（6/25/33 入、7/16/23/24/27/32 出）、588 黑/白闪烁、
菜单滚动、UI_MODE 细节、CFG_LAYER 605、OBG 横幅 y 偏移、
同层多动画槽及 STAFF 滚动细节（KEY_WAIT 之后的 STAFF_WAIT 不再等待）。

| opcode | 名称 | 类 | 阻塞 | 接线 |
|---|---|---|---|---|
| 0x0009 | END | SYSTEM |  | VM 内部：弹栈/结束 |
| 0x00C8 | SET | SYSTEM |  | VM 内部：表达式赋值 |
| 0x00C9 | FLAG_FILL | SYSTEM |  | VM 内部：kind2/4 变量区间填充 |
| 0x00CC | STR_FILL | SYSTEM |  | VM 内部：字符串槽清空 |
| 0x00CE | CFG_SET | SYSTEM |  | config[idx]=val |
| 0x00D0 | SYS_SET | SYSTEM |  | var4[var]=config[cfg] |
| 0x00D2 | CG_FLAG | SYSTEM |  | var2[3000+i] 同步到 var4[2000+i]（鉴赏判定） |
| 0x00D3 | SYS_RESET | SYSTEM |  | 记录 |
| 0x00D4 | ROOT_SET | SYSTEM |  | 主线标志 |
| 0x00D5 | SAVE_SLOT | SYSTEM |  | 进程内快照+回调 |
| 0x00D8 | LOAD_SLOT | SYSTEM |  | 恢复快照（不返回菜单） |
| 0x00DD | TITLE_EXIT | SYSTEM |  | done |
| 0x00DE | CFG_APPLY | SYSTEM |  | 分路音量生效 |
| 0x00DF | WAIT | SYSTEM | 是 | 定时等待（tap 跳过） |
| 0x00E1 | KEY_WAIT | SYSTEM | 是 | 按键/tap 等待 |
| 0x00E3 | STAFF_START | SYSTEM |  | 记录退出标签 |
| 0x00E4 | STAFF_WAIT | SYSTEM |  | 清 STAFF 登记 |
| 0x00EB | CFG_LAYER | SYSTEM |  | 606=藏系统层 624/625 并弹栈回调用方；605 不返回 |
| 0x0130 | SPR_INIT | SPRITE |  | 层位置 |
| 0x0133 | SPR_SIZE | SPRITE |  | 层尺寸 |
| 0x0134 | SPR_CLIP | SPRITE |  | 层裁剪宽 |
| 0x013A | SPR_RECT | SPRITE |  | 层源矩形 |
| 0x013F | SPR_PARAM | SPRITE |  | 层参数 1..42（1=显隐 6=引用图并显示 11=优先级 17=alpha） |
| 0x0148 | SPR_POS | SPRITE |  | 对话框滑入/出动画 |
| 0x0154 | LAYER_ANIM | SPRITE |  | 层淡入/出动画 |
| 0x0156 | SPR_HIDE | SPRITE | 是 | 等待动画，不强制隐藏 |
| 0x0168 | FADE | SPRITE |  | 启动 591/1023 层转场（淡入近似） |
| 0x0169 | UI_MODE | SPRITE |  | UI 显隐 |
| 0x016C | SPR_GRID | SPRITE |  | 网格转场近似淡入 |
| 0x0171 | WARP_DRAW | SPRITE |  | 转场层开关 |
| 0x0178 | SPR_ALPHA | SPRITE |  | param17 alpha |
| 0x017A | SPR_TIME | SPRITE |  | param10 时长 |
| 0x017C | SPR_MOVE | SPRITE |  | 层淡入/出（type 24/27/32 出 25/33 入） |
| 0x017D | SPR_SHOW | SPRITE | 是 | 588 全屏黑/白闪烁（阻塞） |
| 0x017F | SPR_LOAD | SPRITE |  | 资源图载入层 |
| 0x0184 | LOGO_LOAD | SPRITE |  | 图载入 591 |
| 0x0186 | BG | SPRITE | 是 | 背景载入 591 淡入（阻塞） |
| 0x0191 | BG_FADE | SPRITE | 是 | BG 槽图淡入（阻塞）；slot5 OBG 800x347 羽化横幅垂直居中（偏移推断） |
| 0x019B | BG_WAIT | SPRITE | 是 | 定时等待 |
| 0x01A1 | CHR_POS | MSG |  | 立绘层号 390+slot 写 var4 |
| 0x01A4 | DLG_RECT | MSG |  | 对话框部件矩形 |
| 0x01A8 | MSG | MSG | 是 | 消息窗逐字+tap |
| 0x01A9 | MSG_V | MSG | 是 | 消息+语音通道播放 |
| 0x01AF | WIN_CLR | MSG |  | 清消息 |
| 0x01B0 | WIN_MODE | MSG |  | 消息窗显隐 |
| 0x01B2 | RESET_CLR | MSG |  | 清 UI/转场层 |
| 0x01B3 | LOAD_CLR | MSG |  | 清 UI/转场层 |
| 0x01B5 | WARP_CLR | MSG |  | 清转场层 |
| 0x01BD | GOTO | FLOW |  | VM 内部跳标签 |
| 0x01BE | GOTO_IF | FLOW |  | VM 内部条件跳 |
| 0x01BF | IF | FLOW |  | VM 内部 taken 栈 |
| 0x01C0 | ELIF | FLOW |  | VM 内部 taken 栈 |
| 0x01C1 | ELSE | FLOW |  | VM 内部 taken 栈 |
| 0x01C2 | ENDIF | FLOW |  | VM 内部弹栈 |
| 0x01C3 | CALL_SCR | FLOW |  | VM 内部替换脚本 |
| 0x01C4 | GOTO_LBL | FLOW |  | VM 内部压栈调用 |
| 0x01C6 | RET_SCR | FLOW |  | VM 内部弹栈返回 |
| 0x01C7 | RET_MAIN | FLOW |  | VM 内部清栈 |
| 0x01C8 | RET_RESET | FLOW |  | VM 内部清栈 |
| 0x01C9 | SCENE | FLOW |  | 记录场景标题 |
| 0x01CC | SEL_START | FLOW |  | VM 内部收集 |
| 0x01CD | SEL_END | FLOW | 是 | 选择肢等待+tap |
| 0x01CE | SEL_ITEM | FLOW |  | VM 内部收集 |
| 0x01D5 | BGM_PLAY | AUDIO |  | BGM 通道循环+loop point |
| 0x01D6 | BGM_FADE | AUDIO |  | BGM 淡出/停 |
| 0x01D9 | SE_LOOP | AUDIO |  | 组 1 循环声，4 路 |
| 0x01DA | SE_WAIT | AUDIO |  | 停止指定循环声 |
| 0x01DD | SND_FADE | AUDIO |  | 循环声衰减渐变 |
| 0x01DF | SE_PLAY | AUDIO |  | SE 通道播放（31=UI 通道） |
| 0x01E0 | SE_STOP | AUDIO |  | 停 SE 通道 |
| 0x01E2 | SE_WAIT_ALL | AUDIO | 是 | 等组 2 指定 SE 通道 |
| 0x01E3 | SND_FADE2 | AUDIO |  | 普通 SE 衰减渐变 |
| 0x01E6 | SE_STOP_ALL | AUDIO |  | 停指定语音通道 |
| 0x01E9 | SND_FADE3 | AUDIO |  | 语音衰减渐变 |
| 0x01F2 | MENU_INIT | MENU |  | 清按钮+chip 层 |
| 0x01F3 | SAVE_INIT | MENU |  | 未接 |
| 0x01F4 | CG_INIT | MENU |  | 未接，原版有等待路径 |
| 0x01F5 | MENU_ONKEY | MENU |  | 按钮启用+跳转标签 |
| 0x01F6 | MENU_END | MENU |  | 定义结束，未接 |
| 0x01F7 | MENU_GROUP | MENU |  | field1=启用，field9=按钮图源层（CG 缩略图层 8） |
| 0x01F8 | MENU_FLAG | MENU |  | 按钮标志 |
| 0x01F9 | MENU_BTN | MENU |  | 按钮矩形+chip 源（常态/悬停） |
| 0x01FE | MENU_BTN_EX | MENU |  | 按钮附加矩形 |
| 0x01FF | MENU_BTN_IMG | MENU |  | 按钮缩略图参数 |
| 0x0202 | MENU_SEL | MENU | 是 | 菜单等待+tap/cancel |
| 0x0206 | MENU_CANCEL | MENU |  | 取消标签 |
| 0x0209 | MENU_PARAM | MENU |  | 菜单优先级 |
| 0x020B | TITLE_SE | MENU |  | 菜单悬停/点击 SE |
| 0x0213 | MENU_SCROLL | MENU |  | 菜单滚动偏移 |
| 0x0223 | ENTRY_SCR | SYSTEM |  | 登记入口+替换执行 |
| 0x0224 | CFG_OPT | SYSTEM |  | cfg_opt 设置 |
| 0x0225 | CFG_VAL | SYSTEM |  | cfg_opt 载入 var4 |
| 0x022A | TITLE_OPT | SYSTEM |  | 1=SysLoadMode 2=SysConfigMode 压栈 |
| 0x028B | SAVE_DRAW | UI | 是 | 压栈 SysQuerySave 确认 |
| 0x028C | LOAD_UI | UI | 是 | 压栈 SysQueryLoad 确认 |
| 0x028D | CFG_UI | UI | 是 | SysConfigMode SELECT_NEXT：音量生效后再次等待菜单 |
| 0x028E | LOAD_RUN | UI |  | 槽列表（脚本按钮） |
| 0x0292 | BGM_UI | UI | 是 | SysBGMMode SELECT_NEXT：再次等待菜单 |
| 0x029A | SND_STOP_FADE | UI |  | 组 5 未接，不操作普通 SE |

## 未做

（2027-01-01 更新见文末「可玩接通」节：各壳已接通启动、
backlog/auto/skip、系统画面与存档落盘。）

## VM 对账（2026-12-31，伪 C 逐函数）

确证：
- 表达式 variant 类型即 token kind（1 int、2/4 int 变量、0x10 字符串、
  0x20/0x40 字符串变量、0x100 标签）。加法 FUN_00451fb0：左 int 类整数加
  （右字符串转 int 为 0），左字符串类拼接。比较：左 int 类整数比较，
  左字符串类 strcmp 全部比较符可用。&&/|| 字符串真值=非空。
  本包普查：字符串变量 kind0x20/0x40 零使用，运算符仅
  20/21/22/23/24/25/39/43/45/47/49/50/53/54/62/63 出现。
- FLAG_FILL 0x00C9：[kindflag,start,count,val]，kind=arg0?4:2 循环写；
  STR_FILL 0x00CC：[kindflag,start,count]，kind=arg0?0x40:0x20 清空槽。
  真包参数如 SysInitFlag [1,0,10000,0]、SysInitStrFlag [1,0,500]。
- IF 栈按脚本调用帧保存和恢复，深度上限 31；ELIF 先求参数再判断是否已取（伪 C 第 26164 行）。
- 调用栈原版最多 15 层压栈（FUN_00419abf 超限报错钳制）；
  RET_SCR 按栈帧脚本名重载调用者后恢复；RET_MAIN 回根帧继续
  （真包 Main->SysReset->RET_MAIN 回 Main 确证）；ENTRY_SCR 系统复位后
  新建上下文加载入口（清状态范围未完全确证）。
- 脚本名查找大小写不敏感；悬空引用（如 SysSceneMode02 包内缺失）
  原版报错，移植容忍跳过并计数。

未做/偏差：
- 字符串拼接/比较/&&|| 表达式已实现（ogs5_value 自有缓冲）；
  int 转字符串格式、字符串其他运算符未逐一确证。
- RET_RESET/ENTRY_SCR 复位细节为近似（ENTRY 已清调用栈/IF/选择，
  变量组未清）；RET_SCR 栈空原版报错后 Advance，移植照此。
- 140 个未用 opcode 未命名未实现；渲染/音频/菜单类 opcode 由
  后端事件接线（见上表），非 VM 内部实现。
- 未验：原版 PC 实测、真机、除零复合赋值细节、随机赋值 0x00CA。

## 二次路径复位整合（2026-12-31，refactor/arch-common）

已修（断言在 tests/gswin5_test.c 二次路径段）：
- sel_hover/wait_chan 初值 -1；vm_start 清 sel/scene/entry/steps。
- attach 二次全复位：先校验新包与入口（失败不毁旧状态），保留
  var2/str20/config/res 包/atlas/encoding/save_cb，清 layers/
  btns/audio/snaps/wait/menu/msg/ui/root/cfg_opt 等。
- ENTRY_SCR/RET_RESET/回标题（SysTitle 边沿）后端 reset_all
  对应 FUN_00418c67：var4 仅清下标 90/93/107/108/109，不清
  var2/str20/config。
- 读档快照补 str40/if 栈/sel/entry，读档清图层/菜单/音频，
  var2 不回滚，校验失败不推进不改状态；cfg_opt 为脚本守卫
  变量，读档不清（reset_all 才清）。
- TITLE_OPT arg 严格（1=SysLoadMode、2=SysConfigMode、其余
  无动作）；WIN_CLR 清消息与对话框层，RESET_CLR/LOAD_CLR
  清全部图层/按钮/菜单/消息，WARP_CLR 隐藏 588-590 并清消息。

未做（不冒充）：系统画面独立脚本上下文、CFG_SET 临时档
（临时配置档与正式档分离）等大项尚未实现，待后续轮次。

## 生命周期自查（2026-12-31，fix/selfcheck-reset）

- vm_start 先装载入口帧、失败保留旧栈/状态，成功清
  sel/scene/entry/steps/if/reset_pending；load_frame 先解析
  临时 scw 成功才替换，损坏脚本不毁旧帧；ENTRY_SCR 先装载
  后清栈/置 reset_pending，失败不留待复位。
- SEL_START 清 sel_waiting；FLAG_FILL/STR_FILL 区间钳制
  （start/count 脚本可控，防 int 溢出与长循环）。
- 快照读预校验脚本存在/可解析/ip 不越界，失败不 reset
  当前状态；快照存分配失败不提交半个快照；attach 保留
  var2/str20 分配失败报错不静默丢，vm_start 失败 VM 仍可
  正常释放。
- 未确证未动：ENTRY/RET_RESET/SysTitle 对 var4/str40/IF/
  sel/config/音频音量的确切清零范围（现 reset_all 对应
  FUN_00418c67 的 var4 五下标已确证，其余为近似）；进程内
  快照与原版 data 段差距（layers/btns/audio/msg/menu 不
  入快照）仍为已知未做，不冒充原版读档。

## 可玩接通（2027-01-01，feat/gswin5-playable）

启动：各壳按资源根低->高、本层名字序收 DataPack5（只读头判
magic）+ font.atlas，attach_paks 选含入口脚本（ini entry，
缺省 SysEntry）的包；失败回列表说明原因，不再是
"engine not yet available"。

后端补齐（core/gswin5/backend/backend.c）：
- backlog：200 条环，滚轮上/command 5 打开，每页 5 条整帧
  压暗+面板，语音钮重播，单指点任意处/取消/最新页下滑退出。
  呈现几何为移植自创，未与原版实测对照。
- auto（command 8）：间隔 900ms+每字 35ms、上限 4s，移植
  缺省值；skip（command 9 + 按住 Ctrl），选择肢/菜单停；
  auto/skip 互斥。skip 未做已读限定。
- 系统画面：command 1/2/3/4/10/11 压栈执行游戏自带脚本
  SysSaveMode/SysLoadMode/SysConfigMode/SysQueryTitle/
  SysCGMode/SysQueryExit，返回时回退 ip 重演被打断的 MSG
  （backlog/语音去重）。脚本缺失返回 0，壳层如实提示。
- 已读标记：脚本名->msg_id bitset，随 SysMsgFlag 落盘。
- 手柄：tap(-1,-1) 确认 hover 菜单/选择肢，hover(-2/-3)
  移光标；无图集壳（PSV TTF 叠字）用
  ogs5_backend_backlog_entry/sel_text 取文本。

存档互转（ogs5_backend_save_bytes/load_bytes 等）：
- 容器同原版 data%03d.sav：8 段、段大小
  17412/10080/808120/40000/256000/150532/12..48/2176，
  LZSS+加密同原版；段3=var4、段4=str40 同原版布局，段0
  首 128B 当前脚本名（同原版），其后移植标记 OGS5SNAP+
  快照元数据，段5 回想环，段1/2/7 写零（原版缩略图/图层
  内容未确证）。
- 读带标记档完整恢复；读原版 PC 档部分恢复（var4/str40+
  段0 脚本名从头执行，state.last_load_partial=1）。
  原版 PC 读本移植档的行为未实测，不冒充完全互通。
- 系统文件：SysFlag 明文 296000=var2(40000)+str20(256000)；
  SysEnv config 47 项、字体表写零；SysMsgFlag 已读 bitset。
  各壳落盘 SAVE/data%03d.sav（快存槽 127=data127.sav）+
  SysFlag/SysEnv/SysMsgFlag，启动后读回。

壳接线：iOS/Linux/PSV/PS2/Windows/Mac/安卓均分发
update/tap/cancel/wheel/hover/press/command/frame/audio，
菜单编号同 GsWin2（1存2读3设置4回标题5回想6隐藏8自动
9快进10鉴赏11退出13快存14快读）。PSV 正文 TTF 叠字
（后端不设图集防双写）；PSV/PS2 的 DataPack5 暂整读进
内存（文件后端未接 GsWin5，PS2 32MB 大包可能装不下，
未真机验）。

未做/未验：140 未用 opcode；渲染推断确证（BG 591 层、
立绘层、动画 type、消息窗/选择肢几何）；CG/BGM 鉴赏
缩略图；存档段1/2/7 原版内容；PSV/PS2 文件后端 pak5；
skip 已读限定；各端真机未验（本地无 GsWin5 图/音包，
截图为占位图层+文字）。
