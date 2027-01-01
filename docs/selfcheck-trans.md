# 界面透明模式+图层顺序自查（fix/selfcheck-trans）

逐绘制调用点对 GsWin2 伪 C 贴图分发 `FUN_00428360` 的 mode
常量核对。mode 编码：低 nibble 0 不透明 / 1 仅全局 alpha /
2 仅全局加算；`0x20` 逐像素 alpha（`0x20` alpha-test、
`0x21` 逐像素、`0x121` 逐像素×全局、`0x122` 逐像素加算×
全局）；`0x10000000` 色键；`0x2000000` 全局 alpha 表面贴；
`0x10000` 水平模糊（`0x10001` 模糊+仅全局、`0x10021` 模糊+
逐像素）。数据形态：8/24bpp 与 32bpp alpha 全零解码后均无
alpha 平面（透明编码只剩色键 (0,0)），alpha 类 UI 面按数据
分流（有平面走原 mode、无平面走色键），见 logo-ui-modes.md。

## 逐界面结论（确证=伪 C mode 常量直接读出）

| 界面/层 | 原版 mode | 现实现 | 结论 |
|---|---|---|---|
| BG | 0 不透明，ANIM 淡变 0x2000000 全局 | global_alpha | ✓ |
| CHARA 脸图 slot1 | 0x21 | blit_alpha，无平面不透明（真机已验） | ✓ |
| SPRITE/ANIM 稳态 | 0x21（FUN_00407220） | rect_alpha×全局 | ✓ |
| ANIM type1 slot7 闪烁 | 2 仅全局加算 | **修：旧逐像素加算→global_add** | 已修 |
| ANIM type2/3 模糊 | 0x10001 模糊+仅全局 | **修：旧逐像素→blur_global** | 已修 |
| ANIM type5 模糊 | 0x10021 模糊+逐像素 | blur_alpha | ✓ |
| ANIM type4 BG 淡变 | 0x2000000 全局 | bg global_alpha | ✓ |
| ANIM type10 径向 | 0x400001 | 黑底 alpha 近似（已标注） | 未做 |
| overlay slot3/BG_FADE | 场景合成 0x21；BG 表面 0x2000000 压暗 | blit_alpha×全局 | 近似，见未确证 |
| MASK 120/121 | 8bpp 索引掩膜 worker | mask_blend 索引优先 | ✓ |
| EFFECT/BG_FADE 转场 | 表面间混合/压暗/掩膜 | prev_fb blend/mask | ✓（像素变换近似已标注） |
| 对话框 SYSG001 | 0x21 | alpha/无平面色键 | ✓ |
| SYSG001M | 只加载命中不绘制 | 不画 | ✓ |
| 窗口 6 按钮 SYSG013 | 0x10000000 色键，贴入框图面 | **修：层序移到脸图/文本之下** | 已修 |
| 等待光标 SYSG013 | 色键 | rect_key | ✓ |
| 选择肢 SYSG002 底图 | 0x121 缩放 | **修：无平面色键透出（scaled_alpha_key）** | 已修 |
| 选择肢文字 | 表面 0x121 同缩放 | 逐字形缩放近似 | 近似 |
| 选择肢 glow SYSG003 | 0x122 加算，文字之上 | scaled_add（无平面跳色键） | ✓ |
| MENU chip | 三态：flags 0x10000000→0、0x20000000→0x21、其余→色键（FUN_00415b20） | **修：旧 alpha 模式误作色键** | 已修 |
| THUMB | 同 chip 三态（FUN_00416480） | 同上修 | 已修 |
| MENU 说明文 | 文字 alpha | text glyph alpha | ✓ |
| TITLE_A 背景 SYSG100/101 | 0 不透明 | blit | ✓ |
| TITLE_A 面板 SYSG102 | 0 | rect 不透明 | ✓ |
| TITLE_A 槽号/日期/分隔符 | 色键 | rect_key | ✓ |
| TITLE_A 章节条 SYSG103 | 色键（FUN_00418c40） | **修：旧不透明→rect_key** | 已修 |
| TITLE_A 页签 | 0 | 不透明 | ✓ |
| TITLE_A 返回/槽 chip | chip flags 0x11000000→0 | 不透明（槽 hover 美术未画，见未确证） | ✓/未做 |
| TITLE_A 确认面板/文字条 | 0x20 alpha-test | alpha-test/无平面色键 | ✓ |
| TITLE_A 确认是/否按钮 | chip flags 0x21100001→0 不透明 | **修：旧 alpha-test→不透明** | 已修 |
| TITLE_B 背景 SYSG300/图集 301 | 0 / chip 0x11000000→0 | 全不透明 | ✓ |
| BOOK 背景 SYSG610 | 0 | blit | ✓ |
| BOOK chip SYSG600 交叉淡化 | 0x121 | **修：无平面色键+全局（rect_alpha_key）** | 已修 |
| BOOK 说明条 | 2 仅全局加算 | global_add | ✓ |
| BOOK 光晕/粒子 | 2 / 0x102 仅全局加算 | 合成面 alpha=255 的 rect_add 等价 | ✓ |
| SYSG400 底图 | 0 | blit，门控全部下层 | ✓ |
| SYSG401 图块 | 0x20 alpha-test + 0x122 脉冲加算 | alpha-test/无平面色键；add 无平面跳色键 | ✓ |
| SYSG401 说明条 | 1 仅全局 alpha | global_alpha | ✓ |
| SYSG401 退出 chip | chip 0x21001001→0 | 不透明 | ✓ |
| SYSG402 | 8bpp 索引命中不绘制 | 不画 | ✓ |
| SYSG500 面板/文字条 | 0x20 alpha-test | alpha-test/无平面色键 | ✓ |
| SYSG500 是/否按钮 | chip 0x21100001→0 | **修：旧 alpha-test→不透明** | 已修 |
| backlog SYSG012 面板 | 整图贴 (685,40)，mode 栈值伪 C 未恢复 | alpha/无平面色键 | 未确证 |
| backlog 箭头 | 0x21 | alpha/无平面色键 | ✓ |
| backlog 拇指 | 色键 | rect_key | ✓ |
| backlog 条目文字 | 文字 alpha，窗口层保留其下 | text，层序在窗口之上 | ✓ |
| 顶部菜单条 SYSG006 | 整条 (0,0,800,28)+hover/按下源 y=56 | alpha/无平面色键 | ✓（2027-01-01） |
| GsWin5 图层 | param11 优先级小者在前；逐层 blend mode 参数未确证 | 逐像素 alpha×param17，源/目标矩形不一致缩放 | 未确证 |
| GsWin5 菜单 chip | 同上 | rect_alpha 255 | 未确证 |
| GsWin5 选择肢/消息窗 | 几何占位 | 纯色填充+文字 | 近似（已知） |

