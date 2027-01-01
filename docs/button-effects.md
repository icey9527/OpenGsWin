# 按钮效果修复（fix/button-effects，基于 b897ffd）

三路审计确证差异的实施记录。真机未验（无真机结果），以下均为代码+合成/真 SCR ASan 测试结论。

## 已修

1. **EFFECT 10–17 方向/步长**：10/12 黑→新、11/13 新(prev)→黑、14/16 白→新、15/17 新(prev)→白；11/13/15/17 入口先合成新画面再快照。步长 10/11/14/15=4、12/13/16/17=8，opt3 按 base 缩放（2=×2、3=×4）。logo 总时长随之 1.6+2.5+1.6s（64 帧@40fps + WAIT + 64 帧）。
2. **BOOK_SEL**：悬停 nse612(SE UI 通道)+lse532(BGM0 loop、loopPoint 0x29800)，移出 256 帧淡出停，选中停 BGM0；入场 effect18 转场期不输入（tap/hover 均挡）；选中保留 book 画面至下次 BG。
3. **选择肢**：退出动画 512 步8（skip/字节5关 256），前半未选缩小淡出、后半选中，VM 阻塞至动画完才 choose；入场居中缩放+文字同 alpha、20ms 步进、skip 即时；glow 全肢更新、非悬停 −4 衰减、悬停步长重置 2、hover 未命中清 −1；空白 tap 清 skip+auto，选中按字节16（switches[0]=1）停 skip；键盘 cursor 初值 0（下→1、上→末），确认只选 hover（`ogs2_engine_choice_confirm`，Linux 确认键已接）；文字字节长居中（len×12）。壳层标签 alpha 按 `ogs2_engine_choice_factor` 同步。
4. **菜单 chip**：抑制位 0x01000000 时 RUN 不全画、只画 hover 过的 chip（per-chip drawn，MENU_FREE/RUN/hover 置位）；tap 重叠取最先与 hover 一致；选中保留 chip 至下次 BG；flags 0x100000+字节6（switches[3]）转场后 hover=0；opcode 179 默认说明文（hover 说明优先）；MENU_INIT 不清图集；N∉[1,3] 死 chip 占位不画不命中；标签/说明截断不丢弃。
5. **窗口 6 按钮**：门控/冷却失败落穿 return 0、仅成功消费；冷却冻结悬停与按下态，5/6 按下保持冷却期、3 保持到 backlog 退出；悬停逐钮谓词；UI 音独立通道 5 绕 skip 抑制（btn2 关 skip SSE002 必响）；btn1 开查 !skip&&!ctrl、btn2 开查 !auto、btn5 查快存存在+auto/skip 关、btn6 查 auto/skip 关+即时写 System（新 `system_write_cb`，iOS/Linux 壳已接）、btn3 进入成功才 SSE003、btn4 左键退出 SSE002+载图失败不进入；auto 不误清 G50（mirror 只在 skip 路径清 0xF00F）。
6. **TITLE_A**：槽命中 x=107+313col（绘制同步 +8）；页签悬停源 (300+30i,0)、点击 NSE612；返回悬停源 460、点击/右键 SSE002；确认是 SSE001、否/右键只关框 SSE002；空槽存 SSE001；存后停留 32 帧或点按再退出；读失败退出画面；载图失败不进入（命令返回 0）。
7. **TITLE_B**：chip SSE003、确认 SSE001、右键 SSE002；组A clamp 1..3；全屏即时生效不暂存（取消不回滚）；提交重新启用 BGM/SE 重启播放；滑杆预览音（SE/BGM/语音，tap 等价松手后播）。
8. **logo/折叠菜单**：重播 logo 只清 G70 回 TITLE（不清 G100/101/2566）；TITLE 装载统一全重置（清 fb 黑/backlog/台词/音频名/deferred/flicker/G500/mirror G50），脚本跳转回 TITLE 与 command 4/7 共用；命令门控（存/读/设置/回想/隐藏/自动/快进在 logo/转场/选择/书本/系统画面/done 按谓词挡，`ogs2_engine_command`/toggle 返回码，壳层被挡不关面板）；auto/skip 互斥（含脚本 AUTO_SET/SKIP_SET）；EFFECT/WAIT/WAIT_ALT/PAUSE 入口 skip/Ctrl 瞬时 bypass；load 全校验后提交（坏档不改状态，VM 原子 load 后才提交引擎字段）、save 查写盘返回（TITLE_A/快存/壳层）；文字速度 level 单源（`text_speed` 只作派生/存档兼容字段）。

