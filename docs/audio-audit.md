# 音频对账（GsWin2 / GsWin5 伪 C）

2026-12-31 对账。来源：`OpenGsWin2-re/decomp.c`、`OpenGsWin5-re/decomp.c`。
状态分三档：**确证**（伪 C 直接可见）、**推断**（跨版/缺函数）、**未做**。
本分支只改音频范围，未合并 main。

## GsWin2 确证

### 通道模型（通道层 0x423870–0x424320，管理器 0x42d770–0x42dd80）

- 低层：99 个静态缓冲（0x24c B，构造 FUN_00436e20）+ 4 个流缓冲
  （0x2ac B，构造 FUN_004374c0），懒创建；stop/is-playing 不创建。
- BGM 2 通道 → 流缓冲 0/1（FUN_00423dc0 播、FUN_00423f20 停单、
  FUN_00423d80 停双）。loopPoint 仅流通道。
- SE 5 槽：通道 0/1 → 流缓冲 2/3（设 loopPoint），通道 ≥2 → 静态
  缓冲 chan-2（FUN_00424050）。停全部 FUN_00423fe0 停流 2/3 + 静态
  0–9（低层 SE 可达通道 11，脚本槽限 5）。
- VOICE 5 槽 → 静态缓冲 chan+10（FUN_00424250），不设 loopPoint；
  停全部 FUN_00424210 停静态 10–19。
- UI 音走普通 SE 通道 8（如 SSE003，FUN_0040dc10/40e000），即静态
  缓冲 6；本移植用独立 UI 通道 5 等价隔离，不占脚本槽。
- FUN_00423e80：静态缓冲 UI 辅助，判 BGM 开关 24、用 BGM cfg 音量；
  FUN_00423ce0：静态 90 循环、音量 -1000、名在 DAT_0046096c，
  无直接调用者，用途未确证，未实现。

### 增益 / 声像 / config

- 通道音量 = `3*cfg - 脚本vol`（BGM FUN_00423d30、SE FUN_00423f30、
  VOICE FUN_004241b0）。cfg 为 config 偏移（滑杆-256，FUN_0041ca10；
  滑杆序 0 主/1 BGM/2 语音/3 SE），默认 BGM -40 / SE -20 / 语音 0。
- 改 cfg 音量（FUN_00423d50/423f90/4241e0）把 `3*cfg` 直写全部相关
  缓冲，覆盖脚本衰减/淡变可听值，直到下一次淡变更新重写。
  本移植以 cfg 参与逐帧增益计算，效果等价且不丢脚本衰减（差异：
  原版改滑杆瞬间脚本衰减被抹掉，本移植保留——有意不照抄，见未做）。
- 声像：BGM 脚本 pan×10（FUN_00423da0），SE/VOICE 直传
  （FUN_00424010/424230）。
- 启用开关：24 BGM / **25 SE / 26 VOICE**（FUN_00423dc0/424050/
  424250 判开关）。旧文档 25 语音/26 SE 已纠正。关时 PLAY 只登记
  槽、不播、不停旧声。
- 设置提交 FUN_0041cd50：关 BGM 停双、关 SE/VOICE 停全部；
  重开 BGM/SE 重播名非空+loop 槽（FUN_0040edf0/40ee30），
  重开语音不重播。本移植已按此改。
- 主音量走 Windows 混音器三线（FUN_0042cf60 起，component
  4/0x1008/0x1005；FUN_00423870 保存、FUN_00423950 只恢复线 0/2，
  线 1 保存不恢复为原版怪癖）。本移植百分比主增益为近似。

### 脚本槽与 opcode（dispatch FUN_00403390）

槽 0x50 B：+0x00 名 16、+0x10 flags、+0x14 loop、**+0x18 pan、
+0x1C vol**、+0x20 loopPoint、+0x28/+0x2C pan/vol 淡变斜率
（16.16）、+0x30/+0x34 目标、+0x38/+0x3C 起点、+0x40/+0x44 时长、
+0x48/+0x4C 起始时刻。BGM 槽基 0x39738、SE 0x397d8、VOICE 0x39968。
存档槽同布局（0x5704/0x57A4/0x5934）；旧实现 +0x18/+0x1C 写反已修。

- 156 BGM_STOP（FUN_0040e3f0→40e650）：名非空才停并登记空槽
  （loop=1、pan/vol/lp=0）；名空 no-op。
