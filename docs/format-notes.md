# 格式要点

- PAK（GswSys PACK 2.0）：头 0x1C，索引 XOR+LZSS，每条 0x28（名字 0x20 + 相对偏移 + 大小），数据在 data_off+相对偏移。
- XOR：`byte[i] ^= i & 0xFF`。LZSS：窗口 0x1000，初始位置 0xFEE，匹配 3..18。
- SCW 3.0.0.3：头 0xC8，载荷压缩时 XOR+LZSS；解压后依次是指令表、字符串表、标签表（每项 16 字节）、代码、字符串区、标签名区。
- 指令：opcode u32 + 总长 u32 + 头共 24 字节 + 参数体；指令表首 u32 为指令在代码区的偏移。
- 输入触摸点按为主，不适配物理按键。
- 两种形态同一核心：通用运行器读数据目录 Documents/game/ 的原版 pak；单游戏版资源打进 bundle game/（仅本地自用，不进公开 Release）。查找优先级：数据目录 > bundle，chs.pak > 原版 pak。
- 小菜单（触屏）：编码 CP932/CP936/UTF-8、文字速度、缩放整数倍/等比铺满、音量、存读档。
- GRP：头 40 字节（comp_size、raw_size、magic 0x0F53FFFF、ver=1、w、h、bpp），载荷 LZSS（comp_size=0 为未压缩）；8bpp=调色板 BGRA 1024 字节+索引，24bpp=BGR，32bpp=BGRA；alpha 全零视为不透明。
- 资源名全无扩展名：按名字精确匹配，类型按所属 PAK 类别+opcode 上下文（必要时 magic）判定，不看扩展名。
- VM（core/src/vm/）：V/G 整数变量、S 字符串变量 500 槽×128B，字符串按字节存；比较 0x34:> 0x35:>= 0x36:< 0x37:<= 0x38:!= 0x39:==（sub_4094f0 原始语义）；FILL 为起始+个数+值；MSG/WAIT 类抛事件，未实现 opcode 打桩计数不静默跳过。
- 文字：CP932/CP936/UTF-8 解码到字形键，图集 `tools/make_atlas.py` 生成（缺失占位方块）；逻辑分辨率 800x600。
- 引擎（core/src/engine/）：BG/CHARA 按名从 GRP 包加载（BLACK 清除），MSG 逐字+点按，WAIT/PAUSE/选择肢等待点按；EFFECT/SPRITE/MENU/ANIM/THUMB/MOVIE 打桩。
- 声音（core/src/audio/）：BGM 2 通道、SE 5 通道、语音 5 通道（原版槽模型），44100Hz 16-bit 立体声拉取式混音；资源无扩展名按 magic 判定，OggS 走 stb_vorbis（公有领域，许可证在文件尾）流式解码，RIFF/WAVE 走 PCM（8/16/24/32-bit，含 float）；重采样线性插值。查找 CHS 包 > BGM/SE/VOICE 类别包 > 散文件（类别子目录无扩展名，或 .OGG/.WAV）。168 SE 音量淡变、169 SE 声像淡变、170 BGM 声像淡变、171 BGM 音量淡变、180/181 语音声像淡变（原版 bug），参数 chan,target,durMs（省略 dur=1000），淡变不停止。PLAY 参数 chan/loop/vol/pan/loopPoint（SE 的 vol/pan 顺序与 BGM 相反），loopPoint 为 PCM 帧。SE_WAIT 按通道等，点按/skip 停该通道。
- 存档自定格式 v1（原版 System.sav/data%02d.sav 内部格式未逆出，不兼容原版）：VM 稀疏变量/字符串/脚本栈+指令位置/GOSUB/IF 栈/选择肢 + 引擎设置/等待状态/BG/CHARA 名/对话框文本；壳层存 Documents/saves/slotN.sav 多槽位。
