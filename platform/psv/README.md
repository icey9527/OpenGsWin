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
3. 存档在 `ux0:data/OpenGsWin/saves/`（原版 `data%02d.sav` /
   `System.sav` 格式，与 PC 互通）；壳设置 `opengswin.cfg` 同目录。

pak 走文件后端按条目随机读（`ogs2_pak_open_file`），GRP.pak
约 300MB 不整包进内存——PSV 可用内存装不下整包。

## 操作

- 按键：× 确认/推进，○ 取消，□ 鉴赏，△ 回想（backlog），
  Start 原版顶部菜单（方向键选五项、× 执行、○ 隐藏），
  Select 壳系统菜单，方向键选择，L/R 滚轮（回想翻页等）。
- 触屏：点按推进/点按钮，长按或双指点按取消，上滑进回想，
  下滑推进，顶部边缘下拉调出原版顶部菜单（点条外/上滑隐藏）。

## 正文字体

vpk 内置全量思源黑体（Noto Sans CJK Regular，SIL OFL 1.1，
随包附 `OFL.txt`）为 `app0:font.ttc`，SDL2_ttf/FreeType 按
960×544 贴屏后像素原生渲染正文/名字/选择肢/backlog
（CP936/CP932/UTF-8 均可，码表 `codepage_map.h`），不再经
24px 子集图集缩放。TTF 打开失败才回退 `app0:font.atlas`
（CP936 子集，CI 生成）。菜单语言/编码在系统菜单里调，
存 `opengswin.cfg`。

## 本地构建

```sh
vdpm install sdl2 sdl2_ttf freetype libpng bzip2 zlib
mkdir -p build/psv
cp <NotoSansCJK-Regular.ttc> build/psv/font.ttc
cp <OFL.txt> build/psv/OFL.txt
python3 platform/psv/make_font_atlas.py <NotoSansCJK.ttc> build/psv/font.atlas
cmake -B build/psv -S platform/psv \
  -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
cmake --build build/psv   # build/psv/OpenGsWin.vpk
```

未真机验证项：SDL2 触屏/按键映射、音频输出、ux0 读写与建目录、
960×544 缩放观感、TTF 叠字基线。
