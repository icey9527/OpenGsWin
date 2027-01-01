# 冷门 opcode A 组子任务3：55 实际 opcode 冷门参数（engine 侧）

- 基线：`refactor/arch-common` HEAD `3724970`
- 分支：`fix/cold-opcode-engine-20270101`
- 对照：伪 C `~/workspace/OpenGsWin2-re/decomp.c`
- 范围：`core/gswin2/engine/engine.c` 处理 55 个实际使用 opcode 的冷门参数；
  B/C/D 组已修项（系统 UI、特效量程、音频/存档）不重复改。

## 本轮确证修复

1. **长图名/长音频名截断查包**：旧实现名字 ≥64 字节整条拒绝。原版槽名
   `strncpy 16`、装载/播放按截断名查（`FUN_00410120/00424870`、
   `FUN_0040e7c0`）。移植名缓冲 64，改为截断到 63 后查包并以截断名登记
   （截断长度 63 与原版 16 的差异见安全偏差）。
2. **音频空名 PLAY 登记空槽**：原版照登记空槽（loop/vol/pan/loopPoint 入槽，
   `FUN_0040e260/e6a0/e910`），播放层查名空直接 return
   （`FUN_0040e5f0/e7c0/e9f0`），不停旧声、不延迟补播。旧实现入口拒绝，
   旧登记残留存档。现登记空槽并清 deferred。
3. **BGM pan 极端溢出**：`pan * 10` 在 pan=INT_MAX/MIN 时有符号溢出。
   新增 `bgm_pan_x10` int64 饱和到混音器钳制域 ±10000，PLAY 与
   opcode 170 BGM_PAN_FADE 两处共用。
4. **SE chan=5 误伤 UI 通道**：移植 UI 独立通道占 SE 槽 5，脚本
   SE_STOP/SE_WAIT/SE_PAN/VOL_FADE/VOICE 淡变（原版 bug 落 SE 同索引）
   chan=5 旧实现会停/淡/等 UI 音。原版 `FUN_0040e780/e800` 查 chan<5。
   engine 侧加 `se_script_chan` 守卫（含等待完成与点按停声路径），
   不动 common audio 层（GsWin5 槽数不同）。
5. **EFFECT 类 flag 冷门归一化**：原版只有 `flag == 1` 恢复窗口
   （`+0x38=(flag==1)`，`FUN_004075e0/00409bb0/0040a210`），负数/≥2/0
   一律隐藏窗口清文本。旧实现 `flag < 0` 当内部哨兵，脚本 flag=-1 误保留
   窗口。新增 `effect_flag_script` 接线 opcode 126 EFFECT、174 MENU_RUN、
   128 BG_FADE、129 EFFECT2；EFFECT/MENU_RUN 另按原版 type==0 或 skip
   位强制 flag=0，BG_FADE mode0 按 skip/特效关强制 flag=0。
6. **BG_FADE 空名/长名清 slot3**：空名 + mode0 + slot3 原本为空 +
   BG 名非 BLACK 时，原版两段式分支先清 slot3、装载失败 return，尚未
   启动 type84；旧实现同名跳过装载误起两段转场。长名（≥64）旧实现直接
   break 保留旧覆盖，现清 slot3 后不转场。统一 `clear_slot3_overlay`
   （has_overlay/overlay_name/overlay 图/sprites[3]，不改 S3 镜像）。
   空名 + slot3 为空 + BG==BLACK 保留现行同名路径照常转场（原版亦然）。
7. **CHARA 长名清脸图**：`FUN_0040a900` 异名先清 slot1 结构、装载失败
   返回。旧实现长名直接 break 保留旧脸图，现清 has_chara/chara_name/
   chara 后 break，不改 S1 镜像。
8. **MOVIE 冷门定点语义**（handler `FUN_004060a0`、设置 `FUN_0040af20`、
   update `FUN_0040afa0`、finish `FUN_0040b130`）：坐标 `<<16` 存 32 位
   定点，实际坐标为 int16 截断；dx/dy 原始 32 位增量回绕累加；方向判
   dx 高 16 位符号；到达比较 int16 坐标；任一轴到达结束；dx=dy=0
   永不自动结束（靠 clickSkip 点按或 skip1），旧实现立即 finish。
   `movie_x_fp/y_fp` 改 int32 回绕，x0/y0/x1/y1 登记 int16 截断值。
   skip2 不更新 BG src、skip1 立即 finish 到截断坐标，保留原行为。
9. **ANIM type3/5 极端 p3/p4**：旧实现 `i < p4` 全程循环 +
   `slot = p3 + i`，p4=INT_MAX 每帧挂死、p3 接近 INT_MAX 有符号溢出；
   `anim_end = -48 * p4` 可溢出。改为只遍历 slot 0..7（idx=slot-p3
   用 int64，alpha 同理钳制），anim_end int64 饱和。
