# logo 根因与 UI 透明模式（fix/logo-ui-modes）

## logo：每冷启动都播，G100 才是首运行

确证链：exe 初始化读 System.sav 后清 `G[70..79]=0` → 进 TITLE
脚本 → 脚本 `IF G70==0` 播 SYSGLOGO 后置 `G70=1` → ENTRY →
`G[100]==0` 首运行置 1 跳 MAINLOOP 进正篇（OP，不经菜单）；
`G[100]==1` 时 logo 后进主菜单。

旧结论「logo 仅首运行、System.sav 持久化 G70 后不再播」错误，
docs 三处已更正：`logo-all-audit.md`、`fidelity-notes.md` 入口
节、`continue-polish.md` logo 条。

实现：`orig_system_load` 与 legacy（OGS2SYS1）读入成功后统一
`system_load_clear_logo_flags` 清 G70..79，并把
`sys_flags_saved` 同步为读入后位图（G70 清、G100 原样）；
update 只在 G70/G100 **新置位**时落盘，清位只同步位图不写盘，
避免读入后/重播清位后连写 System.sav。折叠菜单「重播 logo」
仍只清 G70 回 TITLE。

回归：engine_test 合成 orig+legacy 读入清零/保留 G100/不连写；
真 SCR 二次运行不点按先 logo 357 帧后出主菜单、落盘恰一次。

## UI 透明：删启发式，逐调用点写死原版模式

删 `blit_trans`/`blit_rect_trans`（按图有无 alpha 平面在 alpha/
色键间二选一）。新增 render 原语：仅全局 alpha
`ogs2_fb_blit_rect_global_alpha`、仅全局加算
`ogs2_fb_blit_rect_global_add`（均忽略像素 alpha 平面）、
alpha-test `ogs2_fb_blit_rect_alpha_test`（alpha==0 跳过、其余
不透明拷贝、无 alpha 平面全不透明）；色键补 alpha==0 跳过。

| 调用点 | 模式 |
|---|---|
| 窗口框 SYSG001 | 逐像素 alpha；无 alpha 平面时色键（见下更正） |
| 窗口按钮 / 等待光标 SYSG013 | 色键 |
| chip / THUMB | 三态：矩形(0x10000000)不透明、alpha(0x20000000)逐像素 0x21、其余色键（2026-12-31 自查更正，见 selfcheck-trans.md） |
| TITLE_A 面板 / 页签 / 章节条 / 返回 | 不透明 |
| TITLE_A 数字 / 日期分隔符 | 色键 |
| TITLE_A 确认框（同 SYSG500 美术） | 面板/文字条 alpha-test（无平面色键）；是/否按钮 chip 不透明 |
| TITLE_B 全部（滑块/开关/单选/返回） | 不透明 |
| 背景（TITLE/BOOK 系统背景、SYSG400 底图） | 不透明 |
| BG | 不透明，ANIM 淡变仅全局 alpha |
| BOOK 说明条 | 仅全局加算 |
| SYSG400 说明条 | 仅全局 alpha |
| SYSG400 退出 chip | 不透明 |
| SYSG400 图块 | alpha-test（悬停脉冲加算不变）；无 alpha 平面时色键 |
| backlog 面板 SYSG012 | alpha；无 alpha 平面时色键 |
| backlog 箭头 | 逐像素 alpha；无 alpha 平面时色键 |
| backlog 拇指 | 色键 |
| SYSG500 面板/文字条 | alpha-test；无 alpha 平面时色键（是/否按钮 chip 不透明） |

层序修正：选择肢 glow（SYSG003 加算）移到文字之上
（底图→文字→glow）；SYSG400 激活门控全部下层（BG/sprite/
chip/THUMB/BOOK/TITLE/窗口/脸图/按钮/文本/光标/选择肢不合成，
不靠底图遮盖）；backlog 保留窗口层（框图/脸图/按钮/文本照画，
条目与滚动条压其上，等待光标仍不画）。

回归：render_test 混合图集（色键色/非色键色 × alpha 0/128/255）
逐原语像素断言 + 新原语极端坐标；ASan 全量真 SCR 测试见提交
说明。

## 更正（真机：对话框纯黑、透明失效）

上表「窗口框逐像素 alpha」写死后真机对话框整框纯黑。根因：
SYSG001 透明不在 alpha 通道——GRP 加载器 8/24bpp alpha 字节
恒 0、32bpp 原样（伪C FUN_0042b329/42bd60/42bdc0），解码把
alpha 全零平面丢弃；无平面时 `ogs2_fb_blit_alpha` 的不透明
兜底（为 CHARA alpha 全零立绘保留，真机已验证）把 800x210
框图整块贴黑，色键 (0,0)（FUN_0042b970）才是这张图的透明
编码。修：alpha 类 UI 面（SYSG001、SYSG012 面板/箭头、
SYSG500/TITLE_A 确认框、SYSG400 图块）按数据分流——有 alpha
平面走原 alpha/alpha-test 模式，无平面走色键；脸图/覆盖层
不变。engine_test `test_window_frame` 三形态像素回归：
24bpp / 32bpp alpha 全零内区透出 BG、边框非黑、脸图与文本
在框上；32bpp 内区 a128 半透混合不被色键误杀。
