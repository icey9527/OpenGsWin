# continue-polish 记录（2026-12-30）

基于 fix/button-effects，未合并 main。结论以伪 C `decomp.c` 为准。

## 已做

- logo/主菜单（2026-12-31 更正，旧记「首运行 logo、后续主
  菜单」错误）：exe 初始化读 System.sav 后清 G[70..79]=0，
  logo 每冷启动都播；G[100]==0 首运行 logo 后跳正篇，
  G[100]==1 logo 后进主菜单。G70/G100 新置位即时落盘
  System.sav（dd0c326，防杀进程重走首运行 OP），读入清位
  不连写。冷启动两次断言在 engine_test（二次运行先 logo
  357 帧后菜单、落盘恰一次）。真机待验。
- 菜单 chip 点按：MENU_RUN 转场 tap 跳过并处理本次点选；
  iOS touchesEnded 直达引擎（192acad）。TITLE 菜单 chip 中心 tap
  跳转断言在 engine_test。真机待验。
- TITLE_A/B 矩形：槽内容 -8px、确认条源 Y196、开关 0 极性
  （cb448db）；滑杆拖动（press+hover）、已选侧点击无声无动作
  （b74d3d5）。
- 禁则 11 项、EFFECT 88 慢 89 快、85-87 解除压暗、选择肢退出
  skip 步长（138c511）。
- 透明变黑（137bcec）：原版贴图三模式——不透明/色键（左上角
  像素，FUN_0042b970）/逐像素 alpha，另加算（模式 2）。
  8bpp 调色板 alpha 原版丢弃（FUN_0042bd60），24bpp alpha=0，
  32bpp alpha 原样；alpha 全零是无 alpha 信息不是不透明。
  render 新增色键/加算贴图、8bpp 索引平面、colorkey 字段；
  标题图集/窗口按钮/等待光标走色键（有真实 alpha 时走 alpha），
  菜单 chip 按 flags 三分支（矩形/alpha/色键）绘制与命中，
  选择 glow SYSG003 走加算（原版 0x122）。像素断言：色键区
  透出下层、加算黑像素不改变下层（render_test test_key_add）。
- SYSG001M 窗口按钮像素编号命中（b74d3d5）：8bpp 索引值 1..6
  即按钮号（FUN_00411e50），有值优先，无值/无图触屏扩张兜底。

- 原版存档（1888161）：System.sav 900B头+extra+G段、data%02d.sav
  900B头+0x5AC4结构体+V/S段+backlog段，LZSS编码器，旧
  OGS2ENG/OGS2SYS 迁移读取，壳层文件名 data%02d.sav，
  orig_save_test 逐字节断言。
- SYSG400/BOOK（ae74952）：401图块/402像素命中/说明条/脉冲
  加色、BOOK光晕面与粒子、20ms步进。
- ANIM/EFFECT（11fb865）：水平盒模糊、闪烁表、EFFECT逐类型
  量程步长/旧面快照/震动振幅/终态保留。

- backlog/已读/选择肢（90c4b6e）：环形200条预处理展开、每页3条
  上旧下新、语音条目点按重播、SYSG012箭头/滚动条；已读每脚本
  独立bitset+MSRF.DAT壳层回调、MSG推进完成标记、仅普通skip
  未读停；选择肢文字同factor缩放、glow不钳制曲线。整合时
  原版存档backlog段改接新环形结构（text/voice/两索引原样）。

## 未确证

- data 头长度字段偏移 0x338/0x33C（±4B 风险）、V/S 拼接顺序、
  System extra 段语义：需真实原版档验证。
- EFFECT opt3 速度表不在伪 C，现 ×2/×4 为猜测。
- 真机：第二次启动主菜单、chip 点按、透明图标、backlog 界面
  均待用户设备验证，测试全绿不等于真机完成。
