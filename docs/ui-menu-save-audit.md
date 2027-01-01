# 菜单/存档/设置/BOOK/backlog/选择肢/UI 全函数对账（2026-12-31）

伪 C：GsWin2 `OpenGsWin2-re/decomp.c`（1450 函数）、GsWin5
`OpenGsWin5-re/decomp.c`（1824 函数）。本轮只改 UI/菜单/存档范围；
未真机验证，合成测试绿不等于真机完成。游戏数据未提交。

## GsWin2

### 系统画面状态机与顶部菜单

- 确证：`this+4` 0=游戏/1=系统画面；`this+0xe44` 状态
  0xdf 存档、0xe0 读档、0xe1 设置、0xe2 回标题确认、0xe3 退出确认、
  0xe8 恢复转场、0xef 转场中。分发 FUN_00417820，顶部菜单更新
  FUN_0040dc10，命令入口 FUN_0040e000。
- 确证：顶部菜单五项 存档/读档/设置/回标题/退出；打开 FUN_0040d9d0
  （TITLE 脚本中不开，顶部条 800x28，图 SYSG006），关闭 FUN_0040dab0。
  系统画面间可经顶部菜单直接切换——旧移植 `waiting_title` 全挡是差距，
  本轮已改：command 1/2/3/4/11 可互切。
- 确证谓词：存档 FUN_0040fea0（已在存档画面挡，否则 `this+0x14`）；
  `this+0x14` 由 opcode 83 BTN_EN 的 FUN_0040fa80 设置，同时 gate
  窗口按钮 4/6。本轮 command 1 已加 BTN_EN gate。读档 FUN_0040fec0、
  设置 FUN_0040e1b0、回标题/退出 FUN_0040df90 case 3/4 均为
  “不在自身画面才允许”，本轮已按此实现。
- 顶部菜单条本体已做（2027-01-01）：dst rect 表 DAT_0045f7b0
  从 exe .data 实读五项 x=32/120/208/296/384 宽 80 高 28；
  hover 源 (i*80,56)、按下源 (400+i*80,56)；窗口消息 y<28 开、
  y>=28 关（汇编 cmp 0x1c）；点击按下态计数 8 帧后关条、
  SSE003、执行。桌面顶边悬停、手机/PSV 顶部下拉、掌机/PS2
  Start 按键（方向选/确认/取消），折叠/Tab 壳菜单保留分开。
  选择/书本/鉴赏/backlog/转场中五项谓词全挡（严于原版仅
  TITLE 不开，与 command 执行门一致，标注偏差）。
- SYSG700M：FUN_00401580 装载，除析构外未见使用，判 dead/残留，不画。

### SYSG500 回标题/退出确认（本轮新增）

- 确证：进入 FUN_00419c70（回标题，0xe2）/FUN_0041a240（退出，0xe3），
  图 SYSG500，载图失败原版不进入并报错。绘制 FUN_0041a010/41a5e0：
  面板 dst (216,160) src (0,0,368,196)；回标题文字条 src
  (0,250,228,27) dst (289,214)；退出文字条 src (0,277,248,26)
  dst (281,214)；是 dst (316,290,60x27) src x=0，否 dst
  (418,290,70x27) src x=72，按钮 src y=306 普通/330 悬停。
  与 TITLE_A 确认框同矩形（SYSG102 内嵌同图，src x+600）。
- 确证更新：回标题 FUN_00419f20 是=SSE001+FUN_0040f530，否/右键=
  SSE002+FUN_00417760 返回上一系统画面；退出 FUN_0041a4f0 是无 SE
  直接退出，否/右键同上；框外左键无动作。本轮已实现（含悬停态、
  确认框冻结 update/wheel、否保留底层系统画面）。
- WM_CLOSE：FUN_00425c50 先开退出确认，已在退出确认再关直接退出。
  Linux 壳 SDL_QUIT 已按此接；command 11 为退出确认，iOS 折叠菜单
  新增「退出游戏」。iOS 选是只进 done 状态，不程序化杀进程（未做，
  平台不宜）。
