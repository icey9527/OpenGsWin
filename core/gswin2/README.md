# core/gswin2 — GsWin2 具体实现
《ヤミと帽子と本の旅人》：GswSys PACK 2.0、SCW 3.0.0.3、55 opcode、
exe 写死系统 UI、原版存档格式。现有实现暂在 core/src/{pak,scw,vm,engine}，
backend.c 适配通用接口；物理搬移分阶段做，见 docs/architecture.md。
