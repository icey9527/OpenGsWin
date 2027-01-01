# 参考工程清单（2027-01-01 核查）

用途：学方法，不抄代码。许可证为 2027-01-01 用 GitHub API 核对的仓库
SPDX 标识；`NOASSERTION` 表示 GitHub 未识别出许可证，默认按“不可复制
代码”处理。GPL 工程只看思路/行为结论，不搬代码进本仓库；真要借代码
先单独确认许可证兼容与署名。

## 一、同类 VN 引擎重实现（最值得学方法）

| 工程 | 许可证 | 学什么（对应 OpenGsWin 的问题） |
|---|---|---|
| [nunuhara/xsystem4](https://github.com/nunuhara/xsystem4) | GPL-2.0 | C 写 AliceSoft System4 重实现；兼容性表逐游戏标注可玩程度；核心与 HLL 库分层。对应：opcode 普查后按“实际用到”实现、兼容状态如实标注不夸大。 |
| [nunuhara/libsys4](https://github.com/nunuhara/libsys4) | GPL-2.0 | AFA 归档：mmap 与流式双模式、哈希索引懒建（首次查找才建表）、exists 检查不加载。对应：启动慢——pak 只读索引、条目按需读，不要整包读进内存。 |
| [kichikuou/xsystem35-sdl2](https://github.com/kichikuou/xsystem35-sdl2) | GPL-2.0 | C+SDL2 多平台 System3.x；中日文与虚拟按键。对应：低配 SDL 壳、触屏虚拟键的取舍。 |
| [YuriSizuku/OnscripterYuri](https://github.com/YuriSizuku/OnscripterYuri) | GPL-2.0 | ONScripter 多平台（Win/Linux/Mac/Android/Web/RetroArch，PSV 另仓）；Web 版懒加载异步取资源、存档 zip 导入导出、移动 Web 触摸菜单。对应：资源懒加载、存档互通、触屏菜单。 |
| [xmoezzz/siglus_rs](https://github.com/xmoezzz/siglus_rs) | MPL-2.0 | Rust 重实现 UK2/AVG32/RealLive/SiglusEngine，多代引擎共后端；有实验性 PS Vita 移植（vpk）。对应：GsWin2/GsWin5 共核心分文件夹、多代格式共存、PSV 打包形态。 |
| [kagaminehaku/OpenShiina](https://github.com/kagaminehaku/OpenShiina) | GPL-3.0 | ShiinaRio 重实现，兼容清单 164 游戏逐个标注、引擎版本 2.02–2.50、WARC 1.0–1.7；不含游戏数据。对应：版本矩阵+兼容清单写法、工具与播放器分离。 |
| [krkrsdl2/krkrsdl2](https://github.com/krkrsdl2/krkrsdl2) | MIT | 吉里吉里2/Z 的 SDL2 移植。对应：SDL 壳如何承载脚本 VM 与插件式功能；MIT 相对宽松但仍不直接抄。 |
| [CommitteeOfZero/impacto](https://github.com/CommitteeOfZero/impacto) | ISC | MAGES. 引擎重实现。对应：单引擎深挖、演出/特效按原版行为对齐的方法。 |
| [Shizuku-in/cmvs-rs](https://github.com/Shizuku-in/cmvs-rs) | Apache-2.0 | Purple CMVS/CVNS 跨平台重实现。对应：新引擎接入时先普查脚本实际用到的命令再实现。 |
| [denisoa/suika2](https://github.com/denisoa/suika2) | NOASSERTION | C 写跨平台 VN 引擎（原创引擎非重实现）。对应：纯 C 核心的体量控制；许可证未识别，只看结构。 |

## 二、多引擎聚合 / 启动器（学识别与分发，不学体积）

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [AetherKiri/Aether](https://github.com/AetherKiri/Aether) | GPL-3.0 | Godot 壳 + 多运行时 provider ABI，按游戏标记选引擎；上游对照表（fork 与原仓一一对应）。对应：launcher 按 ini/magic 选 GsWin2/5 的分发思路；体积大，不适合低配，只学分发。 |
| [Project-Shinkirou/ShinkiEMU](https://github.com/Project-Shinkirou/ShinkiEMU) | Apache-2.0 | 引擎族识别、库管理、三语 UI、手柄导航；明说“识别出引擎不等于能通关”。对应：启动列表、识别与可玩状态分开标注。 |
| [SIRENA-Core/Tyranor-Next](https://github.com/SIRENA-Core/Tyranor-Next) | GPL-3.0 | 安卓多引擎聚合，扫目录识别引擎、外部模块 APK。对应：安卓端游戏库扫描与引擎选择 UX。 |
| [hitode-project/hitode](https://github.com/hitode-project/hitode) | GPL-3.0 | 在 Mac/iPhone/iPad/Android 跑原版 Windows VN（Wine 路线，与我们重写路线对照）。对应：哪些问题是 Wine 路线特有、重写路线可避开。 |

## 三、通用引擎重实现方法论

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [scummvm/scummvm](https://github.com/scummvm/scummvm) | GPL-3.0 | 引擎插件化、游戏检测表（文件+哈希）、后端抽象、兼容性分级。对应：检测不误报、引擎与平台后端分离、状态分级标注。 |
| [EasyRPG/Player](https://github.com/EasyRPG/Player) | GPL-3.0 | RPG Maker 2000/2003 解释器，多平台含低配掌机。对应：脚本解释器在低配设备上的帧节拍与资源缓存。 |
| [renpy/renpy](https://github.com/renpy/renpy) | NOASSERTION（仓库级） | 回滚/历史屏/跳过/自动的成熟交互定义。对应：backlog 触屏——见下节。 |

## 四、触屏 backlog / 回滚交互（移动端原版按键适配）

- Ren'Py 默认：滚轮上/PageUp 回滚、滚轮下前进；触屏有
  “Rollback Side”——点屏幕左/右侧回滚，移动端默认开一侧、桌面默认关，
  可在设置里改/关；安卓返回键/返回手势回滚。
  参考：[Ren'Py 偏好变量](https://nightly.renpy.org/doc/preferences.html)、
  [Ren'Py 最新版说明](https://www.renpy.org/latest.html)。
  学法：单指就能退/回，不依赖双指；给用户可调开关防误触；
  返回键优先做“退一层”而不是退出游戏。
- 对 OpenGsWin 的落点：backlog 单指下滑或点空白退出、安卓返回键退出
  backlog、双指保留为备选；进入/退出不破坏原版压暗呈现与条目语音重播。

## 五、PSV homebrew

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [vitasdk/vdpm](https://github.com/vitasdk/vdpm) | LGPL-2.1 | VitaSDK 安装与包管理。对应：CI 里装工具链的标准姿势。 |
| [wetor/ONScripter-jh-PSVita](https://github.com/wetor/ONScripter-jh-PSVita) | GPL-2.0 | ONScripter-jh SDL2 的 PSV 分支，游戏放 `ux0:/data/ONScripter/<游戏>/`。对应：VN 引擎在 PSV 的目录约定、SDL2-Vita 依赖组合、vpk 打包。 |
| [SonicMastr/renpy-vita](https://github.com/SonicMastr/renpy-vita) | MIT | Ren'Py 原生 PSV 移植；明说加载慢/图片卡顿是硬件限制、内存吃紧。对应：低配预期管理、资源预转换而非运行时硬扛。 |
| [Grimiku/RenPy-Vita-8](https://github.com/Grimiku/RenPy-Vita-8) | MIT | Ren'Py 8 / Python3.11 的 PSV 更新版。对应：工具链版本漂移的坑，构建说明要锁版本。 |
| [kaysenour/TinyBunny-Vita](https://github.com/kaysenour/TinyBunny-Vita) | MIT（其自有代码，README 声明） | 单游戏 PSV 移植：PC 转换器预处理资源 + vpk，`main.c` 管启动/内存/LZ4 包读取/时钟。对应：启动与内存预算写进壳、资源离线转换。 |
| [liclac/VNPSP](https://github.com/liclac/VNPSP) | NOASSERTION | PSP 上 VNDS 解释器，游戏放 `ms0:/novels/`。对应：掌机 VN 的极简目录与解释器形态；完成度低，只看形态。 |

## 六、PS2 homebrew

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [ps2dev/ps2dev](https://github.com/ps2dev/ps2dev) | MIT | PS2 开发环境总仓：工具链/ps2sdk/ps2sdk-ports/gsKit/ps2-packer，含 Docker 镜像与预编译工具链。对应：CI 用容器镜像出 ELF 的标准路线。 |
| [ps2dev/ps2sdk-ports](https://github.com/ps2dev/ps2sdk-ports) | NOASSERTION（各 port 许可证不一） | SDL/SDL_mixer/SDL_ttf/zlib 等库的 PS2 移植。对应：能复用 SDL 壳的程度、哪些要自己写；逐库查许可证。 |
| [libsdl-org/SDL](https://github.com/libsdl-org/SDL) | Zlib | SDL 本体，含 PS2 后端（帧缓冲默认 640×448 等 hint）。对应：800×600 画面在 PS2 上的缩放与帧缓冲选择。 |

PS2 落点提醒：32MB 内存、EE+GS、pak 放硬盘/U盘、字体预生成图集；
先出画面再流式读资源，不要整包进内存。

## 七、启动优化 / 资源加载

- libsys4 AFA（见上）：mmap 零拷贝随机访问 vs 流式低内存双模式，
  索引懒建，存在性检查不加载。Windows 上 mmap 有文件锁定问题需单独处理，
  正好对应我们 Windows 先出窗+mmap 的改造要验证的点。
- OnscripterYuri Web 懒加载：异步取资源不阻塞音频。对应：BGM/SE/VOICE
  延后或后台加载，首帧先出。
- 通用原则（多工程共识）：启动只读索引与必需脚本；封面/图集只在列表
  需要时加载；单游戏直启跳过列表资源；先建窗显示加载中再扫目录。

## 八、格式/解包工具（查 GsWin 格式时对照）

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [morkt/GARbro](https://github.com/morkt/GARbro) | MIT | VN 资源浏览器，含 GsWin 包格式支持。对应：包格式字段对照。 |
| [nanami5270/GARbro-Mod](https://github.com/nanami5270/GARbro-Mod) | MIT | GARbro 分支，含 ArcGsPack。对应：GsWin2 包索引/XOR+LZSS 对照。 |
| [julixian/MyVisualNovelTransTools](https://github.com/julixian/MyVisualNovelTransTools) | NOASSERTION | 含 GsWin2ArchiveTool。对应：格式对照；许可证未识别，不抄代码。 |
| [yundehuohua/GalForge](https://github.com/yundehuohua/GalForge) | MIT | 通用 galgame 解包与立绘合成，含 GsWinFormats。对应：格式层对照。 |

## 九、给 OpenGsWin 的直接结论

1. 方法顺序照旧：先普查脚本实际用到的 opcode，再实现；兼容/完成状态
   逐项标注，不用“测试绿”冒充真机完成（xsystem4/OpenShiina/ScummVM）。
2. 启动：索引懒建 + 条目按需读 + 先出窗（libsys4/OnscripterYuri）。
3. 触屏 backlog：单指退出 + 返回键退一层 + 可调防误触（Ren'Py）。
4. PSV：VitaSDK+vpk、游戏目录约定、资源预转换、内存预算写进壳
   （ONScripter-jh-PSVita/TinyBunny-Vita/siglus_rs 的 vita 移植）。
5. PS2：ps2dev 容器 CI、SDL 后端或 gsKit 二选一先验证、32MB 预算。
6. 许可证：GPL 工程只学方法；MIT/ISC/Apache/MPL 也先确认再借，
   并保留署名；NOASSERTION 按不可复制处理。

## 十、更多 VN / 对话引擎（2027-01-01 扩充核查）

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [eglaysher/rlvm](https://github.com/eglaysher/rlvm) | GPL-3.0 | RealLive 克隆。对应：多代 VisualArt's 引擎行为对照、脚本 VM 与演出分离。 |
| [ogapee/onscripter](https://github.com/ogapee/onscripter) | GPL-2.0 | ONScripter 本家。对应：右键菜单/backlog/快进等原版交互的源头形态。 |
| [chronotrig/ponscripter-fork-wh](https://github.com/chronotrig/ponscripter-fork-wh) | GPL-2.0 | Ponscripter 分支。对应：西文排版与字宽处理、菜单本地化。 |
| [krkrz/krkrz](https://github.com/krkrz/krkrz) | NOASSERTION | 吉里吉里Z 本家。对应：TJS 脚本与插件边界；许可证未识别，只看行为。 |
| [ShikemokuMK/tyranoscript](https://github.com/ShikemokuMK/tyranoscript) | NOASSERTION | 浏览器/iOS/Android VN 引擎。对应：移动端菜单按钮与存读档 UI 形态。 |
| [Monogatari/Monogatari](https://github.com/Monogatari/Monogatari) | MIT | Web VN 引擎。对应：触屏菜单、回滚、设置屏的现代 Web 做法。 |
| [YarnSpinnerTool/YarnSpinner](https://github.com/YarnSpinnerTool/YarnSpinner) | MIT | 对话脚本编译器+运行时。对应：脚本与演出解耦、选项/变量模型。 |
| [inkle/ink](https://github.com/inkle/ink) | MIT | 交互叙事脚本语言。对应：存档状态序列化、回滚快照思路。 |

## 十一、低配重实现方法论（非 VN，学体量与掌机移植）

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [diasurgical/DevilutionX](https://github.com/diasurgical/DevilutionX) | NOASSERTION | Diablo 重实现，移植到大量低配/掌机平台。对应：同一核心多壳、资源外置、触屏/手柄双输入。 |
| [alexbatalov/fallout2-ce](https://github.com/alexbatalov/fallout2-ce) | NOASSERTION | Fallout 2 社区版 SDL 移植。对应：老游戏原资源+新壳、缩放与字体处理。 |
| [OpenXcom/OpenXcom](https://github.com/OpenXcom/OpenXcom) | GPL-3.0 | X-COM 克隆。对应：原数据文件识别、模组覆盖层（类 chs.pak 覆盖）。 |
| [OpenRCT2/OpenRCT2](https://github.com/OpenRCT2/OpenRCT2) | GPL-3.0 | RCT2 重实现。对应：逐函数逆向+回归测试的长期维护方式。 |
| [XProger/OpenLara](https://github.com/XProger/OpenLara) | BSD-2-Clause | 古墓丽影引擎，含大量老主机移植。对应：极低配平台的渲染降级与内存预算。 |
| [ioquake/ioq3](https://github.com/ioquake/ioq3) | GPL-2.0 | Quake III 社区版。对应：平台层抽象的经典分层。 |
| [libretro/RetroArch](https://github.com/libretro/RetroArch) | GPL-3.0 | 多平台前端，含 PSV/PS2。对应：手柄菜单导航、存档/设置统一 UX；体积大只学 UX。 |

## 十二、顶边菜单 / 下拉调出（原版 PC 顶边悬停的移动端等价物）

- 原版 GsWin：鼠标移到屏幕上边缘弹出菜单栏（用户实测）。桌面端保留
  顶边悬停；手机/PSV 改从顶边下拉调出；掌机/PS2 用按键（Start/Select）。
- Ren'Py quick menu：常驻小按钮条（回滚/跳过/自动/存读/设置），移动端
  不依赖悬停。对应：下拉菜单里放什么、误触防护。
- Monogatari/TyranoScript：移动端用固定菜单按钮展开全屏菜单。
  对应：下拉展开动画与点空白收起。
- ONScripter：右键出菜单，触屏版改长按/菜单键。对应：无右键平台的
  等价手势选择要写进说明、给备选。
- 落点：下拉手势只在顶边起始区触发、与 backlog 上滑不冲突；
  菜单内容与原版顶栏一致，不自创功能。

## 十三、字体 TTF / 字库

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [libsdl-org/SDL_ttf](https://github.com/libsdl-org/SDL_ttf) | Zlib | SDL 的 TTF 渲染（FreeType 后端）。对应：PSV 内置思源黑体原生分辨率叠字就是这条路。 |
| [freetype/freetype](https://github.com/freetype/freetype) | NOASSERTION（实际 FTL/GPL 双授权，GitHub 未识别） | 字形光栅化本体。对应：按目标像素渲染、字形缓存、hinting 取舍。 |
| [nothings/stb](https://github.com/nothings/stb) | NOASSERTION（stb_truetype 为 MIT/公有领域双授权） | 单头文件 TTF 解析+光栅化。对应：PS2 等无 FreeType 环境的极简方案评估。 |
| [Chlumsky/msdf-atlas-gen](https://github.com/Chlumsky/msdf-atlas-gen) | MIT | MSDF 图集生成。对应：图集方案要缩放不糊时的升级路线。 |
| [harfbuzz/harfbuzz](https://github.com/harfbuzz/harfbuzz) | NOASSERTION（实际 MIT 式） | 文本塑形。对应：复杂脚本才需要；中日文全角排版可不用，避免体积。 |
| [notofonts/noto-cjk](https://github.com/notofonts/noto-cjk) | NONE（字体本身 OFL-1.1） | Noto CJK 全量字库。对应：PSV 内置 font.ttc 来源与 OFL 署名。 |
| [adobe-fonts/source-han-sans](https://github.com/adobe-fonts/source-han-sans) | NOASSERTION（字体本身 OFL-1.1） | 思源黑体。对应：同上，SC 字形优先。 |
| [lxgw/LxgwWenKai](https://github.com/lxgw/LxgwWenKai) | OFL-1.1 | 霞鹜文楷。对应：可选字体风格参考，非默认黑体。 |
| [fonttools/fonttools](https://github.com/fonttools/fonttools) | MIT | 字体子集化/格式转换。对应：PS2 图集预生成、码表生成流水线。 |

原则：全量 TTF + 按需光栅化优先于子集图集；图集只在无 TTF 渲染的
平台（PS2）用，且生成分辨率要高于显示分辨率。微软雅黑/系统黑体无
再分发授权，不内置；思源/Noto OFL 可随包附许可证分发。

## 十四、PSV / PS2 补充

| 工程 | 许可证 | 学什么 |
|---|---|---|
| [xerpi/libvita2d](https://github.com/xerpi/libvita2d) | MIT | PSV GPU 2D 库，含 PGF/TTF 字体。对应：SDL 之外的贴帧/叠字备选。 |
| [Rinnegatamante/vitaGL](https://github.com/Rinnegatamante/vitaGL) | LGPL-3.0 | PSV OpenGL 包装。对应：GPU 贴帧与缩放质量。 |
| [TheOfficialFloW/VitaShell](https://github.com/TheOfficialFloW/VitaShell) | GPL-3.0 | PSV 文件管理器。对应：ux0 目录约定、系统字体 PGF 用法。 |
| [Rinnegatamante/vitaQuake](https://github.com/Rinnegatamante/vitaQuake) | GPL-3.0 | Quake PSV 移植。对应：老引擎在 PSV 的输入/性能取舍。 |
| [vitasdk/samples](https://github.com/vitasdk/samples) | NONE | VitaSDK 官方示例。对应：触屏/按键/音频最小示例核对。 |
| [ps2dev/gsKit](https://github.com/ps2dev/gsKit) | NOASSERTION | PS2 GS 绘图库。对应：不用 SDL 时的贴帧/纹理格式。 |
| [ps2dev/ps2sdk](https://github.com/ps2dev/ps2sdk) | NOASSERTION | PS2 SDK 本体。对应：IOP 驱动、mass 存储、audsrv。 |
| [ps2homebrew/Open-PS2-Loader](https://github.com/ps2homebrew/Open-PS2-Loader) | AFL-3.0 | PS2 游戏/应用加载器。对应：ELF 启动与设备驱动加载顺序。 |
| [ps2homebrew/wLaunchELF](https://github.com/ps2homebrew/wLaunchELF) | NOASSERTION | ELF 加载器/文件浏览器。对应：用户侧启动方式与路径约定。 |
| [ps2max32/neutrino](https://github.com/ps2max32/neutrino) | AFL-3.0 | PS2 设备模拟加载器。对应：mass/硬盘后端差异。 |
| [ps2dev/ps2-packer](https://github.com/ps2dev/ps2-packer) | GPL-2.0 | ELF 打包压缩。对应：PS2 包体积。 |
