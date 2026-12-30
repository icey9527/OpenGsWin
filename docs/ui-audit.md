# UI 审计（对照原版 exe + TITLE/MAINLOOP 脚本）

脚本驱动（opcode 参数决定图名/坐标/状态，通用）：BG、CHARA、SPRITE、
MASK、BG_FADE、MENU_INIT flags、MENU_BG 图集、MENU_BTN 坐标/源矩形/标签、
选择肢、MSG 文本与语音、EFFECT 类型。菜单按钮坐标不是写死的。

原版 exe 写死、引擎集中保留（engine.c 顶部集中区，注明出处）：
窗口几何 {0,390,800,600}、文本 x210/y456、框图 SYSG001、TITLE_A SYSG101、
TITLE_B SYSG300、BOOK_SEL SYSG610/600 与 chip 矩形表、MSG 颜色
（暖白 FFF0E6E6 / 【俺】青 FF80F0F0）、名字格式 #F【名字】#F。

已显示：logo/主菜单 chip、BG、脸图（CHARA 左下贴底）、对话框框图+名字+正文、
选择肢、BOOK_SEL 六书、TITLE_A/B 主图、转场、等待光标无（见下）。

未实现/近似（逐项）：
- TITLE_A 内部存档槽 chip（SYSG102/103 布局未逆）：现主图+点按退出；
  存读档走壳层小菜单 4 槽。
- TITLE_B 内部设置滑杆（SYSG301 未逆）：现主图+点按退出；设置走壳层小菜单。
- BOOK_SEL 说明文/悬停动画：未做，现点选写 V[51]。
- MENU_BTN 说明文（flags 0x1000 悬停）：未显示。
- 对话框遮罩 SYSG001M、等待光标 SYSG013：未用（框图直贴）。
- EFFECT 掩膜阈值与 26/69 像素模式：近似。
- MOVIE/ANIM/THUMB：打桩。
- 第二文本流 #B（y=496）：未分流显示。
