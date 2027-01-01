# 输入全函数对账（fix/input-audit）

基于 `origin/refactor/arch-common`。伪 C：GsWin2 `OpenGsWin2-re/decomp.c`、
GsWin5 `OpenGsWin5-re/decomp.c`。原版体感优先；触屏扩张命中等有意偏差单列。
真机未验（本地合成回归 + ASan/UBSan 真 SCR，见文末）。

## GsWin2 原版输入原语

- 消息处理 `FUN_00423330`：左键按下置 confirm 边沿 bit0+held bit16，
  右键 bit1+bit17，中键只 bit0；滚轮上置 Up bit2+wheel-up bit10
  （`0x404`），滚轮下置 Down bit3+wheel-down bit9（`0x208`）。
  即滚轮在光标态就是方向键 prev/next，不是独立确认。
- 每帧快照 `FUN_004233d0` + 键状态 `FUN_0042d6f0`（边沿/held/释放）：
  Space/Enter=confirm+bit6，Esc=cancel，Up/Down/Left/Right 边沿
  bit2..5 + held 高位，Ctrl=`0x80000`，Numpad0 边沿 `0x1000000`，
  F1=`0x800`，另 10 键查表（VK 值不在伪 C 文本，未确证）。
  窗口失活 `FUN_00424f20` 清快照。
- 方向分组：prev=`0x14`（Up|Left，滚轮上同），next=`0x28`
  （Down|Right，滚轮下同）。MSG/PAUSE 的 confirm 集是 `0x201`
  （bit0|wheel-down），所以 Down 键不推进、滚轮下推进。
- 主 update `FUN_004041a0`：Ctrl 置 flags `0x100`；隐藏窗口谓词
  `FUN_00410600`（窗口可见、非转场、非 SYSG400）；backlog
  `FUN_0040c970`、窗口按钮 `FUN_00410230` 先于 opcode 等待消费；
  skip/auto 中 confirm/滚轮下先停模式（选择/PAUSE/菜单等 opcode 除外）；
  选择 `0x93` prev/next+hover、confirm 只选 hover；菜单 `0xae`
  prev/next+hover、cancel 且 flags bit0 选 chip0；SE 等待只认
  confirm bit0；WAIT_ALT/转场/MOVIE 不认滚轮下。
- ONKEY `FUN_00405e00`：脚本 kind0=confirm 触发（字段存 kind+1）、
  kind1=定时、kind2=静止定时（鼠标移动或 confirm/cancel 重置）。
- backlog：进入门窗口可见+非转场/MOVIE+条数>1+非选择/菜单 opcode，
  Up/滚轮上进入（Left 不进）；内 Up/滚轮上向旧、Down/滚轮下向新
  （最新不退出），held Up/Down 加速重复，箭头 held confirm 重复，
  条目 confirm 重播语音，左键不退出，cancel 退出，拇指拖动。
- chip 命中 `FUN_00415cb0`：严格内含，flags `0x10000000` 矩形 /
  `0x20000000` alpha / 否则色键；hover 首命中 `FUN_00416270`，
  cursor 索引在 hover 清除时保留，prev/next `FUN_004163c0/16400`
  环绕并 warp 鼠标到中心。选择肢命中内缩 4/2px `FUN_00415140`。
- 窗口按钮 `FUN_00410230`：config 字节13+14 同开全关；冷却 20 帧；
  SYSG001M 像素编号命中 `FUN_00411e50`。逐钮谓词
  `FUN_0040ff10/fee0/d180/ff40/fe50/fe10`：auto 开需 flags==0
  （含 Ctrl/skip），skip 开需非 backlog/auto，backlog 需条数>1，
  鉴赏/快存需 BTN_EN，快存/快读需 flags==0+auto 关。快存槽
  **103**（`FUN_0040fc40` case5 写 `0x67`），槽102 是上一选择肢
  磁盘快照（选中时写 `0x66`），槽100 自动存、101 选择入口快照。