- 降级：缺 SYSG500 时移植立即执行（原版不进入）；为触屏不卡死，
  与原版不同，标注于此。
- 未做：回标题转场 FUN_0040f530 随机二选一图名（DAT_0045f82c/
  45f824 内容不在伪 C）、装载 SYSG900、effect 0x17/0x15、状态 0x74。
  现 reset+TITLE 为近似。

### 存档/读档/设置（既有实现复核）

- TITLE_A SYSG101/102/103、5 页×20 槽、确认框、System/data/MSRF
  存档格式此前已对账（docs/ui-audit.md、backlog-read.md），本轮未改
  格式；只补系统画面互切与存档 BTN_EN gate。
- 未确证：设置画面切走再切回时 staged 设置是否保留（原版 config
  对象暂存未确证）；现实现切回重置暂存。

### backlog（本轮修正背景）

- 确证：进入 FUN_0040d1d0、绘制 FUN_0040d4b0/d7d0、条目恢复
  FUN_0040d740、退出 FUN_0040d430。原版不压暗、不换深蓝底：当前
  画面快照上直接画条目，条目矩形先从快照恢复。旧移植深蓝矩形
  (40,40,720,520) 已删。
- 确证：SYSG012 整图贴 dst (685,40) 为右侧滚动条面板；源矩形右下
  在伪 C 未确证，现整图贴，裁剪可能与原版有差，需真机/真实 GRP
  尺寸验证（不提交游戏数据）。
- 条目 x=150(EV)/210、y=64+104i、每页 3 条、悬停色 0xffff6262、
  箭头 dst (759,77)/(759,352)、拇指 x=758、
  y=316-page*204/(count-3)：此前已对，本轮回归覆盖。

### BOOK / SYSG400 / 选择肢 / 窗口按钮

- BOOK：FUN_0041e2e0 状态 2 在伪 C 从未被置位（只置 0/1），
  判不可达/dead，未做且不应做（修正旧文档“stage2 未做”）。
  说明条 alpha ±8/帧既有实现已对。
- SYSG400 鉴赏、选择肢、窗口 6 按钮此前已对账实现
  （docs/ui-audit.md），本轮未改；确认框/系统画面期间 command
  仍被 book/sysg400/backlog/choice/effect 挡，与原版分发一致。

## GsWin5

### UI 形态

- 确证：菜单/设置/鉴赏/存读主要脚本驱动，脚本名 SysTitle、
  SysConfigMode、SysCGMode、SysLoadMode、SysSaveMode、choice 等；
  opcode 含 MENU_*、SAVE_DRAW 0x28b、LOAD_UI 0x28c、CFG_UI 0x28d、
  LOAD_RUN 0x28e、BGM_UI 0x292、SEL_*、CFG_*、TITLE_OPT。
- 调度器 FUN_0041d1b5 为 jump-table 归一化 case，case 号不等于
  opcode，不能简单提取对账；逐 opcode 接线属并行 backend/menu/vm
  路，本轮不碰其范围。未做：渲染/音频/菜单事件接线、存档段与
  VM 状态互转（见 docs/gswin5.md）。

### SysEnv.dat（本轮新增代码）

- 确证：读 FUN_0040cdd4、写 FUN_0040d2eb、默认 FUN_0040d1bd。
  头 0x40：magic "LILITH SysData"、配置项数 47 @0x20、字体表长
  0x4000 @0x24；47 个 i32 配置 0x40..0xFB；字体名表 128 槽×128B
  0xFC..0x40FB；总长 16636。原版读时只查项数==47，不查 magic；
  不符用默认不报错。`ogs5_sysenv_defaults/parse/build` 已实现，
  默认 47 项按索引 (偏移-0xdc)/4 算出。
