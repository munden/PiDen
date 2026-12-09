# PiDen: compile the bridge (port/piden/piden_bridge.c, copied in by games/goldeneye/build.sh) as its own object
# library, because GoldenPi's include path shadows libc headers (port/shim/stdlib.h, string.h ...).
set(PIDEN_BRIDGE_SRC "${CMAKE_SOURCE_DIR}/port/piden/piden_bridge.c")
if(EXISTS "${PIDEN_BRIDGE_SRC}")
  add_library(piden_bridge OBJECT "${PIDEN_BRIDGE_SRC}" "${CMAKE_SOURCE_DIR}/port/piden/pidenglue.c")
  set_target_properties(piden_bridge PROPERTIES
    INCLUDE_DIRECTORIES "${SDL2_INCLUDE_DIR};${CMAKE_BINARY_DIR}/port/include;${CMAKE_SOURCE_DIR}/port/piden"
    C_STANDARD 99 C_EXTENSIONS OFF)
  target_sources(ge007 PRIVATE $<TARGET_OBJECTS:piden_bridge>)
  target_include_directories(ge007 PRIVATE "${CMAKE_SOURCE_DIR}/port/piden")
  target_compile_definitions(ge007 PRIVATE PIDEN_BRIDGE=1)
endif()
