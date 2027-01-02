# psv（PS Vita）

VitaSDK + SDL2，复用 Linux/PortMaster 壳（`platform/linux/main.c` 的
`__vita__` 分支）与纯 C99 核心。960×544 全屏装 800×600 逻辑画面
（等比缩放，左右留边）。CI（`.github/workflows/psv.yml`，官方
`vitasdk/vitasdk` 镜像）出 `OpenGsWin.vpk`。

## 安装与放游戏

1. VitaShell 安装 `OpenGsWin.vpk`（需已破解机器）。
2. 游戏数据放（首次启动会自动建目录）：
   - `ux0:data/OpenGsWin/game/<游戏名>/`：`game.ini` + pak 文件
     （启动列表多游戏，同其他平台）；或
   - 平铺 `ux0:data/OpenGsWin/game/` 或 `ux0:data/OpenGsWin/`：
     直接放 pak，单游戏直进。
   - 也可把游戏塞进 vpk 内置（同 PC exe 同目录）：vpk 本质是
     zip，解开后按下面结构放好再重新打包（或构建时放进
     `build/psv/` 一并打包），装上直接玩：
     - `game/<游戏名>/game.ini` + pak（多游戏启动列表），或
     - pak 直接平铺在 vpk 根目录（`app0:` 当前目录，单游戏直进）。
     vpk 内结构示例：`eboot.bin`、`sce_sys/`、`font.ttc`、
     `OFL.txt` 之外加 `game/<游戏名>/…` 或根目录 pak。
     ux0 里有同名游戏时 ux0 优先（方便覆盖更新）。
3. 存档仍在 `ux0:data/OpenGsWin/saves/`（app0 只读；原版 `data%02d.sav` /
   `System.sav` 格式，与 PC 互通）；壳设置 `opengswin.cfg` 同目录。

pak 走文件后端按条目随机读（`ogs2_pak_open_file`），GRP.pak
约 300MB 不整包进内存——PSV 可用内存装不下整包。

## 操作

- 按键：× 确认/推进，○ 取消，□ 鉴赏，△ 回想（backlog），
  Start 原版顶部菜单（方向键选五项、× 执行、○ 隐藏），
  Select 壳系统菜单，方向键选择，L 滚轮上（进回想/翻页），
  R 按住快进（同 PC Ctrl，松开停；开关式快进在 Select 壳菜单里）。
- 触屏：点按推进/点按钮，长按或双指点按取消，上滑进回想，
  下滑推进，顶部边缘下拉调出原版顶部菜单（点条外/上滑隐藏）。

## 正文字体

vpk 内置全量思源黑体（Noto Sans CJK Regular，SIL OFL 1.1，
随包附 `OFL.txt`）为 `app0:font.ttc`，正文直接用 TTF：
SDL2_ttf/FreeType 按 960×544 贴屏后像素整行原生排版渲染
正文/名字/选择肢/backlog（CP936/CP932/UTF-8 均可，码表
`codepage_map.h`），【】（）等符号与基线全用字体原生度量，
不手动调；不生成字库图集文件。菜单语言/编码在系统菜单
里调，存 `opengswin.cfg`。

## 本地构建

```sh
vdpm install sdl2 sdl2_ttf freetype libpng bzip2 zlib
mkdir -p build/psv
cp <NotoSansCJK-Regular.ttc> build/psv/font.ttc
cp <OFL.txt> build/psv/OFL.txt
cmake -B build/psv -S platform/psv \
  -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
cmake --build build/psv   # build/psv/OpenGsWin.vpk
```

未真机验证项：SDL2 触屏/按键映射、音频输出、ux0 读写与建目录、
960×544 缩放观感、TTF 原生排版观感。
