# 冷门审计 C 组：特效（2027-01-01，fix/cold-fx-20270101）

基线 refactor/arch-common 2c5dd63。对照原版伪 C（OpenGsWin2-re/decomp.c）
+ YAMI.EXE objdump（EFFECT update 函数表 PTR_LAB_00460738、handler
0x421690–0x423110、掩膜 worker 0x433c90/0x430c50）。真包
~/workspace/yami-game/（GRP+chs，未提交）构造触发截图
your_files/OpenGsWin/shots-cold-fx/（13 张 + 接触表），合成像素断言
engine_test test_cold_fx（39 类型量程帧数 + X0–X3）。

## 确证并修复

- **EFFECT 44/45 不存在**：伪 C case 0x44/0x45 是十进制 68/69，旧移植
  误读十六进制给 44/45 补了 256↔0 步长 4 的量程。原版 44/45 无 case，
  FUN_00420690 default return 4 不绘制、不阻塞；bypass 时走
  LAB_00421375 通用贴新画面。已删量程，非 bypass 即时保留旧显示面
  （hold6）。同理未知 type（46/47/56–59/70–81/94–99 等）非 bypass
  一律 preserve，旧实现贴新画面，已改 effect_instant_preserves。
- **EFFECT 92/93 空 handler**：启动有量程（92 掩膜 0→256 步长 2、
  93 360→0 步长 -9），但 update 表 [92]/[93]=0x421690 空 finish，
  首帧 update 即结束不绘制。旧实现 92 做 128 帧掩膜交叉、93 做
  40 帧交叉，均已改为即时 preserve（bypass 贴新画面不变）。
- **EFFECT 60–67 不是交叉到新面**：handler 421cb0（60/61/64/65，
  mode5）/421d70（62/63，mode4）/422990（66/67，mode2）先不透明贴
  旧面快照（this+0x6c），再以 alpha=cur 贴 slot5 掩膜面
  （this+0x70=+0x644），终态保留显示面。已按此合成（mode2 加算确证，
  mode4/5 公式未确证暂同加算近似），终态 hold6 保留。
- **EFFECT 68/69**：handler 422130 单贴快照 mode2 加算 alpha=cur/4，
  dst 矩形随 cur 膨胀（横 ±cur·1600/256、纵 ±cur·2400/256）。
  旧实现 69 prev→白后跳新面、68 交叉，均已改为旧面+加算近似
  （不缩放、不逐帧累积），终态保留。
- **MASK 121 字节流语义**：120 强制 8bpp、121 强制 32bpp
  （FUN_004071b0→FUN_00410010 type1/2）。掩膜 worker 0x433c90
  每像素读 1 字节、行步长=pitch−width（0x430c50 确证），故 32bpp
  面读到每行前 width 字节的 BGRA 字节流。已物化为 index 平面
  （mask_apply_bpp，RGB 经 565 量化低位近似）；SPRITE slot5
  24/32bpp 同路。24/32bpp 文件强制 8bpp（120）的索引化公式未确证，
  不物化走灰度。
- **BG_FADE mode≠0 目标面**：原版恒重载 slot3，场景面 alpha128 贴
  slot0 BG 面，FUN_0040a840 预合成覆盖层后不透明贴 slot2 面，
  转场源面=slot2、矩形=slot0 BG dst 矩形。已物化 target_fb
  （当前场景+alpha128 BG+覆盖层逐像素 alpha），活动转场以它为新面、
  终态/bypass 保留。旧实现单段全亮 BG+覆盖层，场景内 sprite 不减半。
- **ANIM 未知 type**：handler FUN_00407770 对 0/6–9/11+ 直接 return
  不改状态。旧实现清 effect_hold，已改为 anim_start 入口 no-op。

## 量程/步长/终态核对（base=速度表[1,2,4,8]，默认 idx1=2，opt3 2/3 改 idx）

