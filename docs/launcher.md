# 启动界面与 game.ini

`game/` 下每个子文件夹是一个游戏，文件夹里的 `game.ini` 指定游戏名、
封面、引擎、入口脚本、编码等。代码不硬编码任何具体游戏名/资源名：
加游戏 = 加文件夹，不改代码。只有一个游戏时直接启动、不显示列表
（旧平铺行为零变化）；多个游戏时启动先出列表（封面 + 名字卡片，
点按/方向键 + A/回车选中，滚轮/滑动滚动）。

## 目录布局

```
game/
  <游戏A>/            文件夹名 = 游戏 id（存档隔离与 --game 用）
    game.ini
    cover.bmp         封面（ini 的 cover 指定，可选）
    SCR.pak GRP.pak BGM.pak SE.pak VOICE.pak chs.pak   (GsWin2 例)
    font.atlas        可选，文字图集
  <游戏B>/
    game.ini
    *.dat             GsWin5 的 DataPack5 包（文件名不限，按包头认）
```

旧形态全部兼容，不必改现有数据：

- **平铺**：pak 直接放 `game/` 根（无 ini）→ 按包头探测生成一项。
- **子文件夹无 ini**：含可探测 pak 的子文件夹自动生成一项
  （名字 = 文件夹名，引擎按包头，入口/编码走默认）。
- **根目录 game.ini**：`game/` 本身即一个游戏（单游戏 bundle 形态），
  此时不再扫描子目录。
- **单游戏 + 平铺覆盖**：恰有一个 ini/自动游戏且另有平铺 pak 时，
  平铺目录并入该游戏作为额外资源根（旧 bundle + 数据目录合并行为）；
  多个游戏时平铺独立成一项，自己选。

## game.ini 格式

UTF-8，`;`/`#` 注释，`[game]` 节（无节头也认，其他节的键忽略），
未知键忽略（向前兼容）。全部键可选：

```ini
[game]
name        = 示例游戏 Example   ; 显示名，缺省为文件夹名
description = 外传               ; 卡片副标题，可选
engine      = gswin2             ; gswin2 | gswin5 | 2 | 5 | auto
                                 ; 缺省/auto = 按包头探测
                                 ; (GswSys PACK 2.0 / OGS2 PACK 1.0 -> GsWin2，
                                 ;  DataPack5 -> GsWin5)
entry       = TITLE              ; 入口脚本名，缺省 = 引擎默认入口
                                 ; (GsWin2 默认 TITLE 优先)
encoding    = cp932              ; cp932(shift_jis) | cp936(gbk) | utf-8
                                 ; 指定后优先于 System.sav 旧设置
cover       = cover.bmp          ; 封面相对路径（游戏文件夹内）
order       = 0                  ; 排序权重，小者靠前；同值按名字
hidden      = 0                  ; 1 = 不进列表（仍可 --game <id> 启动）
save_dir    = example            ; 存档子目录名，缺省 = 文件夹名
```

取值非法（engine/encoding 不认识、cover 路径穿越 `../`、entry 含
路径分隔符等）整份 ini 跳过并记录错误（壳层日志打印），不影响
其他游戏。`name`/`description` 按 UTF-8 显示。

封面：Linux/核心帧缓冲列表认 24/32bpp 未压缩 BMP 与 GsWin GRP 图
（建议 BMP，任意尺寸，卡片内等比裁切填满）；iOS 原生列表用
UIImage 解码，png/jpg/bmp 均可。无封面画占位色块 + 名字。

## 资源根与覆盖顺序

壳层按低→高优先扫描多个 `game/` 根，同 id 游戏高优先根整体替换，
平铺项多根累积；选中游戏后按根顺序加载 pak（后加入覆盖先加入，
`chs.pak` 覆盖优先由核心保证，与旧行为一致）：

- Linux/PortMaster：`~/.local/share/opengswin/game/`（或
  `$XDG_DATA_HOME/opengswin/game/`）→ exe 同目录 `game/` →
  `--game-dir <目录>`。
- iOS：bundle `game/` → Documents 根平铺 pak → `Documents/game/`。

散文件兜底（iOS 包外 `BGM/<name>` 等）在选中游戏的资源根内找，
高优先根先找。`font.atlas` 从选中游戏资源根加载（后根覆盖）。

## 存档隔离

- 单游戏/平铺：旧位置不变（Linux `saves/`，iOS `Documents/saves/` +
  `Documents/System.sav`）。
- 多游戏：各进 `saves/<save_dir>/`（含 `System.sav`、`SAVE/MSRF.DAT`），
  互不串档。旧平铺位置的存档仍可迁移读取，写入进本游戏目录。

## 选中启动（引擎分发）

核心 `ogs_launcher_launch()` 按 `engine` 分发到壳层回调：
GsWin2 走现有 `ogs2_engine` 全功能路径（重建引擎、加载该游戏全部
资源根、应用 ini 编码、按 entry 启动）。GsWin5 在 iOS 壳已真接
core/gswin5 后端：资源根低→高、本层（depth 0 防串包）收全部
DataPack5，含入口脚本（ini `entry`，缺省 `SysEntry`）最高优先者
作脚本包、其余作资源包（`ogs5_backend_attach_paks`），
update/tap/cancel/wheel/hover/音频/帧缓冲全走后端 99 opcode
接线；编码缺省 CP936（ini 可改）。GsWin5 存档为进程内快照
（脚本存读 + 折叠菜单快存/快读），原版 `data%03d.sav` 段互转
未实现，不落盘。Linux 壳 GsWin5 仍是提示留在列表的 stub。
启动失败回列表并显示中文原因 + 重新扫描；折叠菜单可返回列表
（当前游戏退出，单游戏也停在列表不自动重启动）。

## 核心接口（core/include/ogs_launcher.h）

纯 C99、无平台 API，低配触屏设备可直接用：

- `ogs_launcher_scan()`：壳层供目录枚举/读文件/读文件头回调
  （Linux dirent、iOS NSFileManager、测试内存文件系统），
  核心做扫描、ini 解析、包头探测、多根合并；
  `ogs_launcher_finalize()` 排序与单游戏合并。
- `ogs_launcher_ui_*`：列表逻辑（网格卡片、选中、滚动、点按命中、
  卡片矩形供壳层叠原生文字）+ RGB565 帧缓冲绘制
  （封面回调供已解码图，图集可空）。
- `ogs_launcher_cover_decode()`：BMP/GRP 封面解码。
- 条目上限 64 游戏、每游戏 4 资源根；`ogs_launcher_list` 约 200KB，
  请堆分配。

Linux 壳另有 `--list-games`（打印 id/名字/引擎后退出）与
`--game <id>`（跳过列表直启指定游戏，PortMaster/脚本用）。

测试：`tests/launcher_test.c` 合成内存文件系统覆盖 ini 解析、
多游戏扫描、平铺/合并/替换、启动分发、列表 UI、封面解码，
`make test` 一并跑。
