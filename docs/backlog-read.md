# backlog 完整呈现 + 已读分表 + 选择肢曲线（fix/backlog-read）

伪C 出处 ~/workspace/OpenGsWin2-re/decomp.c，逐函数核对。

## backlog

- 条目环形 200（FUN_00414790/14910）：text 384B / voice 32B /
  文本索引 / 语音索引，head 环绕覆盖最旧。预处理
  FUN_00413170+4133c0：#B 切第二流后拼接（分隔串 DAT_0045fb48
  exe .data 实读 "\n" 确证）、#N/#M 展开名字输入名（this+0x6a0/0x6b0，
  `ogs2_engine_set_player_names`，未设为空）、#D/#S 原版消费
  脚本后续节点（全角数字/字符串），本游戏不用且 VM 事件无此
  操作数，展开为空标注；其余 #X 保留（#F 绘制剥）。截断
  383B+NUL / voice 31B+NUL。读档首条去重 FUN_00414860
  （文本+文本索引同才去重，load 置标志）。
- 呈现 FUN_0040d1d0/d4b0/d7d0：进门条数>=2，每页 3 条上旧下新
  [prevprev,prev,current]，条目 x=150(EV)/210、y=64+104i、
  w=528、h=104，悬停色 0xffff6262、常色白，仅有语音条目可
  悬停/点按重播（FUN_0040d500），左键不退出，右键取消退出。
  滚动逐条（FUN_0040d680/6e0，count<3 不滚，最新处滚轮下不
  退出），箭头命中 (760..775,78..93)/(760..775,353..368)。
- 背景图 SYSG012（装载处确证）：滚动条拇指源 (0x36,0x170,19x19)
  dst x=758、y=316-page*204/(count-3)（FUN_0040cd70），箭头源
  y=0x170/0x181、x=状态*17、dst (759,77)/(759,352)
  （FUN_0040d010/d090），拖动 FUN_0040ced0/cf60。2026-12-31
  修正：原版不压暗/不深蓝底，当前画面快照上画条目，SYSG012
  整图贴 dst (685,40)（源矩形右下未确证，整图贴待真机核裁剪）；
  深蓝底已删。箭头按下态 2 触屏未跟踪，只画 0/1。
- 存档序列化 backlog 本体由另一路负责；本路只做内存呈现与
  条目结构，load 后置去重标志。合并时注意条目结构已改为
  固定环形数组（原 malloc 数组已删）。

## AUTO 与 backlog（2027-01-01 专项）

- 记录时机：MSG 到达即入环（FUN_00409860 调 FUN_00414790），
  auto/skip 推进同理；逐字中途进 backlog 可见当前句全文。
- auto 定时墙钟：FUN_004041a0 case 0x6c/0x6d 用 timeGetTime
  时间戳（start this+0x393ac、need this+0x393b0），backlog
  处理 FUN_0040c970 在 MSG switch 前 return 冻结画面但不重置
  时间戳——backlog 里待的时间计入 auto 等待，待久退出即推进
  （已修：armed 时 backlog 期间累积 msg_auto_ms；等语音阶段
  定时未启动则不计）。语音在 backlog 期间继续播，重播占语音
  通道、auto 等其播完（原版同通道）。
- 门控不对称是原版：skip 谓词 FUN_0040fee0 含 backlog 位
  this+0x1c 挡，auto 谓词 FUN_0040ff10 不含——backlog 中可
  开关 auto、不可开 skip。btn3 进入只查条数>1
  （FUN_0040d180）+窗口按钮总门，滚轮上另查窗口可见/非转场。
- 读档/重置清 msg_auto_armed（防无 auto 自动推进）。

## 已读分表 MSRF.DAT

- 每脚本独立 bitset（FUN_00426f80 切表/427180 存表/4276f0 查/
  427720 标记）：脚本名大写截断 16B + 字符串总数
  （VM `ogs2_vm_string_count`，原版 this+0xd70），总数 0 不切；
  尺寸 ceil(总数/8) 与文件记录不符整表丢弃清零。
- 文件：头 {u32 条目数, u32 8} + 条目 24B {char name[16],
  u32 长, u32 偏移} + bitset 拼接，偏移相对 bitset 区首。
  壳层回调 load/write（iOS Documents/SAVE/MSRF.DAT、Linux
  saves/SAVE/MSRF.DAT），切表时整文件落盘（原版切表先存旧表），
  析构/saveSystem 时 flush。
- 标记在 MSG 推进完成时（msg_finish：点按/滚轮/auto/Ctrl
  推进；高速 skip 到达即完成），到达不标记。仅普通 skip
  （skip_mode==1）且 cfg12（switches[1]）开时未读停；高速
  skip 不停（原版 exe 中 0x10 位只有清位入口、无置位入口，
  skip_mode==2 不可达与原版一致）。
- 旧 System 尾部全局已读表不迁移：尾部 bits 长度改写 0，
  读旧档忽略该段，System 接口不变。

## 选择肢

- 入场 FUN_00414c90/4120f0 case2：progress 初值 8、50fps
  步长 8、共 32 帧到 256；底图与文字同 factor 缩放（原版
  条目表面缩放，此处逐字形缩放近似标注；壳层标签同步
  transform 缩放）。
- glow FUN_00414de0 逐字：逐肢 alpha/step，首悬停步长 +4，
  alpha>=180 转 -2，alpha<81 且步长<0 转 +2，峰谷不钳制；
  非悬停 -4 衰减，落到 <=0 清零且步长重置 +2；悬停切换
  不重置步长。命中取第一个（FUN_00415140）。
- 文字居中公式 (W-24*字节长/2)/2（FUN_004151b0）核对无误，
  缩放后按 factor 同比。退出动画未动。
