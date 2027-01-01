# 冷门 opcode A 组：70 个未用 handler 全量对账（2027-01-01）

基线 `refactor/arch-common` 3724970，分支 `fix/cold-opcode-unused-20270101`。
调度器 FUN_00403390 外层 switch 共 125 个 case（内层 opcode20 速度档
0..5 不计），减 SCR.pak 普查实际用 55 个（docs/opcode-census.md），
得未用 70 个。下表逐个读 dispatch + handler 伪 C 语义，与移植
vm.c/engine.c 现状对账。状态：**已接**=本分支前已实现并核对；
**新接**=本分支实现+断言；**标注**=语义不明/危险/子系统缺失，
保持打桩跳过（stub 计数），不乱做。

## 已接（14，核对无误）

| op | handler | 语义 | 现实现 |
|---|---|---|---|
|92|FUN_00405690|随机赋值 base+rand%range|vm exec_random（xorshift，序列偏差已标注）|
|97|FUN_004058f0|字符串赋值|vm exec_assign|
|104|FUN_00409860|MSG 变体（同 103）|vm+engine 同 103|
|121|FUN_004071b0|MASK 32bpp 版（120 为 8bpp）|engine handle_stub 120/121|
|150|FUN_0040aa20|窗口显隐淡变阻塞|engine window_fade|
|161|FUN_00408130|VOICE_STOP chan|engine 按通道停+清槽|
|162|同上|VOICE_WAIT chan|engine waiting_voice|
|163|同上|VOICE_PLAY 同 BGM/SE 参数序|engine play_audio_chan|
|168|FUN_00407d90|SE 声像淡变|engine fade is_pan|
|170|FUN_0040e530|BGM 声像淡变|engine fade pan×10|
|176|FUN_00406c90|MENU 图集色键点 x,y|engine 改 colorkey|
|179|FUN_00416440|MENU 默认说明文|engine menu_default_desc|
|180/181|FUN_00408130|VOICE 淡变落 SE 同索引音量（原版双重 bug）|engine 照抄|

## 新接（21，本分支）

| op | handler | 语义 | 实现 |
|---|---|---|---|
|5,24,142,183,223,224,226,227|dispatch break|纯 no-op，仅 Advance IP|vm 显式 no-op（不再计 unknown/stub）|
|11|dispatch caseD_2|与 2 同停机|vm DONE|
|194|FUN_00406340|恒 return 1 无副作用|vm no-op|
|206|FUN_004067d0|拼路径字符串后丢弃恒 return 0，原版死代码|vm no-op（求值失败亦推进）|
|79|FUN_00405b90|now-TIMER_RST 基准>ms（严格）跳标签|vm 事件(ms+标签)→engine 判定 jump_label；标签缺失忽略（原版重执行死循环不照抄）|
|80|FUN_00401a30|本地时间写 G[51..55]=月/日/时/分/星期|vm 事件→engine apply_local_time_g51_55 复用|
|145|dispatch 0x91|SEL_START type0，默认色 0xfafafa；窗口已开清文本、未开显示|vm 记录 sel_ip/type+事件→engine 清文本/瞬时显示；148 默认色按 type|
|149|dispatch 0x95|跳回最近 SEL_START 重收集（ip=指令表[0x11fc]）|vm 按帧 sel_ip 跳回（原版全局索引跨脚本 bug 不照抄）；未记录跳首指令同原版初值|
|86|FUN_00414760|清 backlog 历史（同 TITLE 装载调用）|engine backlog_count/next/page 清零|
|134|FUN_00410120(4)|清 slot4 名|engine 清 slot4_name+S[4]镜像+隐藏可见层，surface 保留|
|207|FUN_004182e0|存档系统画面 SYSG100|engine open_title_a(save=1)|
|209|FUN_0041cec0|SYSG400 鉴赏初始化|engine sysg400_open；stub 后阻塞名单补 sysg400/confirm|
|211|FUN_0041a240|SYSG500 退出确认框（状态 0xe3）|engine open_confirm(2)，缺图不进入同原版|
|243|FUN_0040a5f0|EFFECT2 slot2 版：名空 no-op，非空清名+矩形转场+第二段 type87；高速 skip 只清名|engine 镜像 129（slot2 矩形/skip_mode2 分支）|

注：146 SEL_START type1 同步记录 sel_ip/type（默认色 0xa2a2a2 不变）；
存档导出回退扫描补 145。145/146 原版另有存档快照（FUN_0040f230
写 bd78/1183c + this+0x18=1），移植选择肢入口快照已在引擎
snap_take，未按原版双缓冲复刻（见 98/99）。

## 标注不做（35）

