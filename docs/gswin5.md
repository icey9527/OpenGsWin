# GsWin5

出处：yami `gswin5`/`opcode5` 分支工具 + LILITH.EXE Ghidra 全量反编译
（2532/2532 函数，伪 C 在本地逆向目录，不进仓库）+ 外传 SCR 包普查。
游戏名/入口脚本/编码走 game.ini，代码不硬编码（见 docs/launcher.md）。

## 格式（确证）

- DataPack5：头 0x48、条目 0x68、名 0x40、索引只 LZSS（无 XOR）、
  索引偏移字段可放尾部。`core/gswin5/pak5.c`
- Scw5.x：头 0x1C8、表项 8B、opcode u16、参数 token 流
  （0xFF00+计数，kind/val 8B，0xFFF0 省略），载荷先 XOR 后 LZSS。
  指令头 +4 u16 是源码行号、+8 u32 块深度。`core/gswin5/scw5.c`
- IMG5：头 0x74 无 magic，8/24/32bpp 与 LZSS 载荷同 GsWin2 GRP；
  alpha 约定同 GsWin2（色键=左上角等）。`core/gswin5/img5.c`
- 外传 SCR 包普查：63 脚本、10,745 指令、8,831 字符串、321 标签；
  实际用到恰好 99 opcode 与 scw5.py 命名一一对应（调度器 239 case，
  另 140 个本包未用未命名，通用 GsWin5 需再逆）。
  字符串为中文版 GBK（cp932 解码失败 2,016 条），编码由 ini 指定。

## 表达式（CScVariantAnalyzer 0x44FEE0 起）

逆波兰栈求值。变量：kind2/kind4 各 int[10000]，
kind0x20/kind0x40 各字符串[500][512]。
token：1 推整数、2/4/0x20/0x40 栈顶索引转变量引用、
0x10 字符串、0x100 标签、0x1000 运算符：
20+ 21- 22一元- 23* 24/ 25| 26& 27^ 39= 43% 44~ 45< 46<=
47> 48>= 49!= 50== 51>> 52<< 53+= 54-= 55*= 56/= 57>>=
58<<= 59&= 60|= 61^= 62&& 63||。除零/取模零原版跳过不写。

## VM（core/gswin5/vm5.c）

内部处理：END/SET/GOTO/GOTO_IF/IF/ELIF/ELSE/ENDIF/
GOTO_LBL（压栈调用子脚本）/CALL_SCR（不压栈替换）/ENTRY_SCR/
RET_SCR/RET_MAIN/RET_RESET/SEL_START/SEL_ITEM/SEL_END。
注意 GOTO_LBL 与 CALL_SCR 语义与名字直觉相反（普查+伪 C 确证）。
其余 opcode 以事件抛给壳层，wait 标记 MSG/MSG_V/WAIT/选择/菜单等。
后端 attach 脚本包+入口脚本后 update 推进、tap 推进等待。

## 未做

渲染/音频/菜单事件接线、GsWin5 存档格式（SysEnv/SysFlag/
SysMsgFlag/data%03d.sav 逆向中）、140 个未用 opcode、
字符串拼接/比较表达式（本包未用，降级不崩）。
