# 渲染方式（2027-01-01 逐端核查）

核心：软件合成 800×600 RGB565（48 万像素），opcode 特效逐像素公式
本就是 CPU 活，压力不大；各壳只负责贴屏缩放。脏帧才重绘。

| 端 | 贴屏 | 缩放滤波 |
|---|---|---|
| iOS | UIImageView/CALayer，GPU 合成 | 放大最近邻、缩小双线性 |
| 安卓 | SurfaceView lockCanvas 软件贴帧（兼容 4.4） | 双线性（filterBitmap） |
| Windows | GDI StretchDIBits+BitBlt 双缓冲 | 放大最近邻、缩小 HALFTONE |
| Mac | NSView drawRect，wantsLayer GPU 合成 | 放大最近邻、缩小 Medium |
| Linux/PortMaster | SDL_Renderer 硬件优先，失败回退软件 | 按建窗尺寸：缩小双线性、放大最近邻 |
| PSV | SDL_Renderer=SceGxm 硬件 | 双线性（725×544 缩小） |
| PS2 | SDL_Renderer=GS 硬件优先，失败回退软件 | 双线性（640×448 缩小） |

评估：软件合成一帧 48 万像素、像素格式转换同量级，现代与老设备
都只是毫秒级；真正吃 CPU 的是整屏软件缩放（1080p 约 200 万像素
逐帧），故贴屏能硬则硬。安卓 lockCanvas 为兼容安卓 4.4 保留软件，
脏帧才画；Windows GDI 同理保留（原生轻量、双缓冲防闪）。
启动日志打印 SDL renderer 名字/flags，可确认实际走没走硬件。
