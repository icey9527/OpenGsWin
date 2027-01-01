# 冷门审计 D 组：音频 / 存档（2027-01-01）

基线 `refactor/arch-common` 2c5dd63，分支 `fix/cold-audio-save-20270101`。
逐函数对原版伪 C `decomp.c`，真实 PC 存档（System.sav / data00/100/101/102 /
MSRF.DAT）只读解析核对，未提交任何游戏数据。既有台账 `audio-audit.md`、
`ui-menu-save-audit.md` 的确证结论本轮复核一致，下文只记本轮新发现与修复。

## 音频

### 确证（已修复）

1. **BGM 声像 pak 路径漏乘 10**：原版 BGM 脚本 pan×10 入混音器
   （FUN_00423da0），SE/VOICE 直传。旧实现散文件路径乘、pak 路径不乘，
   BGM 声像小 10 倍且淡变起点错。统一可听 pan 计算。
2. **loopPoint 仅流通道**：原版仅 BGM/SE 通道 0-1 设 loopPoint
   （FUN_00423dc0/424050），SE≥2 静态与 VOICE 不设（FUN_00424250 无此
   参数）。旧实现全通道生效。槽登记保留脚本值供存档回写，可听值静态传 0。
3. **通道越界不登记**：登记函数范围检查 BGM 0-1、SE/VOICE 0-4
   （FUN_0040e260/e6a0/e910）。旧实现越界仍写登记数组并尝试播放。
   入口按 kind 校验。
4. **VOICE 高速 skip 误播**：skip 0x10 语音只登记槽不播且不补播
   （FUN_00408130 置 +0x154，补播 FUN_004028c0 只处理 BGM/SE）。
   旧实现落穿实际播放。改为只登记返回。
5. **skip 中 SE/VOICE 淡变只登记**：任一 skip 时走 FUN_0040e720/e990，
   目标字段=target、另一字段清零、loop 保留、不调用可听 setter，
   当前声音 pan/vol 不变；VOICE 因原版 bug 恒 pan=0、vol=target。
   旧实现恒淡变可听值。新增混音器 `ogs2_audio_set_chan_slot` 同步槽值
   （下次淡变起点=槽字段，FUN_0040e800），可听值冻结。BGM 淡变无
   skip 分支，恒淡变（原已正确）。
6. **WAIT 完成清登记槽**：主循环 case 0x9f/0xa2 完成调
   FUN_0040e780/40ea40 停通道+登记空槽。旧实现三处完成路径
   （update/点按/skip 立即）只停声不清登记，loop SE 等待后存档或
   重开开关会复活。统一 `clear_audio_slot`。
7. **SE/VOICE_STOP 清 loop**：登记空槽 loop=0（BGM_STOP 例外 loop=1，
   原已正确）。旧实现漏清 loop。
8. **滑杆预览音按类别**：松手预览 BGM SSE004 判 cfg24 用 BGM 音量、
   语音 SYSTEM002 判 cfg26、SE SSE004 判 cfg25（FUN_00417c30）；
   -/+ 步进只语音/SE 预览、BGM 仅拖动松手（触发时机原已正确）。
   旧实现全走 SE 开关/音量。新增 `play_ui_kind` +
   `ogs2_audio_play_preview`（占 UI 通道、按 cfg 类别取增益）。
9. **延迟补播只记最后 BGM 通道**：原版单槽 +0x158，BGM_STOP
   （FUN_0040e3f0）清延迟标志不分通道。旧实现双通道都补播、
   STOP 只清本通道。改为只补播最后登记通道，STOP 清全部。

复核一致（未改）：通道模型 BGM2/SE5（0-1 流、≥2 静态）/VOICE5、
UI 音 SE 通道 8（移植独立 UI 通道）、增益公式、开关 24/25/26、
槽 0x50B 字段、opcode 156-163/168-181、180/181 VOICE 淡变双重 bug、
SE_WAIT 通道 0/1 查 BGM 流的原版 bug。

### 近似 / 未做

- SE 延迟补播：原版重启全部 loop 槽，移植只补 skip 中登记的（影响小）。
- 淡变墙钟 vs 渲染帧步进；改 cfg 音量抹掉脚本衰减的原版副作用
  有意不照抄；流 EOF 后静音/IsPlaying 语义差异；主音量三线百分比近似。
