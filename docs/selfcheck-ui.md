# 特殊 UI 状态机自查（fix/selfcheck-ui）

2026-12-31。对 GsWin2 伪C（`decomp.c`）逐界面核进入/退出、悬停/按下/释放、
确认/取消（左键/右键/Esc/长按）、互切子状态清理、冷却、门控落穿、拖动、
键盘方向。既有审计见 `ui-audit.md` / `ui-menu-save-audit.md` /
`input-audit.md` / `backlog-read.md` / `button-effects.md`，本文只记本轮
新查到的漏与未确证项，不重复已对齐结论。

## 全局

- 原版 chip 光标语义（FUN_00416110/416270/4163c0/416400）：chip 对象
  cursor 初值 0，hover 命中时 cursor=hover，移出只清 hover、保留 cursor；
  prev/next 相对 cursor 环绕。故无 hover 时「下」到第 2 项、「上」到末项。
  本轮把 SYSG500/TITLE_A/TITLE_B/SYSG400/BOOK_SEL 全部改成此语义
  （选择肢/菜单此前已是保留 cursor）。hover 移出且带说明文 flag 时
  FUN_004106b0 清说明区、不回默认说明文。
- 系统画面模式（FUN_00403310 this+4=1）只跑系统画面 update，
  ONKEY（FUN_00405e00）不跑：定时/静止 ONKEY 在 TITLE_A/B、SYSG500
  期间冻结（关闭后按绝对时钟判断，可能立即触发，与原版 timeGetTime
  同理）；确认 ONKEY 在系统画面不触发，点按归系统画面。游戏模式内
  ONKEY 仍在 backlog/SYSG400/BOOK/选择/菜单之前。
- hover 分发顺序按叠加关系：确认框 > backlog > SYSG400 > TITLE >
  选择 > BOOK > 菜单。SYSG400 叠选择/BOOK、TITLE 叠选择/BOOK 时
  hover 不再落到下层；backlog 叠选择时方向/wheel 只滚 backlog，
  不移下层光标（cursor_move 返回 0 交壳层滚动）。
- 互切清理：进 TITLE_A/B、SYSG500、SYSG400、BOOK_SEL、backlog
  均清窗口按钮悬停；退出 SYSG400/backlog 清悬停与按钮态；
  读档提交清 title hover/暂存/滑杆与 backlog 拖动；重置清指针位置。

## TITLE_A 存读画面

- 存后停留（state10，32 帧）：只认 confirm/左键与超时退出，
  右键/Esc/长按取消无效，方向与 hover 不更新（原版 FUN_00418510）。
  此前取消会退出停留，已修。
- 确认槽 Yes/No 方向相对保留 cursor（入框 cursor=是，下=否、上=否）。
- 页签/返回点按同步方向 cursor；退出清 hover 与滑杆拖动。
- 未确证：当前页页签点按行为（页签 chip 索引全局不在伪C文本，
  维持无动作）；槽位方向光标未实现（只有页签/返回/确认码，
  原版槽位 chip 顺序未确证，不乱猜）。

## TITLE_B 设置

- 滑杆预览音按原版 DAT_0046cfd0：轨道拖动松手播（BGM/SE
  SSE004、语音 SYSTEM002、主音量无）；-/+ 步进只语音/SE 有预览，
  BGM/主音量 -/+ 无。此前 BGM/语音重播当前音频、SE 用 SSE003，
  已改。轨道 tap 不重复播（press/release 已覆盖）。
- 确认框叠在设置上时 press 不重开滑杆拖动、hover 不改值；
  拖动中取消清 drag，之后 hover/release 不改值不播预览。
- 互切/确认框否返回均重新暂存（原版 FUN_00417920 入场重读），
  与既有实现一致。
- 未确证/偏差：滑杆绝对点按/拖动与 -/+ 固定步进是触屏偏差；
  原版拇指偏移拖动、轨道按住向指针步进加速、-/+ 按住加速未实现。
  预览音通道为移植固定 UI 通道，原版各滑杆通道不同，音名已对、
  通道路由不完全一致。

## SYSG500 回标题/退出确认

- 光标初值是（config byte6 只决定是否 warp 鼠标到是中心）；
  hover 否后移出，下环绕回是、上到是；右键=否回上一系统画面
  （FUN_00417760 重入并重建 chip/暂存）；框外点按无动作。
- 确认框期间 press/hover 不落穿到下层滑杆/backlog 拇指；
  窗口按钮门控含确认框。
- 未确证/偏差：SYSG500 缺图时原版不进确认框，移植直接执行
  防触屏软锁；回标题 SYSG900 转场仍为重置+TITLE 近似。

## SYSG400 鉴赏

