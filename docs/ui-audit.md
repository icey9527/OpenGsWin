# UI 审计（对照原版 exe + TITLE/MAINLOOP 脚本）

脚本驱动（opcode 参数决定图名/坐标/状态，通用）：BG、CHARA、SPRITE、
MASK、BG_FADE、MENU_INIT flags、MENU_BG 图集、MENU_BTN 坐标/源矩形/标签、
选择肢、MSG 文本与语音、EFFECT 类型。菜单按钮坐标不是写死的。

原版 exe 写死、引擎集中保留（engine.c 顶部集中区，注明出处）：
窗口几何 {0,390,800,600}、文本 x210（EV 150）/y456、行高26、字号24px、
框图 SYSG001、TITLE_A SYSG101/102/103、TITLE_B SYSG300/301、
BOOK_SEL SYSG610/600 与 chip/源矩形表、MSG 颜色
（暖白 FFF0E6E6 / 【俺】青 FF80F0F0）、名字格式 #F【名字】#F。

已实现：
- logo/主菜单 chip、悬停态、MENU_BTN 说明文（flags 0x1000，
  mode0 (235,500)/mode1 (60,525)，色 FAFafa）。
- BG/CHARA/SPRITE+ANIM/BG_FADE/MASK 图层与槽位清除
  （BG 清 slot2/3，保留脸图/MASK；SPRITE 只加载、ANIM 显示）。
- 对话框框图+名字+正文+#B 第二流（y508）+等待光标 SYSG013
  (690,540) 25x25 四帧。SYSG001M 原版只加载不绘制，不画是对的。
- TITLE_A 读档：SYSG102 面板、5 页×20 槽、槽号/章节条/日期、
  页签、返回、确认框；存档经壳层回调（iOS Documents/saves、
  Linux exe 同目录 saves，100 槽，前4槽与小菜单共用）。
- TITLE_B 设置：4 滑杆（主/BGM/语音/SE）、3 音频开关、全屏/窗口、
  单选组 A/B、五字节开关、返回；坐标/源矩形按 exe 表。
- BOOK_SEL 六书：普通/悬停交叉淡化、说明文条图 (313,278) 淡入淡出、
  点选写 V[51]。
- EFFECT 交叉/掩膜阈值（软边64）/淡入黑白/淡出/压暗/震动。

未实现/近似（逐项）：
- TITLE_A 章节条：自定存档未存章节，壳层回调 chapter=-1 时不画；
  日期取文件修改时间，非原版存档内日期。读档失败只显示状态行。
- TITLE_B 单选组 A/B 与字节16/12/5/11 语义标签在 SYSG300 美术内，
  exe 无字符串：A 推测文字速度、B 推测自动速度，其余只保存回显；
  字节6 确证光标 warp 开关。右键不应用语义未做（触屏只有确认返回，
  滑杆/开关实时生效）。全屏开关 iOS 只记录，Linux 未切换窗口模式。
- BOOK_SEL 光晕/粒子动画未做（224 光晕面与 16 粒子，函数 0x41ed50）；
  悬停音效 nse612/lse532 未接。
- 窗口 6 按钮已逆（表 0x45f910/948/980）：1 AUTO/2 SKIP/3 backlog/
  4 SYSG400 画面/5 读槽103/6 存槽103，src=(srcX,25+17*state)，
  BTN_EN 只 gate btn4/6。已绘制+点按；backlog 历史已记录、呈现未逆完；
  SYSG400/401/402 散布图块细节未做，只画 SYSG400 点击退出。
- EFFECT 26/30/31/68/85/86 像素模式近似；ANIM 阻塞/alpha/黑填
  已按 exe 实现，模糊半径与 type10 视觉未做（alpha 近似）。
- MOVIE(186) BG 平移、THUMB(245) 缩略图已实现；选择肢按 0x45FB40 坐标表 x170、SYSG002 底图/SYSG003 光晕呼吸、命中内缩、选中 sse001。