## 未做 / 待真机确认

- 真机未验：全部声音（nse612/lse532/NSE612/SSE00x 资源名大小写按审计原文）、BOOK 淡出时长、选择肢缩放观感、TITLE_A 槽绘制 +8 偏移、窗口按钮落穿手感均待真机。
- glow「步长重置 2」按悬停切换时该肢呼吸步长重置为 2 实施，确切原版曲线未逐帧对账。
- 字节16 停 skip 按 switches[0]=1 启用实施；字节6 按 switches[3]=1 实施。极性若与原版相反需翻转。
- opt3 缩放按 2=×2、3=×4 实施（base4 时与旧绝对值 8/16 一致）。
- 滑杆预览音：BGM/语音重播当前曲目名，无当前曲目时不响；原版预览曲目未确证。
- 命令门控中 logo 判定为 TITLE 且 G[70]==0 且菜单未出；其余谓词为状态组合，未逐条对原版菜单栏灰显表。
- iOS 选择肢标签只同步 alpha，未同步缩放变换（核心帧已缩放）。
- 存档格式未变：chip drawn/dead 由 states/flags 恢复推导，默认说明文不入存档。

## 2027-01-01 AUTO/SKIP 专项
- 逐函数对伪C：btn1(750,488)/btn2(750,515) 17x17、src=(0/17,25+17*state)、开SSE003/关SSE002；A/K加速键（FUN_0040fc40 case3/2）原版无SE，移植toggle无SE一致；auto独立this+0xc不进G50，skip开G50|1、关清0xF00F（FUN_00402510/00402920）；auto定时只按有/无语音表{400,1000,3000}/{600,1500,3500}不等语音播完（FUN_004041a0 case0x67/68/6b），104固定2600ms；skip1瞬显等点击、真快进Ctrl；PAUSE中开auto不转定时与原版一致。
- 修：UI音受cfg25 SE开关（FUN_00424050入口查0x19，原移植绕过）；小键盘0锁存强制越过未读（flags bit12，FUN_004041a0：边沿置位、再按/确认清，MSG快进+未读不停+PAUSE旁路），Linux KP0/Windows VK_NUMPAD0接线，tap确认清锁存；Linux折叠菜单/Windows Tab面板补自动阅读(A)/跳过(K)项显示开关态；桌面失焦清Ctrl防粘连（SDL FOCUS_LOST/WM_KILLFOCUS）。
- 实跑真包截图 your_files/OpenGsWin/shots-buttons-20270101/（normal/btn hover/auto on/advancing/skip on/advancing/tap停/cmd）。
- 未确证：窗口按钮悬停音（原版无记录，移植无声）、冷却跨钮冻结、字节16极性、skip时等待光标（移植照闪）。
- 续修（原版审计全报告到达后更正上条两处误读）：auto 先等语音播完再启动定时表（L2740-2792），104 的 2600ms 是死代码与 auto 共表，分页满定时=等级×1000 不查语音；skip1/Ctrl/锁存瞬显+合成确认同帧推进（约50条/秒上限），非瞬显等点击——移植此前 skip 开了不推进，已修（含中途开 skip 未读停）；SKIP_SET/AUTO_SET setter 不互斥清对方（脚本可双开，互斥只靠 btn/菜单谓词）；WAIT/WAIT_ALT 仅 skip 绕过、Ctrl 不绕；点击清 auto 后已启动定时继续到期推进，点击只清模式不补全页；btn1 谓词模式字全0含小键盘锁存；等待光标 skip/Ctrl/锁存不出现。
