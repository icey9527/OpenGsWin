# core/common — 通用核心
与引擎版本无关的算法与框架：LZSS/inflate、RGB565 渲染与贴图模式
（不透明/色键/alpha/加算）、音频混音、文本解码/图集、触摸原语、
后端注册表（backend.c）、存档落盘回调框架。
现有实现暂在 core/src/{pak,render,audio,text}，分阶段搬入，见 docs/architecture.md。