- 加速键分发 `FUN_0040fc40`：2 skip、3 auto（cfg13 开则关）、
  4 上一选择肢（谓词 `FUN_0040ffa0`：flags==0、auto 关、非
  backlog/隐藏、快照存在、BTN_EN）、5 快存103、6 快读103、
  7 鉴赏。窗口命令 ID `FUN_00425a10` 对应 F1/F2/F3/F7/A/K/S/L/T/
  Ctrl+R/F5/Alt+Enter（键位在加速键资源，伪 C 无表，沿用既有文档）。
- 系统画面/确认/BOOK/SYSG400 update 均 prev/next+hover+confirm+
  cancel；TITLE_B cancel 丢弃暂存；确认框 Yes/No 矩形
  (316,290,60x27)/(418,290,70x27)，cfg6 开时 cursor warp 到 Yes。

## GsWin2 实现对账与本次修复

引擎 `core/src/engine/engine.c`：update/tap/cancel/wheel/hover/press/
command/toggle/choice_move/choice_confirm/sysg400_move/chip_hit/
win_btn_*/backlog_* 逐函数核对后修：

1. **菜单滚轮上误进 backlog**（读错）：wheel 改按状态分发，光标态
   （确认框/系统画面/SYSG400/BOOK/选择/chip 菜单）上=prev、
   下=next，不进 backlog、不选中；正文滚轮上进 backlog 加窗口
   可见门，滚轮下只推进 MSG/PAUSE。
2. **BOOK/SYSG400/确认框/系统画面无方向光标**（漏实现）：新增
   `ogs2_engine_cursor_move/cursor_confirm` 统一分发；菜单 cursor
   索引在 hover 清除时保留（`menu_cursor`，死 chip 跳过为触屏/
   手柄偏差，原版 warp 到死 chip 中心 hover 清空）；TITLE 光标走
   页签/返回/确认框与 TITLE_B 控件编码序（槽位 chip 光标未确证，
   不发明高亮，槽位仍点按选）；确认只选 hover，无 hover 不误选。
3. **快存槽写错 102**（读错）：改 103；存在/快读回退旧 102 作
   迁移，新写一律 103。窗口按钮 5/6 加 Ctrl 门（flags==0）；
   config 字节13+14 同开时窗口按钮全关（用保留的 sys_config）。
4. **S/L/Ctrl+R 无命令**（漏实现）：command 新增 13 快存、14 快读、
   12 上一选择肢。上一选择肢为内存快照：选择入口拍 pending
   （VM+BG/立绘/覆盖图名+窗口/MSG+backlog 计数），选中才提交；
   不写槽102（原版结构体快照格式与移植存档格式不同，避免混写）。
   谓词按 `FUN_0040ffa0/fe10/fe50`（含 Ctrl/skip/auto/BTN_EN）。
5. **cancel 顺序**：隐藏+系统画面时先关系统画面（原先先恢复窗口）；
   cancel 重置 ONKEY 静止计时。
6. **抬手清 hover**：新增 `ogs2_engine_release` 只结束滑杆/backlog
   拇指拖动，保留 hover（清 hover 会误触发 BOOK 移出 BGM 淡出）。

壳层：

- Linux/SDL：Left/Right=prev/next（原先只折叠菜单调整）；Up 正文
  进 backlog、backlog 内滚动，Down 正文不推进；确认键走
  cursor_confirm（原先 TITLE 硬编码点槽0/确认、菜单用壳层
  choice_sel 与鼠标 hover 脱节）；取消键一律引擎 cancel（原先
  TITLE_B 取消误点确认按钮应用暂存）；S/L/Ctrl+R/F5/Alt+Enter；
  backlog 内 held Up/Down 允许 key repeat（其余边沿一次）；
  鼠标侧键不推进、中键确认、抬起 release；触摸手势补齐
  （点按/长按/双指取消/上下滑，原先 finger 按下即点按推进）；
  菜单高亮改读引擎 hover。
- iOS：折叠面板打开时触摸不穿透引擎 hover/press；抬手/取消用
  release 不清 hover；折叠菜单加快存(S)/快读(L)/上一选择肢，
  命令被挡不关面板（既有 runCommand 语义）。

## GsWin5 对账与本次修复

- 消息处理 `FUN_0040ec09`：左/右/中键边沿+held，滚轮下置
  wheel-down 码+Down 键、滚轮上置 wheel-up 码+Up 键。