- 157 BGM_PLAY（FUN_0040e440）：name,chan,loop,**pan,vol**,loopPoint；
  skip 高速（byte+8 &0x10）只登记延迟补播。
- 158 SE_STOP（FUN_0040e780）：恒停+登记空槽。
- 159 SE_WAIT：登记 flag1+等待通道；主循环 FUN_004041a0 在
  IsPlaying 且无点按/skip 时等待，完成停该 SE 通道并清槽。
  **原版 bug**：通道 0/1 的 IsPlaying 查 BGM 流同索引
  （FUN_00424180 漏 +2），已照抄。
- 160 SE_PLAY（FUN_00407d90）：参数序与 BGM **相同**
  name,chan,loop,pan,vol,loopPoint（旧记录 vol/pan 反，已纠正）。
  skip 0x1111 时一次性（loop=0）不播，loop 照播；0x10 只登记。
- 161 VOICE_STOP（FUN_0040ea40）：登记空槽+停。
- 162 VOICE_WAIT：同 SE_WAIT，查语音静态缓冲。
- 163 VOICE_PLAY（FUN_00408130）：同序 pan,vol；skip 0x10 只登记。
- 168 **SE_PAN_FADE** / 169 **SE_VOL_FADE**（FUN_00407d90：
  0xa8→flag4 声像、0xa9→flag2 音量；旧记录对调，已纠正）。
  skip（&0x11）时不淡变、直接登记目标且另一字段清零
  （FUN_0040e720）——本移植未照抄清零，见未做。
- 170 BGM_PAN_FADE / 171 BGM_VOL_FADE（FUN_0040e530，0xaa=声像），
  无 skip 分支，恒淡变。
- 180/181 VOICE 淡变**双重 bug**：handler FUN_00408130 误判 0xa8，
  两者都走 flag2 音量；更新 FUN_0040eb90 语音槽又调 SE 音量/声像
  setter。净效果 = SE 同索引通道音量淡变，槽登记落语音槽。已照抄
  （旧实现误作声像）。
- 淡变 setter（FUN_0040e2e0/e800/ea80）：dur<1→1000；起点=槽字段
  旧值（中途再淡变以旧目标为起点）；槽字段立即写目标；斜率
  MulDiv(0x10000, 目标-起点, dur)。更新 FUN_0040eb90 墙钟
  timeGetTime，`dur<elapsed` 才完成（严格小于）；完成且 flag
  0x2000 置位时置游戏字段 +0xe34（置位者未追到）。
  本移植以渲染帧步进近似墙钟，槽语义（起点/立即写目标/未播登记）
  已对齐。
- 恢复 FUN_0040ee70：名非空+loop+!(flags&0x1000) 才重播 BGM/SE，
  语音不重播；补播走槽登记 vol/pan/lp（本移植已改，不再重置）。

### 缓冲 / 流 / 资源

- 静态缓冲停 FUN_00436f70：清播放标志、DirectSound Stop、
  SetCurrentPosition(0)。IsPlaying FUN_00436fd0：播中 loop 返回
  0x10000001、非 loop 返回 1、未播 0（WAIT 据此等待，loop 永等
  到点按/skip）。
- 流缓冲：3 秒环形缓冲（avgBytesPerSec×3）、flags 0x100c8、
  10ms 线程补填、最小补填 0x800 B、EOF 非 loop 填静音（8-bit 填
  0x80）、loop seek 到 loopPoint（PCM 帧）。本移植 EOF 即停通道，
  可听等价，IsPlaying 语义差异见未做。
- 资源：Ogg Vorbis + WAVE/mmio + ACM（FUN_0043a700 mmio 解析、
  FUN_0043b2f0 acmFormatSuggest/acmStreamOpen）。本移植支持
  OGG + PCM/float WAVE，**ACM 压缩 WAVE 未支持**。
- 伪 C 缺口 0x436fd0–0x4374c0（缓冲 vtable 小方法，含 GsWin2
  SetVolume/SetPan 本体）与 0x44c160–0x44c7f0（Ogg 流方法）：
  GsWin2 的 `*10` 钳制 [-10000,0] 与声像钳制 [-10000,10000]
  由 GsWin5 同源类确证（下），属跨版推断。

## GsWin5 确证（未接线）

- 类：CGsSound / CGsDirectSound / CGsSoundBuffer /
  CGsSoundPlayBuffer（0x34 B）/ CGsSoundPlayStreamingBuffer
  （0x10c B）/ CGsAudioMixer / CGsOggVorbisStream。工厂
  FUN_0044a5e0。
