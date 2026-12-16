cmake_minimum_required(VERSION 3.16)
project(class09 C)
set(CMAKE_C_STANDARD 99)

find_package(SDL2 REQUIRED)

if(PSP)
  set(MPG123_LIB mpg123)
  set(MPG123_INC "")
else()
  find_path(MPG123_INC mpg123.h HINTS /opt/homebrew/opt/mpg123/include)
  find_library(MPG123_LIB mpg123 HINTS /opt/homebrew/opt/mpg123/lib)
endif()

foreach(exe player spike0a spike0c)
  add_executable(${exe} src/${exe}.c)
  target_include_directories(${exe} PRIVATE ${MPG123_INC} third_party)
  target_link_libraries(${exe} PRIVATE SDL2::SDL2main SDL2::SDL2 ${MPG123_LIB} m)
endforeach()
if(PSP)
  target_link_libraries(player PRIVATE lz4)
else()
  find_path(LZ4_INC lz4frame.h HINTS /opt/homebrew/include)
  find_library(LZ4_LIB lz4 HINTS /opt/homebrew/lib)
  target_include_directories(player PRIVATE ${LZ4_INC})
  target_link_libraries(player PRIVATE ${LZ4_LIB})
endif()
if(PSP)
  target_link_libraries(spike0c PRIVATE pspdmac pspge)
  # hardware H.264 cutscenes (sceMpeg on the Media Engine)
  target_sources(player PRIVATE src/psp_avc.c)
  target_link_libraries(player PRIVATE pspmpeg pspmpegbase pspav_stub psputility)
  add_executable(spike0d src/spike0d.c src/psp_avc.c)
  target_link_libraries(spike0d PRIVATE SDL2::SDL2main SDL2::SDL2 pspmpeg pspmpegbase pspav_stub psputility m)
endif()

# PSP: one EBOOT.PBP per build directory; pick which executable it wraps (default: the game player).
set(PBP_TARGET player CACHE STRING "Which executable becomes EBOOT.PBP on PSP builds")
if(PSP)
  # XMB icon/background (made from the user's own art; kept out of the repo under build/psp_media)
  set(PBP_ICON NULL)
  set(PBP_PIC1 NULL)
  set(PBP_TITLE "Class of 09 ${PBP_TARGET}")
  if(PBP_TARGET STREQUAL "player")
    set(PBP_TITLE "Class of ’09")
    if(EXISTS ${CMAKE_SOURCE_DIR}/../build/psp_media/ICON0.PNG)
      set(PBP_ICON ${CMAKE_SOURCE_DIR}/../build/psp_media/ICON0.PNG)
      set(PBP_PIC1 ${CMAKE_SOURCE_DIR}/../build/psp_media/PIC1.PNG)
    endif()
  endif()
  create_pbp_file(
    TARGET ${PBP_TARGET}
    ICON_PATH ${PBP_ICON}
    BACKGROUND_PATH ${PBP_PIC1}
    PREVIEW_PATH NULL
    TITLE "${PBP_TITLE}"
  )
endif()