| type | cur→end | step | 帧数(默认) | handler | 终态 |
|---|---|---|---|---|---|
| 38/40/42 | 256→0 | -2 | 128 | 422240/422320/422410 mode0x400000/400001 径向 | 新面 |
| 39/41 | 0→256 | 2 | 128 | 422240/4224f0 | 新面 |
| 43 | 0→256 | 4 | 64 | 422b10 mode1+0x20 | 新面 |
| 44/45 | — | — | 0 | default return4 | 保留旧面 |
| 48/50/52/54 | 0→256 | 2·base | 64 | 422a50 快照+scene mode0x121 | 新面 |
| 49/51/53/55 | 0→256 | 4·base | 32 | 同上 | 新面 |
| 60/62/64/66 | 256→0 | -2·base | 64 | 旧面+掩膜面 mode5/4/2 | 保留 |
| 61/63/65/67 | 0→256 | 2·base | 64 | 同上 | 保留 |
| 68 | 256→0 | -4 | 64 | 422130 加算 alpha=cur/4 膨胀 | 保留 |
| 69 | 0→256 | 4 | 64 | 同上 | 保留 |
| 82/83 | 0→160 | 4·base | 20 | 4216a0 mode0x2000000 alpha=cur | 停压暗160 |
| 84 | 0→128 | 4·base | 16 | 同上 | 停压暗128 |
| 85/86 | 160→0 | -4·base | 20 | 同上 | 新面 |
| 87 | 128→0 | -4·base | 16 | 同上 | 新面 |
| 88 | 256→0 | -2·base | 64 | 421750 mode0x1000000 | 停黑 |
| 89 | 256→0 | -4·base | 32 | 同上 | 停黑 |
| 90 | 90→0 | -1 | 90 | 422c00 mode0 三贴 | 新面 |
| 91 | 0→90 | 1 | 90 | 422df0 mode0 | 新面 |
| 92/93 | 启动有量程 | — | 0 | 421690 空 finish | 保留旧面 |
| 100–102 | 32→0 | handler cur-- | 32 | 421ba0 震动 | 保留 |
| 103–105 | 64→0 | cur-- | 64 | 同上 | 保留 |
| 106 | 128→0 | cur-- | 128 | 423040 逐行正弦波纹 | 保留 |

快照面：38/39 无快照（+0x6c=场景面），40/41/42/43 快照入 +0x6c，
48–55 快照入 +0x70、+0x6c=场景面，60–69 快照入 +0x6c（60–67
+0x70=掩膜面），82–89 无快照单贴场景面，92 快照入 +0x70/+0x78=掩膜。

## ANIM type1–10 核对

handler FUN_00407770 / update FUN_0040be70 / type1 FUN_00402fd0：
1 位掩码（&2 淡出 256→0 步长-4、&4 淡入 0→256 步长 4、&1 后台闪烁
表 {8,24,16,8,24,16} 每 4 帧进 1，淡出 t≥96/淡入 t≥160 叠表值/2）；
2 双组 slot1–3/4–6 alpha=256-(t+48i) 或 t+48i、r=(256-alpha)/2、
t 256→0/-48/-96 步长-4、黑填 slot1（maxn>1 slot2、>2 slot3）；
3/5 slot[p3..p3+p4) 同 alpha 公式、t→-48·p4，3 黑填+mode0x10001、
5 首矩形 BG 恢复+mode0x10021，p2 非 0/1 只黑填/恢复不贴图；
4 p2=0 时 256→0、否则 0→256，步长 ∓2，mode0x2000000 累积贴 slot0；
6–9/0/11+ no-op（本轮修）；10 p2=0 时 0→256、否则 256→0 步长 ±2，
黑填 slot0 矩形+mode0x400001 径向（alpha=t、半径 (256-t)/16、表
+0x1ca0），移植仍黑底 alpha 近似未做径向。

## SPRITE 别名槽核对

FUN_004065d0 直写 slot surface（slot·0x80+0x3c4）+dst/src 矩形
（dst/src+图尺寸，默认 0），不登记槽名、不绘制。别名 0=BG 面、
1=脸图面、3=覆盖面、5=掩膜面：移植三分离（surface/槽名/可见层）
一致，SPRITE0 只换面不可见、ANIM4 后才显（test_cold_fx X2 断言）；
slot5 同步掩膜字节平面（本轮）；slot 越界原版照写、移植限 0..7
（安全差异保留）。槽名原版 strncpy 16 字节（FUN_00410120），
移植 64 字节，长名同名判断差异未改（本作名均短）。

## 近似/未做

- 38–43 径向模糊（mode0x400000/400001，alpha=256-cur、半径
  cur/16、径向表 +0x1ca0）仍交叉近似；ANIM10 径向同。
- 48–55 mode0x121、60–65 mode4/5、90/91 mode0 三贴的像素公式
  未逐指令确证，交叉/加算近似。
- 82–89/68/69 原版在保留显示面上逐帧累积贴图（handler 无快照
  恢复），移植每帧以终态公式重合成，中间曲线近似、终态一致。
- 106 逐行正弦波纹仍整帧横移近似。
- MASK121 字节流 RGB 经 565 量化；120 强制 8bpp 索引化未确证。
- BG_FADE mode≠0 场景面以当前保留合成为准，hold6/窗口区等
  边缘情形未逐一对原版；同名再次预合成 alpha 保留未确证。

## 验证

- make ASAN=1 test PAK=~/workspace/yami-game/SCR.pak 全绿
  （arch/launcher/gswin5/render/audio/save/orig_save/engine/
  headless/vm）。
- 真包触发截图 shots-cold-fx/：effect38/48/61(mid/end)/69/82/
  90/92/106/44、anim2_sprite、bgfade_mode1(mid/end)，fail=0。