- SetVolume FUN_0044c400：存原值，`clamp(值*10,-10000,0)` 调
  DirectSound（0.01dB）；SetPan FUN_0044c450：
  `clamp(pan,-10000,10000)`。无缓冲时仍存值返回真。
  本移植增益/声像公式据此（对侧衰减 10^(-|pan|/2000)）。
- 流缓冲 FUN_0044b930/b630：3 秒环形、flags 0x100c8、最小补填
  0x800、EOF 静音/loop seek loopPoint（PCM 帧，FUN_0044c970）。
  IsPlaying FUN_0044b380 对非 loop EOF 有完成判定。
- Ogg 流 FUN_0044c690/c740/c7d0：16-bit PCM 格式块；伪 C 中
  无 mmio/acm 引用，WAVE 支持未确证。
- 通道层 FUN_0042cf34 起：缓冲数组 4/4/99/99/4（+0x7c/+0x8c/
  +0x9c/+0x228/+0x3b4）；目录 BGM/WAVE/VOICE（SE 目录名 WAVE）；
  包 SE01–10.pak、Voice01–10.pak、VoiceA/B/C.pak；cfg 音量字段
  +0x5c/+0x64/+0x68/+0x70，启用字段 config +0x138/+0x13c/+0x140，
  角色语音静音掩码 +0x170、SysMute。
- **音量换算与二代不同**：FUN_0042d8c6 cos 曲线、241 刻度
  （0xf1），cfg 与脚本值合成方式因寄存器参数丢失未确证；
  声像各组均 pan×10。淡变 opcode 语义未追。
- 现状：GsWin5 VM 音频事件未接线（docs/gswin5.md），本分支未做。

## 本分支已修

1. 增益公式：旧 `(3*cfg)/100 - vol/100` dB（约差 10 倍衰减）→
   DirectSound `clamp((3*cfg-vol)*10,-10000,0)` 0.01dB；
   cfg 偏移直传（新 API ogs2_audio_set_cfg_volume）。
2. 声像：线性对侧衰减 → 0.01dB 对侧衰减。
3. 168/169 对调纠正（168 声像/169 音量）；180/181 改 SE 音量淡变。
4. SE/VOICE_PLAY 参数序纠正为 pan,vol（与 BGM 同序）。
5. 存档音频槽 +0x18 pan / +0x1C vol 纠正；BGM pan 槽登记脚本单位
   （旧登记 ×10 值，读档再放大/缩小错位）。
6. config 开关 25=SE/26=VOICE 纠正（读/写）。
7. PLAY 关开关只登记不播；重开重播全部 loop 槽；延迟补播用槽值；
   BGM_STOP 只清本通道延迟、名空 no-op；STOP 登记空槽清 vol/pan/lp；
   淡变目标同步槽登记（存档可见）。
8. SE_WAIT 通道 0/1 查 BGM 原版 bug 照抄。
9. 混音器淡变槽语义：起点=旧目标、槽字段立即=目标、未播通道登记；
   legacy SE 满槽顶最旧（旧顶通道 0）；legacy play/stop fade_ms
   真正生效（旧忽略）；头文件过期注释纠正。

## 未做 / 近似

- GsWin5 音频接线（通道/cos 音量/淡变/WAIT）全部未做。
- ACM 压缩 WAVE 未支持（GsWin2 原版有）。
- 淡变墙钟 vs 渲染帧步进：暂停渲染时本移植淡变冻结，原版继续。
- skip 中 SE/VOICE 淡变直接登记且另一字段清零，未照抄。
- 改 cfg 音量抹掉脚本衰减的原版副作用，未照抄（保留衰减）。
- 流 EOF 后原版缓冲继续播静音、IsPlaying 可能仍真；本移植通道
  直接结束（WAIT 完成时机可听等价，极端 loopPoint 情形未验）。
- 主音量 Windows 混音器三线/恢复怪癖未模拟，百分比近似。
- 静态/流缓冲区分未模拟：loopPoint 对静态通道（SE≥2/VOICE）
  本移植亦生效，原版忽略；脚本数据若在静态通道给 lp 会有差异。
- flag 0x2000 置位者、FUN_00423ce0 用途、BOOK_SEL 256 帧淡出
  原版出处未确证（现实现保留）。
- GsWin2 SetVolume/SetPan 本体在伪 C 缺口，公式为 GsWin5 跨版推断。
