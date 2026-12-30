# logo/按钮/全函数对账（fix/logo-all-audit）

logo（2026-12-31 更正）：exe 初始化读 System.sav 后清 G[70..79]=0，TITLE 脚本 IF G70==0 播 SYSGLOGO 后置1，故 logo 每冷启动都播、非仅首运行；G[100]==0 才是首运行（置1跳 OP 进正篇），G[100]==1 时 logo 后进主菜单。旧结论「仅首运行、持久化后不再播」错误。折叠菜单「重播logo」清 G70 回 TITLE（不清 G100）。详见 docs/logo-ui-modes.md。
按钮：壳层 gameRect 单源换算无系统偏移（绘制/触摸同矩形）；不一致来自门控落穿，已修 chip/窗口按钮吞 tap、ScaleToFill、TITLE_A 矩形对齐。壳菜单按钮在本分支左上角，真机若右上角请核 OGSBuildHash。
本轮已修：G50镜像、auto抑制SE、EFFECT瞬时1/4/5/6/7与opt3、BG清sprite、CHARA同名、chip贴图模式位、VOICE_WAIT162、语音淡变落SE通道、PAUSE/SE_WAIT skip出口、窗口冷却只5/6。
未做：已读按脚本分表、backlog存档/预处理、选择肢入场缩放退出、SYSG001M像素命中、ANIM闪烁模糊、EFFECT逐类型、禁则11项、存档音频全通道、TITLE_A/B逐矩形（伪C中途丢失待重生成）。
