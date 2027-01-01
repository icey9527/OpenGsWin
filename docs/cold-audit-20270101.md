# 冷门函数审计 2027-01-01

用户要求全量再查、每个函数调用对照原版、尤其冷门。四路并行：

- A opcode（55 实际冷门参数 + 70 未用）：被执行风险检查拦，未开工，待用户明确批准后重派。
- B 系统 UI：`docs/cold-audit-ui.md`，提交 9484b34。鉴赏脉冲/双重 alpha、书本交错绘制、确认互切面板、backlog 箭头按下重复、滑杆拖动加速预览音、方向 chip 集、窗口淡入淡出 + opcode150、按钮烘入框图面。
- C 特效：`docs/cold-audit-fx.md`，提交 be86624。EFFECT44/45 不存在（十进制误读）、92/93 空 finish、60-69 掩膜加算终态保留、MASK121 字节流、BG_FADE mode≠0 预合成、ANIM 未知 no-op、冷门量程全表。
- D 音频/存档：`docs/cold-audit-audio-save.md`，提交 4bc00de。音频 9 项（声像、loopPoint、通道越界、skip 误播/淡变、WAIT 清槽、预览音类别等）、存档 6 项（IF taken、帧偏移、标志字、backlog 压实、菜单存档重演、图层 mode）。

整合冲突裁决：滑杆保留 B 组拖动/步进逻辑，预览音采用 D 组类别路由（BGM/语音/SE 各查对应开关）。

近似/未做见各组台账；A 组待批准。
