# 冷门 opcode A 组子任务2：55 实际 opcode VM 侧参数审计（2027-01-01）

范围：`core/gswin2/vm/vm.c` 参数解析（省略默认、越界、表达式
冷门运算符/节点 kind、IF/SEL/GOTO/CALL 冷门路径、FILL/SET/
ONKEY/WAIT 冷门参数），对照伪 C `decomp.c` dispatch
FUN_00403390、表达式 FUN_004087a0/408820/408a50/4084a0/
408c00/408c80/408e60/4094f0/408ed0/4091a0/409490、handler
FUN_00405420/405470/405690/4057a0/4058f0/405a00/405c20/
405ee0/406830/407020/40fb40/40fbc0 与 `docs/opcode-audit.md`。
引擎侧语义（特效/音频/UI 本体）不在本子任务。合成 SCW 断言
在 `tests/vm_test.c` cold_* 五组，ASan 全量 test + 真
SCR.pak 通过（vm_test exec 11601、unknown 不触发）。

## 已修（确证差异）

1. **单参省略/求值失败默认值**：WAIT/WAIT_ALT/SKIP_SET/BTN_EN/
   AUTO_SET 首参省略或求值失败旧实现 arg=-1，宿主把
   SKIP/AUTO/BTN 的 -1 读成开；原版 FUN_00405420 返回 0 照常
   应用。唯 WAIT_ALT 首参失败 FUN_00406830 return 0 不等待，
   旧实现照常发事件。现照抄。
2. **SET/FILL/随机/字符串赋值容错数值语义**：原版 handler 不查
   4087a0 返回，右参/个数/值/base/range 求值失败或省略按 0
   照常赋值/填充；左值 kind 不合、下标越界、FILL 差一越界
   整条不写、推进跳过。旧实现多 ERROR 停机。现照抄（除零/
   模零/INT_MIN/-1 仍降级不崩，原版直接崩）。
3. **ONKEY**：任一参求值失败原版不登记推进，旧实现 kind/标签
   失败停机、ms 失败照常登记 ms=0；标签缓冲 63→256
   （原版 strncpy 0x100）。ms 省略原版链式错位读垃圾，移植
   按 0（编译器恒发 ms）。
4. **字符串 C 串语义**：拼接项在首个 NUL 截断（408e60
   strncpy/strncat），字符串比较按 strncmp 0x80（内嵌 NUL
   后差异不算）。旧实现按长度比较/拼接，S 变量内嵌 NUL 时
   结果不同。
5. **IF 条件数上限**：旧实现 >256 条件拒绝，原版无上限
   （body 解析自然有界）；300 条件合成断言通过。dep 栈
   64 上限保留（编译器嵌套深度远小于此）。
6. **IF/ELIF/ELSE 冷门路径**：IF 求值失败原版先压 taken=0
   再报错推进落入分支体；ELIF/ELSE 空栈 taken 假照常
   求值/落入；ELIF 求值失败落入体。旧实现 ERROR。分支目标
   == 指令数（跳到尾）现允许落 DONE。
7. **GOTO/GOSUB/GOTO_IF**：GOTO 先清 IF 再求值标签（求值
   失败 IF 已清、推进）；GOSUB 标签失败推进不设槽；
   GOTO_IF 顺序改回比较→标签求值（假也求值）→真清 IF，
   任一求值失败推进不跳。标签缓冲 63→512（原版 0x200）。
8. **SEL_ITEM**：超 6 项/文本求值失败不添加推进；标签失败
   项保留空标签、颜色失败/省略默认 0xA2A2A2（ctor
   FUN_00410840）；标签缓冲 63→128（strncpy 0x80）。旧实现
   全 ERROR。type0 默认色 0xFAFAFA 依赖未接的 145，未做。
9. **CALL/JUMP/RET**：名字求值失败推进；JUMP_SCR 加载失败
   推进（旧脚本下一条）；RET_SCR 空栈推进；CALL 栈满按
   FUN_0040fb40 深度钳制 15——当前帧被新脚本顶替，RET 回
   祖父帧。旧实现全 ERROR。
