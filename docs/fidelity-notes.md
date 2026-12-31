# 原版行为逆向（静态反汇编 Yami_chs_new.exe，未运行）

确证=汇编直接读出；推测=调用关系推断。补丁洞 0x459640 不计。
调度器 0x403390，索引表 0x404094、跳表 0x403eec；参数体在指令 +0x18，
每组 u32 节点数（-1=省略）+32B 节点。逻辑分辨率 800x600【确证】。

## 菜单（空白根因）

顺序恒为 MENU_INIT→BG→MENU_BG→MENU_BTN×n→MENU_FREE→MENU_RUN【确证】。

- MENU_INIT(172) handler 0x4039fb：1 整数 flags（TITLE 0x10000000、
  CGMODE 0x10000001、KAISOU 0x10001001），清旧 chip。
  位0=右键选 chip0，位0x1000=悬停说明文，0x10000000=矩形命中，
  0x20000000=alpha 命中，皆无=色键命中；抑制位 0x01000000
  （MENU_FREE/THUMB 不初绘，旧代码误用 0x10000000 藏掉全部 chip）。
- MENU_BG(175) sub_406c40：1 字符串，**只装按钮图集不显示**；
  背景是前一条普通 BG。
- MENU_BTN(177) sub_406d20 `_CHIP_SET`：`N,x,y,w,h,(srcX,srcY)*N,标签,[说明文]`，
  N=状态数（实测恒 2），源矩形从图集裁切；标签是类型 0x20 节点的字符串索引，
  说明文缺省 -1。
- MENU_FREE(173) sub_416110：**不释放**，把按钮常态初绘到后台。
- MENU_RUN(174)：与 EFFECT 共用 `_G_PUT` sub_4075e0 显示，参数0=特效编号
  （TITLE 19、其余 18）；等待在 update 状态 174，点击后直接跳 chip 标签，
  不写变量。
- TITLE_A(208)=读档 sub_419430/画页 0x418c40：SYSG101 背景、
  SYSG102 图集、SYSG103 章节条；面板 dst(108,145) src{0,70,600,350}（存档背景 SYSG100/读档 SYSG101），
  5 页×20 槽，槽 dst{107+313col,150+34row,274x30}，槽号字形13x20、
  日期字形10x16 五字段，页签表 0x45fe60，返回{626,504,68x22}，
  确认框面板(216,160) src{600,0,368x196}、按钮(316/418,290)。
- TITLE_B(210)=设置 sub_417920/构建 0x41a810：SYSG300 背景、SYSG301
  图集；4 滑杆行 y=119/161/187/212、轨道 x344..586、滑块20x20
  src{272,0}，值0..256（主/BGM-40/语音0/SE-20 为 config 初值）；
  音频开关、单选组 A/B、五字节开关坐标见 engine.c draw_title_b。
- BOOK_SEL(212) sub_41dd60：SYSG610 背景、SYSG600 图集，
  chip dst 表 0x460350、src 表 0x4603b0（悬停图在普通图正上方），
  V[52]=0 六书/!=0 一书，结果写 V[51]；说明文条图 dst(313,278)
  220x34、src{378+256q,315+64r}，书 alpha 4/帧、说明文 8/帧淡入淡出。
- MENU_BTN 说明文 sub_410750：flags 0x1000 悬停显示，
  mode=(flags>>1)&1，mode0 起点(235,500)、mode1(60,525)，色 FAFafa。

## MSG 与名字

- 格式 `#F【名字】#F\n正文`，SCR 19,811/22,801 条全合【确证】。
  无独立名字框：`#F` 是瞬显开关（sub_4136b0），名字行一 tick 整行出现，
  正文逐字。`#B` 切第二显示流（39 条），`#N/#D/#S` 本游戏不用，
  `#M` 原版有越界 bug 不照抄。