- 未确证：字体名默认 5 个（FUN_0040dedf）字符串不在伪 C；样本槽0
  GBK「黑体」、1-4 CP932「デフォルト１」-「デフォルト４」不硬编码，
  代码清零待壳层填。

### SysMsgFlag.dat（本轮新增代码，修正旧报告）

- 确证：写 FUN_0041721f、读 FUN_00417444。头 0x18：char16
  "MsgReadFlag" + u32 记录数 + u32 0；记录 {char32 脚本名,
  u32 bitset 字节长}；其后各 bitset 拼接。旧报告“尾随 u32 含义
  未定”修正为 bitset 字节长（样本全 0 = 尚无已读数据）。
  `ogs5_msgflag_parse/build` 已实现并回归（多记录/空 bitset/
  截断/坏 magic）。

### data/SysFlag

- data%03d.sav 与 SysFlag.dat 此前已实现并真实档逐字节验证
  （docs/gswin5.md），本轮未改。

## 回归

- tests/engine_test.c：SYSG500 确认开/关/框外/右键、系统画面互切、
  同画面挡、BTN_EN=0 存档挡、退出是 exit+done、backlog SYSG012
  @(685,40) 且无深蓝底。
- tests/gswin5_test.c：SysEnv 默认关键值/往返/项数不符默认/截断；
  SysMsgFlag 多记录/bitset 拼接/空 bitset/截断/坏 magic。

## 漏清零整合修复（2026-12-31，refactor/arch-common）

已修（二次路径断言在 tests/engine_test.c test_secondary_paths）：
- A1 读 System 后 G51-55 写本地时间（月/日/时/分/星期，周日=0）；
  A2 无 System 文件冷启动 G60=1，有文件取文件值。
- B1/C2 回标题/读档 cfg 字节13/15=0；G50 条件镜像清：冷启动
  （skip 未开）不误清 bits0-3/12-15，skip 开时清该组，高速
  （mode2）另清 bits4-7。
- B3/C3 btn_enabled 回标题确认路径/读档清 0；B4 跳 TITLE
  （JUMP_SCR/CALL_SCR）折叠帧栈并清 GOSUB/IF/选择；B5
  timer_base 随 reset_run/读档重置；C1 读档 G500=0；C4 TITLE
  帧存档读档清 backlog；D1 switches[0] 默认 0（cfg 字节16
  默认 1、极性相反）。
- 系统画面互切：open_title_a/b/confirm 互清 slider_drag/
  title_confirm_slot/stay/staged；确认「否」重新进入上一画面
  重置暂存；SYSG400 入口清脚本 chip，BOOK_SEL 不清 chip_count；
  MENU_FREE 清 cursor/hover/prev，MENU_INIT/选中保留 hover；
  backlog 进出清 drag；载图失败不写 has 标志/thumb（临时图
  提交）；reset_run/clear_blocking 清 drag/sysg/book/choice/
  menu_flags/exit_requested/waiting_voice。
- 对话框透明（fix/winframe-transparent 93d20db）：SYSG001 无
  alpha 平面色键透出，像素回归 test_window_frame。

未确证、未动（不乱改）：A3、A4、A5、C5、C6 五项漏清零嫌疑
尚无汇编/伪 C 或真包证据确证语义，待确证后再修。

## 生命周期自查（2026-12-31，fix/selfcheck-reset）

伪 C 证据：装载脚本 FUN_00401b20（名=TITLE 时清 backlog
FUN_00414760 + 复位 FUN_004021e0 + G500=0）、回标题
FUN_0040f530（btn=0）、skip FUN_00402510/高速 FUN_004025a0、
auto FUN_00402920（cfg13 镜像、cfg15=关时清/开且 cfg14 开时
置、cfg14 本身不清）、冷启动 FUN_0040f0b0（读 G/已读、写
本地时间、清 V/S；G60=1 在读前置、G70-79 读后清）、存档
FUN_0040f230 flag=1 同时写 System（FUN_00416b60）、退出
FUN_00425790（cfg13=0、cfg32=0、写 G+config）。

