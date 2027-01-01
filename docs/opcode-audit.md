# Opcode 全量审计（55 个实际用到）

对照 yami opcode 分支 dispatch/update 伪代码与 exe 反汇编 handler 交叉验证。
参数省略通则：首个省略后其后全取默认（arg_seq）；字符串表达式求值后进事件缓冲，
整数参数保留原始序号不压缩。变量 V/G 各 5000、S 500×128B。
比较符 sub_4094f0：0x34 >、0x35 >=、0x36 <、0x37 <=、0x38 !=、0x39 ==，
字符串只认 ==/!=，非法恒假。

| op | 名称 | 参数/语义 | 现实现 |
|---|---|---|---|
|2|END|无参停机|done|
|75|ONKEY|kind,ms,label 不阻塞；kind0 confirm/kind1 定时/kind2 静止定时（鼠标位移+confirm/cancel 重置）|三 kind 触发清游戏阻塞态；系统画面期间不触发；不清 menu_flags/窗口隐藏|
|76|CLR_FLAG|注销 ONKEY|一致|
|77|TIMER_RST|基准=now 同帧继续|一致|
|78|WAIT|绝对时刻（TIMER_RST 基准），skip 入口旁路，点按不跳|skip/Ctrl 入口旁路（Ctrl 为移植适配，原版 flags 0x11 不含 Ctrl 位）；等待中开 skip 不旁路|
|82|SKIP_SET|置 skip 位，镜像 G[50]|skip_mode+G[50]，取消补播延迟音频|
|83|BTN_EN|窗口按钮开关|存 btn_enabled|
|85|AUTO_SET|auto，MSG 定时翻页、PAUSE 1000ms|一致|
|87|TITLE_RET|实为退出程序（0x4038B5 PostMessage 0x40E→DestroyWindow）|停声+done，壳层写 System.sav|
|88|WAIT_ALT|ms,clickSkip=0，skip 旁路|一致|
|89|PAUSE|skip 直通/auto 1000ms/等点按|一致|
|91|FILL|起始,个数,值；原版差一，填满末槽拒绝|照抄差一|
|96|SET|左 V/G，assign_op 0x2f/0x3e-0x46|kind16 拒绝，算术回绕|
|103/104|MSG|正文索引+语音索引；逐字/skip/auto/语音|skip2 不阻塞不播，skip1 瞬显，auto 定时表，推进停语音|
|118|BG|name,dstX,dstY,srcX,srcY；成功后清 slot2/3|成功后清层+thumbs|
|119|SPRITE|slot,name,dstX,dstY,srcX,srcY；只加载不绘制|只写 surface 不登记槽名不动可见层，ANIM 显示；空槽判断看槽名|
|120|MASK|name slot5 掩膜不绘制|一致，121 同|
|126|EFFECT|type,flag,opt2 软边,opt3 速度档（2/3 才生效）；瞬时 type 集不阻塞|逐类型量程/步长/终态停黑白压暗已对伪C（含 44/45）；速度表基值与 opt3 倍率未确证|
|128|BG_FADE|name,type=0,flag,x,y,mode；mode0 空槽非 BLACK 两段 type84(idx2)+脚本 type|两段 pending（哨兵 -1，type0 合法第二段），终态 alpha255；mode!=0 近似单段未确证|
|129|EFFECT2|type,flag；slot3 空 no-op，非空清覆盖+第二段 type87|一致|
|131|CHARA|name,visible=1；同名跳过，异名先清再载|失败清脸，省略默认显示|
|132|WIN_HIDE|清 slot1 脸图，不关窗口|一致|
|137|JUMP_SCR|脚本名截16大写，当前上下文清零|一致|
|138|CALL_SCR|压上下文，栈深上限15|帧深16含当前|
|139|RET_SCR|弹上下文，栈空报错|一致|
|140|GOTO|标签，先清 IF 深度|一致|
|141|GOTO_IF|左,右,标签；标签先求值，真清 IF|一致|
|143|GOSUB|单槽返回点，嵌套覆盖|一致|
|144|RETSUB|跳单槽不清槽|一致|
|146|SEL_START|收集选择肢，不清 skip/auto|一致|
|147|SEL_END|呈现等待，悬停/键盘/点选 sse001|坐标表 x170，SYSG002/003，命中内缩|
|148|SEL_ITEM|文本,标签,颜色=0xA2A2A2，上限6|颜色非禁用，全部可点|
|151|WIN_CLR|清文本，选择呈现中 no-op|一致|
|152|IF|条件链 dep/logic，IF 栈上限127|布尔栈实现|
|153|ELSE|已取跳段尾|一致|
|154|ELIF|已取不求值|一致|
|155|ENDIF|深度-1|空栈 no-op|
|156|BGM_STOP|chan=0 立停该通道|按通道|
|157|BGM_PLAY|name,chan,loop=1,pan,vol,loopPoint(PCM帧)|全参数，pan×10|
|158|SE_STOP|chan=0 立停|按通道|
|159|SE_WAIT|chan；点按/skip/播完停该通道|按通道（本游戏 chan2-4，原版 ch0/1 查 BGM bug 不触发）|
|160|SE_PLAY|name,chan,loop,pan,vol,loopPoint（与 BGM 同序）|全参数|
|168|SE_PAN_FADE|chan,target,dur=1000 声像淡变不停止|声像插值|
|169|SE_VOL_FADE|同上音量淡变（2026-12-31 对账纠正）|增益插值|
|180/181|VOICE_FADE|落 SE 同索引通道音量（原版双重 bug）|增益插值|
|171|BGM_VOL_FADE|同上 BGM|增益插值|
|172|MENU_INIT|flags，清旧 chip（不清图集/hover/cursor，MENU_FREE 才清 hover/cursor）|清 chip/thumb/默认说明，保留图集|
|173|MENU_FREE|抑制位 0x01000000 不初绘 chip|一致|
|174|MENU_RUN|type,flag,opt2,opt3；转场期不点选|两阶段，真实 flag|
|175|MENU_BG|name 只装图集|一致|
|176|MENU_KEY|图集色键点 x,y（本包未用）|该点像素设色键，影响色键绘制/命中；原版边界疑似越界一像素，移植只取图内|
|177|MENU_BTN|N,x,y,w,h,src×N,label,[desc]；N 不在 1..3 为死 chip；三命中模式|命中与绘制同分三模式：0x10000000 矩形不透明/0x20000000 alpha 命中+逐像素 alpha 绘制/皆无色键；触屏命中扩张 8px 非原版几何（原版严格内点）|
|186|MOVIE|实为 BG 平移 x0,y0,dx,dy,x1,y1,clickSkip|平移状态机|
|208|TITLE_A|读档系统画面独立面|title_bg 独立，5页×20槽|
|210|TITLE_B|设置系统画面独立面|滑杆/开关/单选|
|212|BOOK_SEL|V[52] 模式，结果 V[51]，独立图集|book_atlas 独立，清脸图/chip|
|244|ANIM|type,p2,p3,p4；阻塞不可跳（type1 p2=0/1 后台）|alpha/黑填/水平盒模糊；type2/3 只全局 alpha、type5 逐像素 alpha（mode 位推断）；type10 径向未做|
|245|THUMB|x,y,w,h,srcX,srcY 图集贴场景|登记合成，BG/MENU_INIT 清|

