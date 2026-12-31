# 架构：通用核心 + 版本文件夹（模块分类）

壳层只认 `core/include/ogs_backend.h`，按包头 magic 选版本。
2027-01-01 物理搬移完成，`core/src/` 已删，git mv 保历史。

```
core/
  include/   公共头（ogs_backend.h 通用接口，ogs2_* 历史命名多为通用）
  common/    pak/(LZSS/inflate) render/ audio/ text/ backend/ launcher/
  gswin2/    pak/(PACK2.0) scw/ vm/(55 opcode) engine/(系统UI+特效+原版存档) backend/
  gswin5/    pak/(DataPack5) scw/ vm/(99 opcode) render/(IMG5) save/ backend/
```
每模块 README 一行职责。错误状态带模块前缀：[engine] [pak] [scw]
[vm] [save] [ui-choice]，定位出错模块。engine.c 内 ui/effect/save
尚未拆文件（8472 行），拆分另行立项不与搬移混做。
构建源列表 4 份同步：Makefile、platform/ios/build_ipa.sh、
platform/windows/build.sh、.github/workflows/linux.yml。
stb_vorbis.c 与 audio.c 同目录包含，勿入源列表。