- 退出只有退出 chip 确认与右键取消。窗口按钮在鉴赏态不工作
  （FUN_00410660 gate e44!=0xd1），此前点 btn4 区域可退出，已删；
  F7/命令10 在鉴赏内不 toggle 关闭（FUN_0040ff40 排除鉴赏态）。
- BOOK_SEL 中可进鉴赏（FUN_0040ff40 允许 opcode 0xd4，BTN_EN
  等门控仍在），退出恢复 BOOK 且 hover/cursor 保留；选择中同样
  叠加恢复。方向光标初值退出 chip，下=首个解锁图块、上=末图块，
  hover 移出保留。
- 未确证/偏差：SYSG401/402 缺图时原版不进鉴赏，移植降级进入
  （SYSG400 存在时）；图块解锁/脉冲/说明条沿用既有审计。

## BOOK_SEL

- 方向光标初值书0，无 hover 下=书1、上=末书；hover 移出保留；
  再进重置。右键取消无效；确认只选当前 hover。
- 转场期方向/确认不生效（确认返回 0，不假报已选）。
- state2 不可达（伪C从不置位），沿用既有结论。

## backlog

- 箭头 hover 只在该方向可滚时亮（最新处下箭头不亮、最旧处
  上箭头不亮，原版 FUN_0040d110 门）。此前无条件亮，已修。
- 选择中可开 backlog（窗口按钮3/命令5，FUN_0040d180 不排除
  选择），wheel/方向只滚 backlog，取消退出恢复选择；滚轮上
  进 backlog 仍挡选择（原版 FUN_0040d1d0 额外门）。
- 命令5 门控补齐：转场/动画/MOVIE/隐藏/菜单/BOOK/系统画面/
  鉴赏/已开 backlog/无窗口均挡。
- 未确证：SYSG012 整图贴 (685,40) 裁切需真 GRP/真机核；
  箭头按下态2 未跟踪（只有常态/hover）；按住方向/箭头重复
  未完整实现。

## 选择肢

- 窗口按钮在选择中照常工作（逐钮谓词不排除选择）：auto/skip
  切换、backlog、鉴赏、快存/快读均可达，叠加退出恢复选择。
  此前 win_btn_enabled 整体挡选择，已修。
- auto 开需 skip/Ctrl 关、skip 开需 auto 关（FUN_0040ff10/fee0
  flags 门），不再靠切换时互斥停对方；skip 在 backlog 中挡，
  auto/skip 在系统画面/确认框/鉴赏/隐藏/logo 中挡，
  选择/菜单/BOOK/转场不挡。
- 空白确认停 skip/auto、hover 确认、光标保留沿用既有审计。

## 窗口 6 按钮

- 冷却到期按最近指针位置重算悬停：冷却期移开不粘死、
  仍停原处恢复悬停；叠加画面/隐藏时清悬停。
- 命令6 隐藏补谓词（FUN_00410600）：隐藏需窗口可见且非
  转场/backlog/鉴赏，恢复显示不受限；菜单中仍挡（cancel
  选 chip0 语义）。
- 未确证/偏差：快存/快读/上一选择命令在选择/BOOK/转场/
  动画/MOVIE 中仍严于原版加速键谓词（存档状态保真风险，
  不盲目放宽）；折叠菜单系统画面命令在选择/BOOK/backlog/
  鉴赏/转场上仍严于原版顶部菜单（顶部条已实现，五项谓词
  与 command 执行门一致）。真机触屏手感未验。

## MENU chip 悬停说明文

- 默认说明文（opcode179）入场画；hover chip 显示其说明；
  移出清空且不回默认，直到下一次 MENU_FREE/RUN 周期。
  此前移出回默认，已修。backlog 期间不画菜单说明文，
  menu_desc 查询在 backlog/TITLE/BOOK/鉴赏时返回空。
- MENU_RUN 转场期 hover/方向/取消不生效（原版 stage0）；
  此前取消可在转场期选 chip0、方向可移光标，已修。
  转场期 tap 跳过转场并处理点选是触屏偏差，保留。
- 选中保留 chip/说明文至下次 BG，选中时清说明抑制；
  pending hover0 同步 cursor 与说明抑制。

## 断言

`tests/engine_test.c::test_ui_state_machine` 覆盖逐界面
进-悬停-方向-确认/取消-互切-再进：TITLE_A/B 与 SYSG500 互切、
存后停留、确认槽方向、滑杆确认框门控；backlog 箭头/隐藏门控；
选择中窗口按钮与 auto/skip 互斥门、光标保留；BOOK 进鉴赏恢复、
F7 不 toggle、空白不退出；菜单说明文默认/hover/移出清空；
ONKEY 定时系统画面冻结。既有 BOOK/TITLE_B 方向期望按原版
cursor 初值0 语义更新。
