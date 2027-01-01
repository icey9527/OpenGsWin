cmake_minimum_required(VERSION 3.10)

# OpenGsWin PS2 版：ps2dev SDK + SDL2（官方 PS2 后端），复用
# Linux/PortMaster 壳（platform/linux/main.c，__PS2__ 分支）。
# 构建（ps2dev/ps2dev 容器内，SDL2 已装进 $PS2DEV/ports）：
#   cmake -B build/ps2 -S platform/ps2 \
#     -DCMAKE_TOOLCHAIN_FILE=$PS2DEV/share/ps2dev.cmake
#   cmake --build build/ps2   # 产出 OpenGsWin.elf
# 32MB 内存：pak 走核心文件后端按条目读，不整包进内存；
# 正文图集 font.atlas 与 ELF 同放 mass:/OpenGsWin/（CI 生成
# CP936 子集随 zip 发，见 README.md）。
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{PS2DEV})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{PS2DEV}/share/ps2dev.cmake"
        CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "请设置 PS2DEV 环境变量（ps2dev 安装路径）")
  endif()
endif()

project(OpenGsWin C)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(CORE_SRCS
  core/common/version.c
  core/common/pak/lzss.c
  core/gswin2/pak/pak.c
  core/common/pak/inflate.c
  core/gswin2/scw/scw.c
  core/common/render/render.c
  core/gswin2/vm/vm.c
  core/common/text/text.c
  core/common/audio/audio.c
  core/gswin2/engine/engine.c
  core/common/backend/backend.c
  core/common/launcher/launcher.c
  core/gswin2/backend/backend.c
  core/gswin5/backend/backend.c
  core/gswin5/pak/pak5.c
  core/gswin5/scw/scw5.c
  core/gswin5/render/img5.c
  core/gswin5/vm/opcodes.c
  core/gswin5/vm/vm5.c
  core/gswin5/save/save5.c)
list(TRANSFORM CORE_SRCS PREPEND ${ROOT}/)

# SDL2 装在 $PS2DEV/ports（ps2dev 镜像自带或 CI 现装）
list(APPEND CMAKE_PREFIX_PATH "$ENV{PS2DEV}/ports" "$ENV{PS2DEV}")
find_package(SDL2 REQUIRED)

add_executable(${PROJECT_NAME}.elf
  ${ROOT}/platform/linux/main.c
  ${CORE_SRCS})
target_include_directories(${PROJECT_NAME}.elf PRIVATE
  ${ROOT}/core/include)
target_compile_options(${PROJECT_NAME}.elf PRIVATE
  -O2 -std=c99 -Wall -Wextra)
# SDL2::SDL2 静态库的传递依赖（gsKit/pad/audsrv 等）由其
# CMake config 带入；m 兜底。
# SDL2main 提供 PS2 的 main（IOP 复位+文件系统驱动加载后调
# SDL_main）；没有这个目标时退回只链 SDL2
if(TARGET SDL2::SDL2main)
  target_link_libraries(${PROJECT_NAME}.elf PRIVATE SDL2::SDL2main)
endif()
target_link_libraries(${PROJECT_NAME}.elf PRIVATE SDL2::SDL2 m)
