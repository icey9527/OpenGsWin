# PC 操作逆向与触屏映射
原版只有确认(bit0 左键/Space/Enter/中键)、取消(bit1 右键/Esc)、滚轮上下三原语，无右键菜单。
- 右键/Esc：正文隐藏对话框(再点恢复)、backlog 退出、系统画面返回(TITLE_B 不应用)、chip 菜单 flags bit0 选 chip0、选择肢无效。
- 滚轮下：只推进 MSG/PAUSE、backlog 向新逐条（最新不退出）、光标下移；不触发 WAIT_ALT/SE_WAIT/MOVIE/转场/选择选中/ONKEY。滚轮上：正文进 backlog(历史>=2、窗口可见、不在转场/动画)、backlog 向旧逐条、光标态 prev（菜单/书本/鉴赏/确认/系统画面不进 backlog）。Backlog 显示3条，点条目重播语音，左键不退出。TITLE_B 右键取消不应用暂存。
- Ctrl 按住快进；方向键移光标，↑进 backlog，↓不推进。
- 菜单/加速键：F1 存档画面 F2 读档 F3 设置 F7 SYSG400、A Auto、K Skip、S 快存103、L 快读103、T 回标题、Ctrl+R 上一选择肢(槽102)、F5/Alt+Enter 全屏。菜单标注 Ctrl+字母实际资源 fVirt 为 Shift(疑原版 bug)。死菜单项不复活。
触屏：单击=确认；长按/双指点按=取消；上滑=滚轮上；下滑=滚轮下；折叠菜单=存档/读档/设置/回想/隐藏窗口/自动/快进/回标题/快存/快读/上一选择肢/按住快进/返回游戏列表。GsWin5 同菜单：隐藏/快存/快读（进程内快照）可用，未接项提示未实现不推进。逐函数对账见 docs/input-audit.md。
