# 蒙版遮罩专项 2027-01-01

用户批准继续后逐函数对原版伪C+汇编（YAMI.EXE objdump），真包实跑截图
`shots-mask-20270101/`（B100_03 TRMASK33 百叶窗 EFFECT21）。

## 逐函数台账

| 函数 | 结论 |
|---|---|
| FUN_004071b0 MASK handler | 120→slot5 type1、121→type2；移植同路 load_image。本作只用 120（52 次，19 张 TRMASK 全 800x600 8bpp），121 未用 |
| FUN_00410010 加载 | type1 强制 8bpp（FUN_004248c0 flag=8）、type2 强制 32bpp（flag=0x20）、type0 自动。移植按 GRP 文件 bpp 解码，TRMASK 本就是 8bpp 等价；121 的 32bpp 掩膜 worker 仍按 1B/px 读字节平面，语义未确证、未模拟 |
| FUN_00410120 名字登记 | slot5 名+S 镜像，移植 mirror_slot_name 一致 |
| FUN_004065d0 SPRITE slot5 | 直写 surface 不登记名；移植同步 mask、名字不动，一致。dst/src 矩形不参与掩膜采样（handler 参数偏移恒 0） |
| FUN_004075e0 EFFECT handler | type/flag/opt2 软边/opt3 速度档；本作 EFFECT 只给 type，flag/opt 全省略=0，软边 0→64 |
| FUN_00420690 启动 | 20 步长 4×速度、21 步长 2×、92 步长 2，cur0→end256，mask surface=slot5（DAT+0x644），移植量程一致 |
| update handler 0x4218c0 | 先不透明贴旧面（prev），再 mode 0x80001 贴新面，参数 [0x80001,256,cur,soft,mask,0,0]；移植 mask_blend(prev,fb) 一致 |
| FUN_00428360 mode 分发 | 0x80001→虚表+0x20（0x45a8ac+0x20=0x430c50） |
| 0x430c50 掩膜实现 | cur=256 委托不透明贴；cur%512=0 不绘制；soft 钳 0..511（0=硬边）；LUT 前 cur-1 项 255、爬升 alpha=255-floor(255k/soft)、其余 0。**移植原写 ceil，爬升每像素差 1，已修 floor 并加断言** |
| FUN_00433c90 worker | 掩膜字节查 LUT、alpha 表混合；移植索引值优先（非调色板平均）一致 |
| FUN_00411e50 SYSG001M 命中 | x[1,799] y[391,599]，像素值 1..6 按钮号，y-390 采样；移植一致（触屏扩张兜底为移植附加） |
| SYSG402 命中 | id=索引-0x21、全解锁 0-6→19；移植一致 |
| BG_FADE 边缘 alpha | 椭圆暗角来自覆盖层四边渐隐（量测拟合，非掩膜）；四处 overlay 重载路径（BG_FADE/读档/原版档/上一选择肢）均已调用 add_edge_alpha |

## 脚本普查（真 SCR.pak）

MASK 52 次全 120，TRMASK30 最多（16 次）；EFFECT 掩膜类 21 共 49 次、
20 共 1 次、92 未用；EFFECT 参数恒只有 type。BG_FADE 恒 type19。

## 未确证

- MASK121 32bpp 掩膜字节语义（本作未用）。
- 掩膜图小于帧/部分矩形转场时原版裁剪与移植 m=255 保留旧面等价性
  （全帧 800x600 掩膜下无差异）。
- 边缘 alpha 公式仍为对比图量测拟合，未动态确证。
- 真机观感待用户确认（百叶窗转场截图已实跑）。