生命周期表要点：
- G：System 持久；冷启动读入后 G70-79 清、G51-55 本地时间
  覆盖、G60 无文件=1 有文件取文件；G500 装载 TITLE/复位/
  读档清；G50 skip 条件镜像（冷启动 skip 未开不误清）。
- V/S：仅冷启动清（FUN_0040f0b0），回标题/读档不全清
  （读档按 data 段恢复 V/S）；移植与此一致，未改。
- config：13=auto 镜像、14=窗口按钮禁用条件（不清）、
  15=auto∧14 镜像；25=SE、26=VOICE（旧注释写反已修正）。
- auto/skip/btn：auto 唯一路径 set_auto_mode 同步
  auto_mode/cfg13/15/窗口按钮1；skip 开关同步按钮2 与 G50；
  btn 回标题确认/读档清，脚本 BTN_EN 置。
- timer/backlog/已读：timer_base 随 reset/读档重置；backlog
  装载 TITLE 清、data 段恢复、TITLE 帧存档不清恢复；已读
  分表随脚本切换，读档/快照恢复切表且恢复 MSG 索引未知
  不标记（防误标读档前脚本）。
- 音频/图层/菜单/选择/等待：reset/读档清登记表 vol/pan/
  loopPoint、延迟音频、sprite alpha/blur/坐标、chara_visible、
  effect 终态/flicker/pending、确认/暂存、窗口按钮、desc、
  MSG auto/voice 等瞬时态（clear_load_transient 共用）。
- 落盘：普通存档/快存同时写 System；G70/G100 新置位即时写；
  壳层周期/后台/退出写为移植兜底。杀进程最多丢周期内
  settings/title_page 变化（G70/G100 与存档时刻已即时落盘）。

本轮已修（断言 test_lifecycle2 + test_secondary_paths）：
- 冷启动 engine_start 入口 TITLE 清 cfg13/15（此前只有
  start_script 清，残留 cfg13=1+cfg14=1 会禁用窗口按钮），
  G50 不误清、cfg14 保留；入口全失败不 reset。
- auto cfg13/15 镜像与窗口按钮状态集中同步（脚本 AUTO_SET/
  键盘/窗口按钮/MSG confirm/快照/读档全走同一路径）。
- TITLE 内 JUMP/CALL 重入按 VM 装载代次检测全重置（RET 回
  TITLE 帧不重置）；start/回标题/重播 logo 先预装载校验，
  失败不毁当前运行；回标题确认 SE 改 reset 后播。
- orig 读档切已读表 + msg_text_index=-1（此前恢复 MSG 推进
  可能误标读档前脚本）；orig/legacy 读档与快照恢复共用
  clear_load_transient；legacy 旧版档无字段回默认
  （skip/auto/btn/chips/sprites/mask/menu/音频登记/延迟/
  ctrl），文本副本预分配失败不半提交；System 读 extra
  预分配失败不半提交。
- TITLE_A 普通存档同时写 System（此前只有快存写）。
- engine_new 按 settings 应用音量默认值；VM 选择肢全槽清
  （SEL_ITEM 中途失败不泄漏）、空文本 owned 深拷贝不悬空、
  GOTO/GOSUB/GOTO_IF 坏标签不毁 IF/GOSUB 槽、vm_start
  装载失败不毁旧帧栈。

未确证、未动：
- TITLE_B 暂存互切/确认「否」后保留与否；BOOK retained 与
  系统画面互切背景/thumb 保留；Ctrl+R 快照音频/backlog
  条目内容恢复范围（移植快照不含音频登记与 backlog 本体，
  只清瞬时态与切表）；desc_mode/sys_flag/随机种子语义；
  RET_SCR 时 callee 选择收集状态是否泄漏到 caller。
- A3/A4/A5/C5/C6 旧编号仍无定义与证据，未凭编号改。