- 等待门 `FUN_0041bf08`：MSG 确认集=左键/Enter/Space/wheel-down/
  PgDn（右键/Esc/Shift 开系统菜单 opcode `0x259`，不推进）；
  KEY_WAIT confirm 与 cancel 是不同结果；SE/STAFF 确认集不含
  滚轮下；SEL prev=Up/wheel-up、next=Down/wheel-down
  （`FUN_00416cd8/16d2d`，hover -1 时任一方向先到 0）；
  菜单 cancel 标签、PgUp/PgDn 滚动。
- 修复 `core/gswin5/backend.c`：wheel 原先无条件滚 menu_scroll，
  改按等待分发（MSG 下推进/上不动、SEL 移光标+高亮+hover、
  MENU 移按钮光标、TIMER/KEY/SE/STAFF 不推进）；cancel 原先
  推进 MSG/TIMER，改只处理菜单 cancel 标签与 KEY_WAIT；
  command 原先 1=tap/2=cancel 冒充折叠编号，改同 GsWin2 编号
  （6 隐藏可用，其余未接返回 0 不推进）。

## 触屏映射（现状）

| 手势 | 映射 |
|---|---|
| 点按 | confirm（tap） |
| 长按 0.45s / 双指点按 | cancel（右键/Esc） |
| 上滑 | 滚轮上：正文进 backlog、backlog 向旧、光标 prev |
| 下滑 | 滚轮下：MSG/PAUSE 推进、backlog 向新、光标 next |
| 折叠菜单 | 存/读/设置/回想/隐藏/自动/快进/回标题/快存/快读/上一选择肢/重播 logo/退出/按住快进(Ctrl) |
| 顶部下拉 | 原版顶部菜单 SYSG006 五项（点条外/上滑隐藏） |
| 拖动 | TITLE_B 滑杆、backlog 拇指（press+hover，release 结束） |

## 有意偏差 / 未做

- chip 命中 ±8px、窗口按钮回退矩形扩张（触屏）；菜单转场中 tap
  跳过转场并处理同次点选（原版转场期忽略）；顶部菜单栏已
  实现（桌面顶边悬停/触屏下拉/掌机 Start，8 帧按下延迟）；
  重播 logo 为壳层功能。
- held 重复：backlog 箭头 held confirm、滑杆/步进 held 加速、
  GsWin5 菜单 PgUp/PgDn held 滚动未做（Linux backlog 方向键
  repeat 已通，触屏逐条滑动）。
- Numpad0（flags `0x1000` 语义未确证）无映射；10 个查表键 VK
  未确证；失活清输入未接壳层焦点事件。
- 上一选择肢快照不含 sprite/音频/backlog 条目内容（只计数），
  不写槽102；快读回退旧槽102 仅迁移。
- 鉴赏从 BOOK 进入：原版谓词允许 BOOK opcode，但移植 command
  门控仍挡 book，未放行（退出后状态恢复未确证）。
- GsWin5：系统菜单（右键/Esc）、backlog、auto/skip/已读、
  菜单滚动手势、KEY_WAIT 取消结果变量未实现；WAIT 点按跳过
  为触屏保留（原版确认集可跳，见等待门）。
- TITLE_A 槽位方向光标、SYSG400 图块中心 warp 后像素 hover
  重算（移植直接设 hover id）未按原版。

## 回归断言

- `tests/engine_test.c:test_input_audit`：菜单滚轮 prev/next 不进
  backlog、cursor 保留、确认只选 hover；正文滚轮进 backlog/
  向新不退出；快存槽103、Ctrl 挡快存；确认框滚轮+确认；
  上一选择肢往返；BOOK 滚轮/release/确认；TITLE_B 光标。
  既有窗口按钮快存断言槽号 102→103。
- `tests/gswin5_test.c` 输入段：MSG 滚轮上/cancel 不推进、滚轮下
  推进；SEL 光标 -1→0→1→0、hover；TIMER 滚轮/cancel 不推进；
  command 1 不冒充 tap。
- 验证：`make ASAN=1 test PAK=~/workspace/user/files/SCR.pak`
  （结果见提交报告；真机触屏手感未验）。