- 含 `【俺】` 整段青 0xFF80F0F0，否则暖白 0xFFF0E6E6。
- 窗口 {0,390,800,600}，框图 SYSG001（src 800x210 贴 (0,390) alpha 混合）；
  SYSG001M 只加载不绘制（遗留）；SYSG013 按钮+等待光标图集，光标
  (690,540) 25x25、4 帧每 6 tick、文本打完等待时出现。
  文本 x=210（EV=BG 图名前缀，150）、y=456，第二流 y=508；
  字号 18pt=24px em（sub_42c310）、步进全角 24/半角 12、行高 26、
  每行 21 全角、每页 4 行（含名字行，正文 3 行）、阴影 (+2,+2) 0xFF202020。
  名字占第 1 行，正文首行 y=482。x/y 为字形左上角。
  窗口层序：背景保存层→SYSG001 框图→脸图→文本层→覆盖层→光标。
- WIN_HIDE(132)：**撤脸图**（槽1），不隐藏对话框；槽1 空则无操作。
- WIN_CLR(151) sub_412f40：清文本层+重绘框，不关窗口。

## 图层与特效

- 原版双缓冲即时绘制（renderer [0x46f458]：+0x1BC 显示、+0x240 场景、
  +0x2C4 快照）；移植保留式合成按等价顺序：BG→SPRITE→覆盖→菜单→
  书本/系统画面/鉴赏→转场混合（活动特效与终态保留同层）→窗口框→
  脸图→文本→光标→选择肢。原版每帧特效后 flag=1 重绘窗口/脸/文字
  （FUN_004041a0→FUN_00411350），活动特效不混窗口文字。
- 图层槽 6 个（this+0x178+slot*0xCC）：0=BG、1=CHARA 脸图、2=KASA/ITEM、
  3=BG_FADE 覆盖、4=第二脸图、5=MASK 掩膜源（不绘制）；
  surface 数组 12 个。
- BG(118) sub_4064a0：`name,dstX,dstY,srcX,srcY`，矩形固定 800x600，
  BLACK/WHITE 是普通图名无特殊分支；登记前清 slot2/3（sub_410120），
  不清脸图/slot4/MASK。旧实现不清覆盖，跨场景残留。
- CHARA(131) sub_40a900 `_G_FACE_LOAD`：`name,visible=1`，无坐标参数，
  **左下对齐贴底不缩放**；同名不重载也不更新 visible。
- SPRITE(119) sub_4065d0：`slot,name,dstX,dstY,srcX,srcY`，dst/src
  矩形独立，**只加载不绘制**；ANIM(244) update sub_40be70 才画
  （type2 清黑后画 slot1..、type3 含 slot0、type5 BG+上层、type10 slot0）。
  slot 实测 0..7。旧实现加载即画且 src=bg_src+dst，双重错误。
  surface/槽名/可见层三分离：SPRITE 直写 surface 不登记名不绘制，
  别名槽 0/1/3 不动 BG/脸图/覆盖可见层（slot5 掩膜 surface 生效）；
  空槽判断看槽名（BG_FADE/EFFECT2/WIN_HIDE/CHARA 同名），不看 surface。
- ANIM(244) handler sub_407770/update sub_40be70：省略参=0，阻塞动画
  点按不可跳。type1 p2=2/4 BG alpha 淡出/入 64 帧（2 结束后 slot7
  闪烁后台持续，ANIM -1 关）；type2 p2 模式0..4、p3=A组数(slot1..)、
  p4=B组数(slot4..)，64/76/88 帧，A式淡入去模糊/B式淡出加模糊
  alpha=256-(t+48i)/(t+48i)，黑填 A 区；type3 p2方向/p3起始slot/
  p4数量，64+12*p4 帧黑填后淡入/出；type5 同参但对 BG 底不黑填；
  type4 BG alpha 128 帧；type10 黑填+BG 特效 128 帧（视觉未解，
  移植按 alpha 近似，径向未做）。水平盒模糊已实现
  （窗口 2r+1、surface 边缘复制，见 docs/render-audit.md）。
