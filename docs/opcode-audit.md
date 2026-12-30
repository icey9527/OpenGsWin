# Opcode 全量审计（55 个实际用到）

对照 yami opcode 分支 dispatch/update 伪代码与 exe 反汇编 handler 交叉验证。
参数省略通则：首个省略后其后全取默认（arg_seq）；字符串表达式求值后进事件缓冲，
整数参数保留原始序号不压缩。变量 V/G 各 5000、S 500×128B。
比较符 sub_4094f0：0x34 >、0x35 >=、0x36 <、0x37 <=、0x38 !=、0x39 ==，
字符串只认 ==/!=，非法恒假。

| op | 名称 | 参数/语义 | 现实现 |
|---|---|---|---|
|2|END|无参停机|done|
|75|ONKEY|kind,ms,label 不阻塞；kind0 点按/kind1 定时/kind2 静止定时，update 抢占|三 kind 抢占触发清等待|
|76|CLR_FLAG|注销 ONKEY|一致|
|77|TIMER_RST|基准=now 同帧继续|一致|
|78|WAIT|绝对时刻，skip 旁路，点按不跳|只 skip 旁路|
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
|119|SPRITE|slot,name,dstX,dstY,srcX,srcY；只加载不绘制，槽别名 0/1/3/5|别名替换对应层不改槽名，ANIM 显示|
|120|MASK|name slot5 掩膜不绘制|一致，121 同|
|126|EFFECT|type,flag,opt2 软边,opt3 速度档；瞬时 type 集不阻塞|opt 接通，瞬时集，flag1 恢复窗口|
|128|BG_FADE|name,type,flag,x,y,mode；mode0 空槽非 BLACK 两段 type84+脚本 type|两段 pending，终态 alpha255|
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
|160|SE_PLAY|name,chan,loop,vol,pan,loopPoint（vol/pan 与 BGM 反）|全参数|
|168|SE_VOL_FADE|chan,target,dur=1000 音量淡变不停止|增益插值|
|169|SE_PAN_FADE|同上声像淡变（旧记录 168/169 对调）|声像插值|
|180/181|VOICE_PAN_FADE|两者都是声像（原版 bug）|声像插值|
|171|BGM_VOL_FADE|同上 BGM|增益插值|
|172|MENU_INIT|flags，清 chip/图集|清 atlas/thumb|
|173|MENU_FREE|抑制位 0x01000000 不初绘 chip|一致|
|174|MENU_RUN|type,flag,opt2,opt3；转场期不点选|两阶段，真实 flag|
|175|MENU_BG|name 只装图集|一致|
|177|MENU_BTN|N≤10,x,y,w,h,src×N,label,[desc]；三命中模式|0x10000000 矩形/0x20000000 alpha/色键|
|186|MOVIE|实为 BG 平移 x0,y0,dx,dy,x1,y1,clickSkip|平移状态机|
|208|TITLE_A|读档系统画面独立面|title_bg 独立，5页×20槽|
|210|TITLE_B|设置系统画面独立面|滑杆/开关/单选|
|212|BOOK_SEL|V[52] 模式，结果 V[51]，独立图集|book_atlas 独立，清脸图/chip|
|244|ANIM|type,p2,p3,p4；阻塞不可跳|alpha/黑填，模糊半径未做|
|245|THUMB|x,y,w,h,srcX,srcY 图集贴场景|登记合成，BG/MENU_INIT 清|

未用 70 个：dispatch 有 handler 125 个，default 131 个原版报错停机；
移植打桩跳过并计数，unknown_count 回归断言为 0（真 SCR 不触发）。
其中 VM 流程类未用 opcode 对账（2026-12-31）：11 停机、79 elapsed>arg 跳标签、
80 写 G[51..55] 日期时间、92 随机赋值、97 字符串赋值、104 MSG 变体（同 103 handler）、
107 文本/变量指令、142 no-op、145 SEL_START type0（默认色 0xfafafa）、149 跳保存点、
150/151 窗口类；现实现 92/97/104 已接，79/80/107/145/149 未做（本游戏未用）。
错误策略偏差【确证】：原版多数 handler 失败后推进跳过（GOTO 标签缺失重执行、
JUMP_SCR 失败重载旧脚本、CALL 栈满钳制覆盖、RET_SCR 加载失败仍弹栈），
移植多返回 ERROR 停机，为安全降级，未按原版容错复刻。
音频通道 BGM2/SE5/VOICE5，dB 衰减公式 clamp((3*cfg-vol)*10,-10000,0)，
skip 高速延迟登记补播、0x1111 一次性 SE/语音不播。
System.sav：原版格式（config+G 段），启动读、退出/存档写，旧自定格式迁移读取。
未验：真实 GRP 行序/alpha、SYSG002 尺寸、BOOK 光晕粒子、ANIM 模糊、
TITLE_A 章节元数据、Ports 真机、iOS 真机布局。
