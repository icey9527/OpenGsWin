cmake_minimum_required(VERSION 3.10)

# OpenGsWin PSV（PS Vita）版：VitaSDK + SDL2，复用 Linux/PortMaster 壳
# （platform/linux/main.c，__vita__ 分支）。构建：
#   vdpm install sdl2 sdl2_ttf freetype libpng bzip2 zlib
#   cmake -B build/psv -S platform/psv \
#     -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
#   cmake --build build/psv   # 产出 OpenGsWin.vpk
# font.ttc（全量思源黑体 Noto Sans CJK，OFL）+ OFL.txt 由 CI
# 放进 build/psv/ 打进 vpk，SDL2_ttf 原生分辨率叠字；
# font.atlas（CP936 子集）为 TTF 打开失败时的回退。本地构建
# 缺字体也能出包（正文需游戏目录自备 font.atlas）。
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake"
        CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "请设置 VITASDK 环境变量（VitaSDK 安装路径）")
  endif()
endif()

project(OpenGsWin C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "OpenGsWin")
set(VITA_TITLEID "OGSW00001")
set(VITA_VERSION "01.00")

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

add_executable(${PROJECT_NAME}
  ${ROOT}/platform/linux/main.c
  ${CORE_SRCS})
target_include_directories(${PROJECT_NAME} PRIVATE
  ${ROOT}/core/include
  $ENV{VITASDK}/arm-vita-eabi/include/SDL2)
target_compile_options(${PROJECT_NAME} PRIVATE -O2 -std=c99 -Wall -Wextra)
target_link_libraries(${PROJECT_NAME}
  SDL2_ttf
  freetype
  png
  bz2
  z
  SDL2
  SceDisplay_stub
  SceGxm_stub
  SceCtrl_stub
  SceAudio_stub
  SceAudioIn_stub
  SceMotion_stub
  SceHid_stub
  SceTouch_stub
  SceSysmodule_stub
  ScePower_stub
  SceCommonDialog_stub
  SceAppMgr_stub
  m)

vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME})

set(VPK_FILES
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/livearea/contents/template.xml
       sce_sys/livearea/contents/template.xml
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png
       sce_sys/livearea/contents/startup.png)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/font.ttc)
  list(APPEND VPK_FILES FILE ${CMAKE_CURRENT_BINARY_DIR}/font.ttc font.ttc)
  if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/OFL.txt)
    list(APPEND VPK_FILES FILE ${CMAKE_CURRENT_BINARY_DIR}/OFL.txt OFL.txt)
  endif()
else()
  message(WARNING "缺 font.ttc：vpk 无内置全量黑体，"
                  "正文回退 font.atlas 子集图集")
endif()
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/font.atlas)
  list(APPEND VPK_FILES FILE ${CMAKE_CURRENT_BINARY_DIR}/font.atlas font.atlas)
else()
  message(WARNING "缺 font.atlas：vpk 无内置正文字集，"
                  "需游戏目录自备 font.atlas（见 platform/psv/README.md）")
endif()

vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} ${PROJECT_NAME}.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  ${VPK_FILES})
