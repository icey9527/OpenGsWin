# 选择肢审计（2027-01-02）

原版伪 C `OpenGsWin2-re/decomp.c` 逐项复核后修复 5 项，
回归断言均先在未修代码上实测失败、修复后 ASan 全量真包通过。

## 已修

1. **壳层文字颜色写死 242 灰**：核心新增
   `ogs2_engine_choice_color`（SEL_ITEM 颜色：type1 默认
   0xa2a2a2、type0 默认 0xfafafa、第三参自订，FUN_00407020），
   Linux/PSV/PS2、Windows、Mac、Android、iOS 五壳改用之，
   factor/alpha 淡变保持各壳原有方式。
2. **鼠标 hover 同步键盘 cursor**：原版 FUN_00410ac0 type1
   只写 hover（+0xc），cursor（+0x14）只由方向键
   FUN_00410bf0/410c50 修改。移植 hover 与 tap 确认均去掉
   cursor 同步；hover 第 2 肢后按「下」按 cursor 初值 0 走。
3. **VM type0 标签/颜色求值失败颜色**：原版 FUN_00407020
   失败直接 return，颜色停 ctor FUN_00410840 初值
   0xa2a2a2，type 默认色只在第三参省略时赋值。移植预置
   ctor 色，标签失败不再求值颜色参。
4. **入场/退出动画期点按不清 skip/auto**：原版动画期等待
   opcode 0x88，FUN_004041a0 前置 confirm 清 skip
   （FUN_00402510），无 skip 时清 auto（FUN_00402920），
   一次只清一个。移植 tap 动画期分支照此。
5. **退出后半程未选肢 factor=8 残影**：FUN_004120f0 case3
   fa8=256 帧未选肢不重贴快照，上一帧 factor=8 保留到
   退出结束。移植 factor 后半程回 8；退出 step 在开始时
   定死（FUN_00415050 写 0x730：8 或 256），step=256 时
   未选肢从未画出、无残影。

## 待用户 review（行为取舍，未修）

- VM D1：选完/跳脚本清列表时机（原版仅 SEL_START 清）。
- VM D3：SEL_ITEM 超 6 项原版报错停调度，移植静默推进。
- VM D8：choose 标签缺失原版落空继续，移植停机。
- VM D10：原版存档导出回退线性扫描 vs 已记录 sel_ip。
- 引擎 D3：145 type0 图形肢未分流（本作只用 146）。
- 引擎 D6：config 字节6 鼠标 warp 未接（入场/方向键）。
- 引擎 D8：选择肢文本控制码展开/居中长度原版 bug 未照抄。
- 引擎 D7/D9：阴影动画期、Linux/Android 壳文字只淡不缩
  （同源残差，见审计台账）。
