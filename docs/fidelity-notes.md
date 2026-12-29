# 原版行为逆向（静态反汇编 Yami_chs_new.exe，未运行）

确证=汇编直接读出；推测=调用关系推断。补丁洞 0x459640 不计。
调度器 0x403390，索引表 0x404094、跳表 0x403eec；参数体在指令 +0x18，
每组 u32 节点数（-1=省略）+32B 节点。逻辑分辨率 800x600【确证】。

## 菜单（空白根因）

顺序恒为 MENU_INIT→BG→MENU_BG→MENU_BTN×n→MENU_FREE→MENU_RUN【确证】。

- MENU_INIT(172) handler 0x4039fb：1 整数 flags（TITLE 0x10000000、
  CGMODE 0x10000001、KAISOU 0x10001001），清旧 chip。
  位0=右键选 chip0，位0x1000=悬停说明文，0x10000000=矩形命中+不透明贴，
  0x20000000=alpha 命中+混合贴（BOOK_SEL）。
- MENU_BG(175) sub_406c40：1 字符串，**只装按钮图集不显示**；
  背景是前一条普通 BG。
- MENU_BTN(177) sub_406d20 `_CHIP_SET`：`N,x,y,w,h,(srcX,srcY)*N,标签,[说明文]`，
  N=状态数（实测恒 2），源矩形从图集裁切；标签是类型 0x20 节点的字符串索引，
  说明文缺省 -1。
- MENU_FREE(173) sub_416110：**不释放**，把按钮常态初绘到后台。
- MENU_RUN(174)：与 EFFECT 共用 `_G_PUT` sub_4075e0 显示，参数0=特效编号
  （TITLE 19、其余 18）；等待在 update 状态 174，点击后直接跳 chip 标签，
  不写变量。
- TITLE_A(208)=读档画面 sub_419430，图 SYSG101/102/103；
  TITLE_B(210)=设置画面 sub_417920，图 SYSG300/301。硬编码系统画面。
- BOOK_SEL(212) sub_41dd60：图 SYSG610 背景、SYSG600 图集，
  chip 矩形静态表 0x460350，V[52]=0 六书/!=0 一书，结果写 V[51]。

## MSG 与名字

- 格式 `#F【名字】#F\n正文`，SCR 19,811/22,801 条全合【确证】。
  无独立名字框：`#F` 是瞬显开关（sub_4136b0），名字行一 tick 整行出现，
  正文逐字。`#B` 切第二显示流（39 条），`#N/#D/#S` 本游戏不用，
  `#M` 原版有越界 bug 不照抄。
- 含 `【俺】` 整段青 0xFF80F0F0，否则暖白 0xFFF0E6E6。
- 窗口 {0,390,800,600}，框图 SYSG001/遮罩 SYSG001M/光标 SYSG013；
  文本 x=210（EV 背景 150）、y=456，第二流 y=496；字号 18、行高 20、
  每行 21 全角、每页 4 行、阴影 (+2,+2)。
- WIN_HIDE(132)：**撤脸图**（槽1），不隐藏对话框；槽1 空则无操作。
- WIN_CLR(151) sub_412f40：清文本层+重绘框，不关窗口。

## 图层与特效

- 图层槽 6 个（this+0x178+slot*0xCC）：0=BG、1=CHARA 脸图、2=KASA/ITEM、
  3=BG_FADE 覆盖、5=MASK 掩膜源（不绘制）。
- BG(118) sub_4064a0：`name,dstX,dstY,srcX,srcY`，矩形固定 800x600，
  BLACK/WHITE 是普通图名无特殊分支。
- CHARA(131) sub_40a900 `_G_FACE_LOAD`：`name,visible=1`，无坐标参数，
  **左下对齐贴底不缩放**；同名不重载也不更新 visible。
- SPRITE(119) sub_4065d0：`slot,name,dstX,dstY,srcX,srcY`，用图像尺寸，
  绘制是全屏图开窗（源左上含 dst 偏移）；slot 实测 0..7，数组开 8。
- MASK(120) sub_4071b0：`name`，slot5 8bpp，EFFECT 20/21 掩膜源。
- EFFECT(126) sub_4075e0 `_G_PUT`：`type,flag,opt2,opt3`，阻塞转场，
  40fps 步长慢 4/快 8，点按跳终态，skip 瞬时。主力 type：
  11/13 淡入、18/19 交叉淡化、20/21 掩膜交叉、88/89 淡出、
  100-102/105 震动、0 瞬时，>106 不阻塞。
- BG_FADE(128) sub_409bb0：`name,type,flag,x,y`，slot3 覆盖图+转场
  （实测恒 type19、偏移 25,20）；EFFECT2(129) 清 slot3 转场回 BG。

## 等待

- WAIT(78)：**绝对时刻**，相对 TIMER_RST 基准，点按不跳过。
- WAIT_ALT(88) sub_406830 `_WAIT`：`ms,clickSkip=0` 相对时长，
  clickSkip!=0 才可点按跳过。
- PAUSE(89)：等点按（自动模式改为 1000ms 定时）。
- ONKEY(75) sub_405ee0：`kind,ms,label` 不阻塞登记中断，
  kind0=点按跳标签（实测恒此），CLR_FLAG 注销。

## 入口与比较符校正

- 入口脚本 TITLE（exe 字符串 0x45f354，load 时特殊处理）【确证】：
  logo（G[70]!=0 时）→ ENTRY 标签 → G[100]!=0 跳 MAINLOOP → 菜单。
  G[70]/G[100] 初值 0 时跳过 logo 与跳转直接进菜单。
- 比较符 0x38= ==、0x39= !=【确证：TITLE IF G[70]!=0 节点 op=0x39，
  IF G[2566]==0 op=0x38】，与 helper-semantics.md 旧记录相反，已校正。
  此 bug 会让所有 ==/!= 条件反转，是菜单进不去的根因。

## 未确证

- TITLE_A/B 内部 chip 布局与存档/设置细节（先出主图+点按退出）。
- BOOK_SEL 说明文表、悬停动画、图集源坐标。
- EFFECT 26/69 像素模式、掩膜阈值细节（近似交叉淡化）。
- 设置画面四滑杆与配置项对应。
