# Ghidra 对账差异清单（2026-12-30，fix/ghidra-audit）

反编译全量对账后确证并已修复的差异。旧结论与此冲突时以此为准。

## MENU
- 抑制位是 `0x01000000`，不是 `0x10000000`。旧代码四处误用
  （MENU_FREE 可见性、THUMB 登记、chip/thumb 贴图 alpha 参数），
  TITLE flags 恒带 0x10000000 使菜单 chip 整体被藏。
- flags 三命中模式：`0x10000000`=矩形命中；否则 `0x20000000`=
  alpha 命中；皆无=色键命中（移植以 alpha==0 等价）。
  bit0=右键选 chip0，0x1000=悬停说明文，说明文 mode=(flags>>1)&1。
- MENU_RUN 转场期 tap 只跳过转场，不顺带选中。

## TITLE_A
- 存档背景 SYSG100，读档 SYSG101。面板 dst(108,145)
  src(0,70)-(600,420)，高 350（旧文档 420 错）。
- 页签源：选中 X=300+30i，普通 150+30i，悬停 (180+30i,54)。
  返回按钮悬停源 X=596（旧代码 460 错）。
- 槽号十位恒画（01–09 补零，100 三位）；日期每位推进 9px。
- 空槽存档直存不确认，有档才确认；确认文字条存档源 y=219、
  读档 y=222。页码 config 持久化（System 尾部）。
- 存档补章节 V[50]+日期六字段入存档元数据尾（OGS2META），
  TITLE_A 读元数据不用 mtime；无元数据旧档不画日期/章节。

## TITLE_B
- 音频开关源 y=24*i（BGM/语音/SE），启用源 X=0、禁用 148、悬停 74。
- 五开关索引 1–4 与索引 0 极性相反（选中侧/选中图/未选源坐标表
  见 engine.c draw_title_b）；点击按侧设值不 toggle。
- 设置暂存-确认：开关/单选/五开关/全屏入暂存，确认才应用，
  右键取消不应用；滑杆实时。
- 单选组 A=自动等待（表 400/1000/3000 有语音、600/1500/3500 无，
  索引 clamp(组A-1)），组 B=文字速度（tick 表 0,0,1,2,3，
  派生 0/20/40/60ms）。旧记录语义对调，已接线校正；
  存档/System 文件槽位序保持组A,组B，旧档兼容。

## 音频 opcode
- SE 淡变 168=声像、169=音量（2026-12-31 音频对账纠正，见 audio-audit.md）。
- 语音淡变 180/181 落 SE 同索引音量：原版双重 bug（handler 误判 0xa8 + 更新调 SE setter），照抄。
- 语音 PLAY(163) 参数序 name,chan,loop,vol,pan,loopPoint。

## 模式/已读/字节开关
- auto 不抑制语音；SKIP_SET 非 0 一律 skip1；SEL_START 不清 skip/auto。
- G[50] 掩码镜像：只改 skip bit0/auto bit12，保留脚本其余位
  （掩码位为推断实现）。
- 已读 skip：text index bitset（262144 bit，System 尾部持久化），
  cfg12（字节12）开时 skip 在未读处停住，关时未读可 skip。
  跨脚本同索引碰撞与原版全局表近似。
- byte5（switches[2]）特效开关门控选择肢动画/glow/EFFECT 即时；
  byte9 阴影开关（settings.text_shadow，System 尾部持久化）。

## 输入/overlay
- 系统画面（TITLE/BOOK/SYSG400/backlog）冻结其余 update/tap；
  sprites/overlay 不泄漏进 TITLE/BOOK。
- ONKEY kind0 只由 confirm 触发，提到 overlay 前，清全部阻塞态。
- 滚轮独立入口：滚轮下不触发 WAIT_ALT/SE_WAIT/MOVIE/转场/
  选择选中/ONKEY/窗口按钮；只推进 MSG/PAUSE、backlog 向新逐条、
  choice/menu 光标下移。
- backlog 逐条滚动，最新处滚轮下不退出；进入门 count>=2
  且不在转场/动画/MOVIE/系统画面。
- 窗口按钮冷却 20 帧（400ms）+谓词门控；关 auto/skip 播 SSE002；
  按钮 5 快读不查 BTN_EN（4/6 查）。
- choice hover 初值 -1，入场锁输入，glow 逐肢，byte5 门控。
- SYSG400 鉴赏已实现：401 图块/402 索引命中/说明条/脉冲/退出
  chip/键盘 warp/进出 effect18（规格出处见 ui-audit.md）。

## MSG
- 分页满 4 行（含名字行正文 3 行）等待，清屏继续下一页；
  auto 到时同样翻页，skip1/Ctrl 越过分页等待语义不变。
- 禁则：、。・！？」』】）］｝等不落行首（表 0x45fa28，
  CP932/UTF-8/CP936 三表），核心绘制/分页/iOS wrap 同步。
- #F 即时段整段一次显示；控制码 #D#S#M#W 零宽剥离
  （#M 展开语义未确证，只零宽，未展开）。
- 脸图跟随窗口隐藏；窗口按钮画在文本之下。

## 仍未做/近似（诚实标注）
- #M 展开、G[50] 掩码位推断、已读 bitset 跨脚本碰撞。
  SYSG400 warp 方向映射、BOOK 光晕 alpha 平面语义/rand 序列
  未确证（见 ui-audit.md）。

## ANIM/EFFECT（fix/anim-effect）
- ANIM type2/3/5：水平一维盒模糊窗口 2r+1、alpha+2r=256、边缘
  复制、四通道同滤（FUN_0040be70）；sprite blur 字段 + render
  ogs2_fb_blit_rect_blur_alpha。type1 闪烁：slot7 加色 alpha 表
  [8,24,16,8,24,16] 每4帧循环，p2=2 淡出 t>=96 叠表值/2 后转
  后台、p2=4 淡入 t>=160、p2=1 直呼后台（FUN_00402fd0）。
  type10 径向模糊未确证，只做黑底 alpha，不冒充。
- EFFECT（FUN_004075e0/FUN_00420690，40fps）逐类型 cur/end/step
  表：快照为旧显示面（11/13/15/17/88/89 等不再先合成新画面）；
  82/83 0->160、84 0->128 步长8（20/16帧）；22/23 end50/40/34、
  28-37 量程64/128、38-42 模糊128帧、48-55/60-69 慢快档、
  90/91 90帧、92 掩膜128帧、93 360->0 步长-9 共40帧；震动振幅
  100-102=32/103-105=64/106=128；终态保留（11/13/88/89 停黑、
  15/17 停白、82-84 停压暗，BG/新 EFFECT 清除，窗口在其上）；
  即时 type flag=1 恢复窗口；opt2 仅 ==0 取64；已有特效再起
  返回2不启动。opt3 速度表 DAT_00460704 不在伪C，x2/x4 猜测
  保留（仅 base 派生步长）；38-42 模糊像素变换、90/91/93 变换、
  震动波形/步长未确证，时长量程已按伪C、像素以交叉/锯齿近似。