10. **stub 参数类型表**：已知 opcode 按固定字符串位求值
    （118/120/121/128/131/157/160/163/175/179 首参、
    119 第二参、177 标签/说明随 N，其余全整数）。旧实现按
    首节点 kind 猜：MENU_BTN 坐标 kind32 把标签挤进 aux、
    说明丢失；整数位 kind2/16 误进 text。求值失败 present
    位清（宿主 arg_seq 后续全默认）；字符串位省略仍占
    text/aux 槽序，说明文不顶替标签。
11. **多余尾参忽略**：read_args 尾巴解析失败保留已读参数，
    handler 只要求最少个数（原版只读固定个数）。旧实现
    参数个数不 exact 即 FORMAT。

## 逐 opcode 核对结论（55）

- VM 直处理：2 END、76 CLR_FLAG、77 TIMER_RST、87 TITLE_RET、
  89 PAUSE、146 SEL_START、147 SEL_END、155 ENDIF 无参/忽略
  尾参一致；75/78/82/83/85/88 见修 1/3；91 FILL、96 SET
  见修 2；103/104 MSG 双索引、voice -1 无语音一致（索引
  越界保留 ERROR，原版读垃圾）；137/138/139 见修 9；
  140/141/143/144 见修 7（RETSUB 单槽不清、初值跳首指令
  一致）；148 见修 8；152/153/154 见修 5/6。
- stub 抛引擎：118 BG、119 SPRITE、120 MASK、126 EFFECT、
  128 BG_FADE、129 EFFECT2、131 CHARA、132 WIN_HIDE、
  151 WIN_CLR、156/157/158/159/160 音频、168/169/171 淡变、
  172 MENU_INIT、173 MENU_FREE、174 MENU_RUN、175 MENU_BG、
  176 MENU_KEY、177 MENU_BTN、180/181 VOICE_FADE、
  186 MOVIE、208 TITLE_A、210 TITLE_B、212 BOOK_SEL、
  244 ANIM、245 THUMB：VM 侧只核参数解析——省略 present
  位、原始序号不压缩、字符串位、求值失败清 present，
  见修 10/11；各参数默认值/越界钳制在引擎侧（arg_seq
  首省略后全默认），本轮未改引擎。
- 表达式：运算符 0x1d-0x23/0x33/0x3c/0x3d、赋值类
  0x2f/0x34-0x46 取右值、未知 op 不改累加器，逐个合成
  断言与 FUN_00408a50 一致；首项 op 生效、移位 &31、
  回绕一致。节点 kind 1/4/8/32 整数项、2/16/32 字符串项，
  其余 kind 求值失败（调用方按修 2/6/7/8/10 容错）；
  变量下标子项循环/嵌套 G[V[n]] 与既有回归一致；
  kind32 按名查表未实现（miss 按 0，原版失败）既有偏差。

## 保留偏差（安全降级，不冒充原版）

- GOTO/GOSUB/GOTO_IF 标签缺失、CALL_SCR 加载失败：原版
  报错后重执行本条无限循环，移植保留 ERROR 停机。
- 变量/S 下标读越界、IF 嵌套 ≥127、dep 栈 >64、MSG 索引
  越界、分支目标 > 指令数：原版读/写越界内存，移植
  降级 0 或 ERROR。
- ENDIF 空栈深度变负的连锁垃圾行为不复刻（钳制 0）；
  RET 空栈不恢复陈旧上下文；JUMP 加载失败不重载旧脚本。
- SEL_ITEM 颜色掩码 &0xFFFFFF（原版存全 dword，绘制取
  RGB 等价）；脚本名帧内保留 63 字符（原版上下文 16，
  加载时已截 16 大写）。
- 命名表（kind32/subkind 0x20）未实现、145 SEL type0
  默认色、79/80/107/149 未用 opcode 未做——既有台账。