- GsWin5 音频接线、ACM 压缩 WAVE 未做。
- flag 0x2000 置位者、FUN_00423ce0 用途未确证；GsWin2
  SetVolume/SetPan 本体伪 C 缺口，公式为 GsWin5 跨版推断。

## 存档

### 确证（已修复）

1. **IF 栈编码写反**：栈每项单 dword=taken 0/1（FUN_00402460 push 0、
   分支命中 FUN_004024d0 置 1，嵌套深度不入上下文）。旧实现写深度、
   读 taken 恒 1，嵌套/未命中分支读档后 ELIF/ELSE 走错，PC 原版读
   移植档亦误判。改写 taken；读 taken=栈值，depth 按层序近似
   （VM 内仅存储不用）。
2. **帧 +4/+0x14 字节偏移**：+4=ip 字节偏移、+0x10=GOSUB 返回索引、
   +0x14=其字节偏移（真实档 data100 当前帧 ip14/+4=1016，
   data00 ip26/+4=1096）。旧实现 +4 写索引、+0x14 写 valid 标志。
   VM frame_state 新增 ip_offset/gosub_offset，export 由 scw 指令
   offset 填充（选择肢回退同步重算）；读 gosub_valid=索引或偏移
   非零（兼容旧移植档 +0x14=1）。
3. **结构体标志字每次重写**：struct[0]=BTN_EN?0xFFFF:0、
   struct[1]=0xFFFF（FUN_0040f230；真实档 data00 FFFF/FFFF、
   data100 0000/FFFF）。旧实现模板保留/无模板恒 FFFF。
4. **backlog 读档压实**：原版 FUN_00414b40 按环序逐条重新加入，
   压实到槽 0..n-1 跳过空文本。旧实现原位保留，有空洞时显示空条、
   再存档槽位与原版不同。改为环序压实，next=n%200。
5. **菜单等待存档恢复**（移植恢复策略，非原版行为）：原版结构体无
   菜单 chip 状态，MENU_RUN 等待中存档读回落在 RUN 之后菜单丢失。
   同选择肢 SEL_START 先例：MENU_INIT 记录脚本名+init ip，存档时
   waiting_menu 且脚本匹配则顶帧回退 MENU_INIT 重算偏移，读档
   重演 BG/BTN/FREE/RUN。legacy 快照不动。
6. **图层 mode 随名**：无模板时空名 mode=0、命名写参数 mode
   （真实档 slot1/3 命名=2、空名=0）。模板保留不变。

复核一致（未改）：System.sav 900B 头+extra+G 段（LZSS+XOR）、
config 800B 默认值与真实档零字节完全一致、设置提交映射
（FUN_0041cd50）、滑杆写 cfg280/284/288（FUN_0041ca10）、
关/重开开关的停声与 loop 重播、data 头 0x33C/0x340 明文段长、
结构体 0x5AC4 布局与图层槽序 0..5、音频恢复只 BGM/SE loop
且 !(flags&0x1000)、MSRF 格式与切表尺寸校验（真实档 261 条）。

### 近似 / 未做

- 窗口状态 128B 布局未知（模板保留，真实档全零）；帧 +0x24 语义
  未确证（真实档 MAINLOOP 帧=1，其余 0），模板保留/无模板零。
- 主音量默认百分比近似（真实档 cfg268=256，移植默认 80%→204）。
- IF depth 读档按层序近似（原版不入档）。
- GsWin5 存档此前已真实档逐字节验证，本轮不动。

## 断言

- `audio_test`：set_chan_slot 可听不变/槽更新、preview 按 cfg 类别增益。
- `engine_test` 新增 `test_cold_audio_save`：BGM pak 声像=5000、
  SE_WAIT 点按完成清登记槽（存档槽名空/loop0）、菜单等待存档读档重演。
- `orig_save_test`：IF 双层 taken 往返、帧 +4/+0x14 偏移、标志字、
  backlog 空洞（槽4/5 环5）读档压实回写槽0/1。
- `make ASAN=1 test` 全绿。
