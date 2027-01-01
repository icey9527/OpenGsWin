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