10. **MENU chip 极端坐标/负宽高**：`chip_hit` 的 `c->x + c->w + 8` 等
    可溢出；w/h≤0 时触屏扩张 8px 可能误命中（原版严格矩形恒不命中，
    `FUN_00415cb0`）。现 w/h≤0 直接不命中，范围与 src 钳制全 int64；
    光标确认中心坐标 int64 钳制。
11. **BOOK_SEL 清槽名与单图失败不进入**：原版 `FUN_0041dd60` 入口清
    slot0（递归 slot2/3）与 slot1 槽名+S 镜像，再载 SYSG610/600，
    任一失败 return 0 不进入 BOOK。旧实现保留 bg/overlay 名（BOOK 后
    EFFECT2 误触发、存档图层名不符），且载图失败降级进入。现清
    bg_name/slot2_name/overlay_name/chara_name 与 S0/S1/S2/S3 镜像、
    has_overlay 与 overlay 图；单图失败不设 waiting_book、不启动
    effect18，VM 继续。双图皆缺（仅 SCR.pak 的部分数据遍历）保留降级
    进入，保全脚本遍历 books 计数，见安全偏差。
12. **effect 矩形与存档矩形溢出**：`effect_rect_partial` 的
    `rect_x + rect_w` 在 BG_FADE x=INT_MAX 时溢出，改 int64 求交钳制；
    `orig_write_layer` 的 RECT right/bottom 改 uint32 回绕写回。

## 复核一致（不改）

- BG 空名/装载失败保留旧 BG 与矩形（`FUN_004064a0 -> FUN_00410010`
  失败即返回）；SPRITE 空名/失败保留 surface；MASK 空名/失败保留旧
  mask，120 强制 8bpp、121 强制 32bpp 已由 C 组处理。
- CHARA 同名不重载、不更新 visible；空名且当前脸图为空时同名 no-op；
  异名失败清脸图。
- EFFECT 量程、未知 type、92/93 空 handler、60–69、BG_FADE mode≠0
  目标面已由 C 组处理；opt2 仅 20/21 软边（0 取 64，负值 render 钳制）；
  opt3 仅 2/3 改速度档，22/23 end 随档变化。opt2 省略时 opt3 仍读
  （既有测试确证的编码语义，不改）。
- ANIM 未知 type no-op、type=-1 清闪烁已实现；type1 冷门 p2 组合
  （3/6/7）既有注释标近似，本轮不改。
- MENU_BTN N 只接受 0..10 登记，N 不在 1..3 为 dead chip 不画不命中
  （`FUN_00406d20/FUN_004158f0/FUN_00415cb0/FUN_00415b20`）；flags
  0x10000000 矩形、0x20000000 alpha、皆无色键、0x01000000 抑制初绘/
  THUMB、0x1000 说明文、0x2 说明位置、0x100000 hover0 现状一致。
- THUMB 原版即时烘入场景面（`FUN_00406f40 -> FUN_00416480`），
  flags 0x01000000 时不画；移植登记合成。
- 音频 chan 范围 BGM 0..1、SE/VOICE 0..4；fade dur≤0 在 audio 层改
  1000；pan audio 层钳 ±10000；SE_WAIT chan 0/1 查 BGM 的原版 bug
  已照抄；越界 WAIT 安全立即完成。
- TITLE_A/TITLE_B 无脚本参数，载图失败不进入；BOOK V52 非 0 为一书。

## 安全偏差 / 近似

- SPRITE slot 限 0..7（原版越界写其它 surface/内存）。
- BGM 登记函数本身无范围查、播放层查 0/1，移植入口查 chan。
- 长名截断长度 63（移植名缓冲）与原版 16 不同：16..62 字符名移植
  能查到、原版按 16 截断查。
- ANIM 极端 p4 的 anim_end 饱和与原版 32 位回绕不同（仅 p4 超约
  4470 万时时长差异），避免挂死/UB。
- BG_FADE mode≠0 的窗口恢复标志原版为陈旧 +0x38，移植以 flag==1 近似。
- THUMB 登记合成与 MENU_INIT/BG 清 thumb 为既有保留式近似。
- MENU chip 上限 64、THUMB 上限 64（原版无界 vector），超限丢弃。
- BOOK 双图皆缺时降级进入（部分 pak 遍历保真），单图缺失按原版不进入。

## 断言与验证

- 新增 `test_cold_opcode_engine`（tests/engine_test.c）：EFFECT flag
  -1/2/1 与 type0、BG_FADE 空名不起转场、CHARA 长名清脸图、音频空名
  登记空槽不停旧声 + 存档 pan/vol、SE chan5 不触 UI 槽、BGM pan
  INT_MAX/MIN 饱和、MOVIE dx=dy=0 阻塞与 int16 截断像素、ANIM
  p3=p4=INT_MAX 不挂死、MENU 负宽不命中、BOOK 单图失败不进入 +
  存档槽名为空、BOOK 成功进入、极端坐标 BG/SPRITE/MASK/THUMB 不崩。
- 验证命令：`make ASAN=1 test PAK=~/workspace/yami-game/SCR.pak`
  （结果见提交说明/汇报）。