层序（保留式合成）：BG→黑填→sprite(0..7)→overlay→chip→
说明文→THUMB→BOOK(chip→光晕/粒子→说明条)→TITLE_A/B→
EFFECT 终态保留→窗口框→窗口按钮→脸图→文本→等待光标→
SYSG400（门控下层）→选择肢（底图→文字→glow）→backlog
（面板→条目→箭头/拇指）→确认框→EFFECT 转场混合。
与原版表面序（框图面含按钮→脸图→文本面→光标面）一致。

## 本轮修的漏（真机黑框同类：模式写错/兜底盖黑/顺序错）

1. chip/THUMB alpha 模式误作色键：半透明像素不透明拷贝、
   alpha 命中与绘制不一致。
2. TITLE_A 章节条不透明：条外背景色整块盖面板。
3. SYSG500/TITLE_A 确认按钮误作 alpha-test：原版 chip
   不透明，alpha0/色键区应盖住面板而非透出。
4. ANIM type1 闪烁逐像素加算：a0 区 RGB 被跳过（原版
   mode2 忽略像素 alpha）。
5. ANIM type2/3 模糊逐像素 alpha：边缘 alpha 同滤导致
   淡出形态与原版（仅全局）不同。
6. 窗口按钮画在脸图之上：原版按钮在框图面内，脸图/文本
   压其上。
7. 无 alpha 平面形态兜底盖黑/加亮：选择肢底图、BOOK
   chip 交叉淡化整矩形全局混合盖黑边；选择 glow/SYSG400
   脉冲加算把色键区整块加亮。现色键区透出/不加亮。

## 像素断言

- render_test `test_trans_modes`：blur 全局 vs 逐像素、
  rect/scaled alpha_key 无平面色键透出+非键半混合、add
  无平面色键不加亮、极端坐标。
- engine_test `test_chip_alpha_mode`：flags 0x20000000
  半透明红 chip 盖蓝半混合（非全红非透蓝）。
- 既有：window_frame 三形态、TITLE_A 面板/章节条（改
  色键断言）/确认面板、TITLE_B 滑块、BOOK 书+光晕+说明
  条、SYSG400 图块/说明条/退出、backlog、chip 矩形模式、
  BG/脸图/sprite/overlay/MASK/EFFECT 像素点。

## 未确证清单（不乱猜）

- backlog SYSG012 面板整图 mode（伪 C 栈上 mode 值未
  恢复）与源矩形右下；现 alpha/色键分流。
- overlay slot3 稳态合成：原版场景面多路贴图（0x21 /
  mode0 入转场面），保留式 blit_alpha×全局为近似；无平面
  overlay 不透明已真机验证，不改。
- GsWin5 逐层 blend mode（param 1..42 中哪项、取值表）
  与菜单 chip mode：无图音包实测，现统一逐像素 alpha；
  无平面图层 alpha=255 时整矩形不透明（BG 类正确，
  立绘类若透明编码为色键会盖边，待真数据确证）。
- TITLE_A 槽 chip hover 美术（src 0,0 不透明贴）未画；
  EFFECT 终态保留与 MENU chip 共存时清 chip 的原版行为；
  MENU 说明文与 THUMB 的相对层序。
- 色键原语额外跳过 alpha==0 非色键像素（原版 32 位精确
  色键会画出）：混合图集下为防全透明 RGB 盖下层保留，
  与原版差异已在 render_test 混合图集断言中固定。
- RGB565 量化色键/混合误差（见 render-audit.md）。
