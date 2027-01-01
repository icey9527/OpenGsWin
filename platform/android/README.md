# android
安卓壳：minSdk 19（安卓 4.4 起，小米平板 1 Tegra K1 兼容），
armeabi-v7a + arm64-v8a 双 ABI 同包，Java Activity + SurfaceView
软件贴帧，NDK C99 核心（与 iOS/Linux 共用），AudioTrack 拉 PCM。

触摸与 iOS 同映射：点按确认、长按/双指取消、上滑回想、下滑推进，
左上角 ≡ 折叠菜单（编码/速度/缩放/音量/自动/跳过/存读/设置/
回想/隐藏/回标题/游戏列表），返回键=取消（回想中先退出回想）。

GsWin2 与 GsWin5（DataPack5）都可启动：按 pak 头自动识别，资源根
低->高、本层文件名序收集，含入口脚本（game.ini 指定，默认
SysEntry）的最高优先包作脚本包。顶部下拉菜单是 GsWin2 专属，
GsWin5 下滑即推进；折叠菜单命令（存/读/设置/回标题/回想/隐藏/
自动/快进）走 GsWin5 系统画面脚本，当前状态不可用时如实提示。

资源放法（任一，子文件夹一个游戏+game.ini，或平铺 pak；
chs.pak 覆盖原版）：
- `Documents/OpenGsWin/game/`（需存储权限，旧系统直读）
- `OpenGsWin/game/`
- `Android/data/com.icey9527.opengswin/files/game/`（新系统免权限）

存档在应用外部文件目录 `saves/`：GsWin2 原版 data%02d.sav/
System.sav 格式，可与 PC 互通；GsWin5 在 `saves/<游戏>/SAVE/`
下 data%03d.sav（快存快读为 data127.sav）+ SysFlag.dat/
SysEnv.dat/SysMsgFlag.dat，原版格式。只有一个游戏直接启动，
多游戏出启动列表。

构建：`platform/android/build.sh`（无 Gradle，需 ANDROID_HOME
含 platform/build-tools/NDK），CI `.github/workflows/android.yml`
出 `OpenGsWin.apk`（调试签名，侧载用）。