未用 70 个：dispatch 有 handler 125 个，default 131 个原版报错停机；
移植打桩跳过并计数，unknown_count 回归断言为 0（真 SCR 不触发）。
2027-01-01 冷门 A 组全量对账见 docs/cold-opcode-unused.md：
已接 14（92/97/104/121/150/161-163/168/170/176/179-181）、
新接 21（5/11/24/79/80/86/134/142/145/149/183/194/206/207/209/211/
223/224/226/227/243）、标注不做 35（107 列表消费方不明、100 外部
执行/84 按键注入危险、127/188-193/200-205/222 粒子动画子系统等）。
错误策略（2027-01-01 冷门 A2 复核，见 docs/cold-audit-opcode-vm.md）：
handler 求值失败/越界不写推进、CALL 栈满钳制、IF/SEL 部分添加等
已按原版容错复刻；仅 GOTO 标签缺失/CALL 加载失败（原版重执行
无限循环）与读越界内存类保留 ERROR/降级。
音频通道 BGM2/SE5/VOICE5，dB 衰减公式 clamp((3*cfg-vol)*10,-10000,0)，
skip 高速延迟登记补播、0x1111 一次性 SE/语音不播。
System.sav：原版格式（config+G 段），启动读、退出/存档写，旧自定格式迁移读取。
未验：真实 GRP 行序/alpha、SYSG002 尺寸、BOOK 光晕粒子、ANIM type10 径向、
TITLE_A 章节元数据、Ports 真机、iOS 真机布局。

## 全面自查分路4（2026-12-31，脚本驱动画面特殊逻辑）

已修（确证）：MENU alpha 位 chip/THUMB 改逐像素 alpha 绘制
（旧误作色键，伪 C mode 0x21）；opcode176 色键点接通；
EFFECT 44（256->0 步长-4）/45（0->256 步长 4）补量程；
BG_FADE 省略 type 默认改 0（旧自创 19），并修 pending 哨兵
0 与 type0 第二段冲突（改 -1，旧实现第二段永不执行、
覆盖层停 alpha128+压暗）；ANIM type2/3 改只乘全局 alpha
（mode 0x10001，黑填上淡入终态不透明）、type5 逐像素 alpha
（0x10021）——mode 到 worker 的虚表选择不在伪 C，此为
强推断；MSG 双流 shown 分配改与正文一致的控制码集
（旧只认 #F/#B/#N，#D/#S/#M/#W 误计入 stream1）；
ONKEY kind2 同坐标重复 hover 不再重置 idle、系统画面
（TITLE/确认/SYSG400/backlog）期间不触发、触发不清
menu_flags/window_hidden。

未确证/近似（不冒充原版）：EFFECT update 函数表在伪 C
缺失段——38-42 径向、90/91/93、44/45 像素变换以交叉
近似，量程/步长/时长已确证；震动 100-106 步长启动函数
未设置，现衰减与波形近似；速度表基值（现取 2）与 opt3
档 2/3 倍率（现 x2/x4）表不在伪 C；掩膜 20/21 软边公式
与 92 是否用 opt2 软边未确证；BG_FADE mode!=0（恒重载+
BG alpha128 预合成）近似单段，本包 mode 恒省略；MENU
flags 0x10000 单独语义与 MENU_FREE 快照面等价未确证，
chip 触屏命中扩张 8px 为移植适配；MSG #N/#M 显示不展开
（backlog 展开，#M 原版预处理有死循环 bug 不照抄）、
#D/#S 消费脚本后续节点求值未接（本包不用，展开为空）、
#W 逐字绘制原版画出 '#' 现零宽、第二次 #B 显示不覆盖
第二流（backlog 覆盖）、backlog 分隔串与禁则表内容不在
伪 C；WAIT/WAIT_ALT/PAUSE 入口 Ctrl 旁路为移植适配，
flags 0x1000 位语义未确证；SPRITE slot 越界原版照写
移植限 0..7，存档不存 sprite global_only（读档后
ANIM type2/3 终态 sprite 按逐像素 alpha 合成）。