- MASK(120) sub_4071b0：`name`，slot5 8bpp，EFFECT 20/21 掩膜源，
  跨 BG/重置保留。掩膜公式（转场 update 在伪C 缺失段，公式未逐指令确证）：progress p、软边 s（flag，默认64），
  m<p-1 全过渡、软边内线性、之后未过渡，暗处先过渡。
- EFFECT(126) sub_4075e0 `_G_PUT`：`type,flag,opt2,opt3`，阻塞转场，
  40fps，步长 19/21/89/11 为4、18/20/88/13 为8，点按跳终态。
  11/13 黑淡入、15/17 白淡入、18/19 交叉、20/21 掩膜、
  88/89 淡出到黑、82/83 压暗160、84 压暗128、100-105 震动，
  0 瞬时，>106 不阻塞。flag=1 转场后恢复窗口，其余隐藏并清文字。
  快照含窗口/文字/脸图/菜单（setup 时显示缓冲整面复制）。
- BG_FADE(128) sub_409bb0：`name,type,flag,x,y,mode`，slot3 覆盖
  （实测恒 type19/flag1/偏移25,20/mode省略）；slot3 空且 BG 非 BLACK
  时压暗 alpha128，已有覆盖时预合成全 alpha 交叉；同名不重载。
  EFFECT2(129) 清 slot3 转场回 BG。

## 等待

- WAIT(78)：**绝对时刻**，相对 TIMER_RST 基准，点按不跳过。
- WAIT_ALT(88) sub_406830 `_WAIT`：`ms,clickSkip=0` 相对时长，
  clickSkip!=0 才可点按跳过。
- PAUSE(89)：等点按（自动模式改为 1000ms 定时）。
- ONKEY(75) sub_405ee0：`kind,ms,label` 不阻塞登记中断，
  kind0=点按跳标签（实测恒此），CLR_FLAG 注销。

## 入口与比较符校正

- 入口脚本 TITLE（exe 字符串 0x45f354，load 时特殊处理）【确证】：
  exe 初始化读 System.sav 后清 G[70..79]=0（2026-12-31 更正，
  旧记「logo 仅首运行」错误）→ TITLE 中 G[70]==0 播 SYSGLOGO
  后置 1（每冷启动都播）→ ENTRY 标签 → G[100]==0 首运行时
  置 1 跳 MAINLOOP 进正篇（不经菜单）→ 非首运行（System.sav
  中 G[100]=1）logo 后进主菜单。
- 比较符 0x38= !=、0x39= ==【确证：sub_4094f0 跳表 0x409580 复核】。
  旧记录反了，已校正；字符串只认 ==/!=，非法比较符恒假。

## 未确证

- TITLE_B 单选组 A=自动等待、组 B=文字速度已确证（见 ghidra-audit.md）；
  字节16/12/5/11 标签在 SYSG300 美术内。说明文字体度量。
- BOOK_SEL 阶段2 进入点；窗口 6 按钮功能。光晕/粒子与 SYSG400 鉴赏已实现（见 ui-audit.md）。
- EFFECT 26/30/31/68/85/86 像素模式、ANIM 模糊半径与 type10 视觉、type1 闪烁图内容。
- GRP 加载器对 8bpp 调色板 alpha、32bpp alpha 全零的转换
  （移植按全零=不透明，真机立绘已显示，待真实 GRP 像素对照）。

## 立绘消失根因（2026-12-30 真机）

CHARA 第二参 visible 在 SCR.pak 12,071 次全部省略（节点数 -1）；
VM 事件把省略填 0，引擎读成 visible=0，立绘全被隐藏。修：事件带
arg_present 位图，省略取原版默认值（visible=1）。同类默认一并审计
（BG/SPRITE 坐标、BG_FADE type、EFFECT type、MENU flags、fade 时长）。
SPRITE src 脚本恒 (0,0)、dst 为位置；旧代码 src=bg_src+dst 使小图裁没。
