# 壳系统菜单（移植壳菜单，非游戏内原版菜单）

游戏内原版菜单（主菜单 chip、TITLE_A/B、选择肢等）不动。
壳菜单只放移植层有用项，各端同序、同配色，与游戏金边/深色协调：
深色底 #12121C、细金边 (150,128,84)、奶油字、选中暖高亮
(52,48,40)、小圆角，不用系统蓝字/胶囊。

## 项目（桌面 Tab / Linux·PortMaster / 手机折叠菜单）

编码、文字速度、画面缩放、全屏（桌面）、主音量、自动、跳过、
存档画面、读档画面、回想、隐藏窗口、回标题、鉴赏、原版游戏设置、
菜单语言、退出。

## 设置存储（六项 opengswin.cfg，各端重启读回）

编码、文字速度、画面缩放、主音量、菜单语言、全屏（桌面）六项
同存 opengswin.cfg（键 encoding / text_speed_level / scale /
volume / menu_language / fullscreen，解析与格式化单源
core/include/ogs_shell_cfg.h）。菜单里改完即时落盘，重启读回
且优先于 System.sav；速度/音量另镜像原版 System.sav config
260/268 保 PC 互通，原版设置画面改动经 system_write_cb 同步
刷新 cfg。编码仅用户手动改过才写键，缺键按 chs.pak 自动
CP936 > game.ini 编码 > 默认 CP932（GsWin5 默认 CP936）。

- Windows/Mac/Linux：每游戏存档目录 opengswin.cfg（与
  System.sav 同目录）；兼容读旧 opengswin.ini（逐键兜底、
  cfg 优先），写一律 cfg。全屏菜单/F5/Alt+Enter（Mac 另
  Cmd+F 与系统全屏通知）都落盘，启动按 cfg 进/退全屏。
- iOS：Documents/opengswin.cfg 全局一份（GsWin5 无
  System.sav，缩放/音量/编码靠它跨重启）；恒全屏不写
  fullscreen 键，菜单无全屏项。
- 安卓：外部文件目录 opengswin.cfg 全局一份，native 写
  编码/速度/缩放/音量、Java 写菜单语言且保留其它键；
  恒全屏（FLAG_FULLSCREEN）不写 fullscreen 键。

菜单语言默认中文，切换中文/日文/英文即时生效，标题/标签/
值/页脚随语言（字符串表同上头文件）。
Linux/PortMaster 无系统字体，菜单中日文用嵌入子集位图字形
（platform/linux/font_menu_cjk.h，tools/make_menu_font.py 从
Noto Sans CJK 生成 20x20 1bpp），英文走原 ASCII 字形。
手机另有：按住快进、快存/快读、返回游戏列表（触屏无键盘）。

## 已删（无用/重复/诊断）

- 文字阴影（原版设置里有，壳层重复）
- 重播 logo、首运行重置（诊断项，不进日常菜单）
- 上一选择肢
- 手机 4 槽存/读按钮（与存档画面 100 槽重复）
- 旧 Linux 蓝底黄字菜单、iOS 系统 RoundedRect 蓝字按钮

## 安卓

安卓壳按同一项目/顺序/配色实现折叠菜单（触屏映射同 iOS：
点按推进、长按/双指取消、上滑回想、下滑推进、按住快进）。