| op | handler | 语义 | 不做理由 |
|---|---|---|---|
|10|FUN_00426000|全屏/窗口切换 arg!=0|壳层拥有全屏偏好，脚本强制会与用户设置打架|
|20|FUN_004296d0|帧间隔档 arg0..5→50/50/30/20/10/5ms|引擎固定 20ms 步进多处写死，改帧率影响全部时序|
|25|dispatch 存 this+0x174|单 int 存字段，伪 C 无读点|消费方不明，存了也无人用=假实现|
|81|SetCursorPos|arg==0 光标 warp 到屏幕右下角|宿主光标，触屏无意义且干扰 hover|
|84|FUN_0042ae10|keybd_event 合成按键（VK1、Alt+L）后停机|系统级按键注入，危险，不做|
|90|DialogBoxParam 0x75|模态对话框，结果写 G[66]|对话框内容（资源）不明，不伪造结果|
|101|DialogBoxParam 0x74|同上另一对话框|同上|
|98|FUN_0040f230(bd78,100)|存档快照入缓冲+this+0x18=1|快照双缓冲模型与移植 snap_take 不一致，半接会错位|
|99|dispatch 清 this+0x18|清快照标志|与 98 成对，98 不接则单独无义|
|100|FUN_00406350|CreateProcess "%s\%s.EXE"，arg 0/2 退出本程序|外部程序执行，危险，永不实现|
|107|FUN_00405cd0|变参表（-1 终止）：int/字符串分别入列表，窗口显示或清文本，阻塞同 MSG update|列表消费方（FUN_00402b40/b80 getter）在伪 C 无调用者，文本展开规则不明；猜 MSG 式显示是发明语义|
|122|FUN_00406a00|立绘变体：arg1 选 slot1/2、名、可选 x/y，立即绘制|slot2 立绘层与现 chara/overlay 模型冲突，视觉未确证|
|123|FUN_0040a370|名/flag/x/y 矩形转场（slot2 矩形 this+0x340）|与 243/BG_FADE 关系未确证|
|124|FUN_004073c0|重绘 chara slot（arg 选 1/2/其它）|保留式合成下重绘语义对应关系不明|
|125|FUN_00407430|同上变体（arg 仅 0/1）|同上|
|127|FUN_00407ac0|≤32 个 int 存 e68 子系统数组|粒子/动画子系统未实现|
|133|FUN_0040aae0|slot4 载图+窗口背景/淡变（状态 0x87）|窗口背景面模型缺失，半接（只载图）会错显|
|182|FUN_00405fb0|GDI Ellipse 描边 x1,y1,x2,y2,线宽,颜色|直绘显示面，保留式合成每帧重组会覆盖|
|184|FUN_004296d0(8)+阻塞|帧间隔 8ms 并阻塞|update 无 0xb8 case，解除阻塞方不明（疑定时器回调）|
|185|FUN_004068f0|5 int+字符串，建 800x600x32 面阻塞，update FUN_004069f0 轮询|疑视频播放子系统，未实现|
|188|FUN_00407b50|9 int 结构体入 e68+阻塞等完成（update 40b1d0）|同 127 子系统|
|189|FUN_00407c50|15 int 版同上|同上|
|190|FUN_004061c0→40b4c0|e68 子系统重置（arg）|同上|
|191|dispatch 阻塞|等 e68 完成（update 40b670）|子系统未实现，打桩跳过=立即完成，安全降级|
|192|FUN_00406220|9 int 入 e68|同 127|
|193|FUN_004062b0|20 int 追加 e68 条目（计数无界检查）|同上；原版越界写更不照抄|
|200|FUN_0040bb20|e6c 子系统重置（读 1 int 后丢弃）|128 槽动画子系统未实现|
|201|FUN_004120c0+阻塞|等 e6c 完成（update 41fc20）|同 191 安全降级|
|202|FUN_0040bb80|9 int 定义 e6c 主条目|同 200|
|203|FUN_0040bc40|10 int 修改 e6c 条目|同上|
|204|FUN_0040bcf0|11 int 定义 e6c 槽条目（槽<128）|同上|
|205|FUN_0040bdb0|10 int 按 type 修改 e6c 槽|同上|
|222|dispatch 阻塞|等 e6c（update FUN_0041f760）|同 191|
|225|FUN_00402620|高速 skip 结束恢复图层快照+清 skip|skip_mode2 入口本身未接，恢复模型缺失|
|239|dispatch goto ef 不推进|系统画面内部状态 0xef（207 等设置），脚本直达原版死循环|不照抄死循环，保持打桩跳过|

## 计数核对

125 handler − 55 实际用 = 70 = 已接 14 + 新接 21 + 标注 35。
真 SCR 不触发以上任何一条（普查），unknown/stub 回归不受影响；
新接路径由合成脚本断言覆盖（vm_test cold_opcode_test、
engine_test test_cold_opcode）。
