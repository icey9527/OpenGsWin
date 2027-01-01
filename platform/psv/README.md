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
  Start/Select 系统菜单，方向键选择，L/R 滚轮（回想翻页等）。
- 触屏：点按推进/点按钮，长按或双指点按取消，上滑进回想，
  下滑推进（同移动端映射）。

## 正文字体

PSV 无系统字体叠加，正文靠字形图集。vpk 内置 CP936 子集图集
（GB2312+假名+全角，CI 用 `make_font_atlas.py` + Noto CJK 生成，
`app0:font.atlas` 兜底），汉化版开箱可读。日文原版（CP932）或
想换字体：用 `tools/make_atlas.py 字体 chars.txt font.atlas
--encoding cp932` 生成后放游戏目录，优先于内置。菜单语言/编码
在系统菜单里调，存 `opengswin.cfg`。

## 本地构建

```sh
vdpm install sdl2
mkdir -p build/psv
python3 platform/psv/make_font_atlas.py <NotoSansCJK.ttc> build/psv/font.atlas
cmake -B build/psv -S platform/psv \
  -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
cmake --build build/psv   # build/psv/OpenGsWin.vpk
```

未真机验证项：SDL2 触屏/按键映射、音频输出、ux0 读写与建目录、
960×544 缩放观感、图集正文基线。
