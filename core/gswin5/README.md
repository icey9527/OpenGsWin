# core/gswin5 — GsWin5 具体实现
外传《コゲとリリスのナハトムジーク》：DataPack5、Scw5.x、IMG5、
存档（LZSS+XOR 掩码）、VM（表达式/流程/taken 栈）与后端
（99 opcode 渲染/音频/菜单/等待接线，800x600 图层合成）。
通用核心复用 core/common 与 core/src 的渲染/音频/文本。
语义对账与未做清单见 docs/gswin5.md。
