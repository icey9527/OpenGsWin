# ps2（PlayStation 2）

ps2dev SDK + SDL2 官方 PS2 后端，复用 Linux/PortMaster 壳
（`platform/linux/main.c` 的 `__PS2__` 分支）与纯 C99 核心。
GS 640×448 装 800×600 逻辑画面（等比缩放，左右留边；
GS 纹理无 RGB565，贴屏前转 ABGR1555，绿色丢 1 位）。
CI（`.github/workflows/ps2.yml`，官方 `ps2dev/ps2dev` 镜像）
出 `OpenGsWin-ps2.zip`（ELF + font.atlas + 本说明）。

## 安装与放游戏

1. 解压 zip，把 `OpenGsWin.elf` 与 `font.atlas` 放到 U 盘
   `mass:/OpenGsWin/`（用 wLaunchELF / OPL 等启动 ELF）。
2. 游戏数据放（首次启动会自动建目录）：
   - `mass:/OpenGsWin/game/<游戏名>/`：`game.ini` + pak 文件
     （启动列表多游戏，同其他平台）；或
   - 平铺 `mass:/OpenGsWin/game/` 或 `mass:/OpenGsWin/`：
     直接放 pak，单游戏直进。
3. 存档在 `mass:/OpenGsWin/saves/`（原版 `data%02d.sav` /
   `System.sav` 格式，与 PC 互通）；壳设置 `opengswin.cfg`
   同目录。

PS2 只有 32MB 内存：pak 走文件后端按条目随机读
（`ogs2_pak_open_file`），GRP.pak 约 300MB 不整包进内存。
U 盘读速决定转场/语音加载速度，FAT32 即可（单文件 <4GB）。

## 操作

- × 确认/推进，○ 取消，□ 鉴赏，△ 回想（backlog），
  Start 原版顶部菜单（方向键选五项、× 执行、○ 隐藏），
  Select 壳系统菜单，方向键选择，L1/R1 滚轮
  （回想翻页等），L2/R2 按住快进。

## 正文字体

PS2 无系统字体叠加，正文靠字形图集。zip 内置 CP936 子集
图集（GB2312+假名+全角，CI 用 PSV 同款
`platform/psv/make_font_atlas.py` + Noto CJK 生成），放
`mass:/OpenGsWin/font.atlas` 兜底，汉化版开箱可读。
日文原版（CP932）或想换字体：用
`tools/make_atlas.py 字体 chars.txt font.atlas --encoding cp932`
生成后放游戏目录，优先于兜底。菜单语言/编码在系统菜单
里调，存 `opengswin.cfg`。

## 本地构建

```sh
# ps2dev/ps2dev 容器内（SDL2 需已装进 $PS2DEV/ports，
# 没有就先按 SDL README-ps2 从源码装）
cmake -B build/ps2 -S platform/ps2 \
  -DCMAKE_TOOLCHAIN_FILE=$PS2DEV/share/ps2dev.cmake
cmake --build build/ps2   # build/ps2/OpenGsWin.elf
```

未真机验证：GS 缩放观感、audsrv 出声、mass 读写建目录、
手柄映射、长时帧率。PCSX2 可先试跑 ELF（USB mass 需
在模拟器里挂载目录）。
