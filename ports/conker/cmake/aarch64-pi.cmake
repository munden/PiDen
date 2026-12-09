# Cross toolchain for the Raspberry Pi Zero 2 W (Cortex-A53, Debian/Raspberry Pi OS Trixie arm64) from an x86_64
# Debian/Ubuntu host, with clang + lld and the host's arm64 multiarch libraries:
#   sudo dpkg --add-architecture arm64   (plus arm64 ports sources, see GoldenPi/PI-BUILD.md "Host packages")
#   sudo apt-get install clang lld gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libc6-dev-arm64-cross libsdl2-dev:arm64
# Everything is built -O2 -mcpu=cortex-a53, with -ffp-contract=off (the recompiled maths relies on two roundings).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(PI_TRIPLE aarch64-linux-gnu)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET ${PI_TRIPLE})
set(CMAKE_CXX_COMPILER_TARGET ${PI_TRIPLE})
set(PI_FLAGS "--gcc-toolchain=/usr -isystem /usr/aarch64-linux-gnu/include -isystem /usr/include/aarch64-linux-gnu -mcpu=cortex-a53 -ffp-contract=off")
set(CMAKE_C_FLAGS_INIT "${PI_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${PI_FLAGS}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld --gcc-toolchain=/usr -L/usr/lib/aarch64-linux-gnu -L/usr/aarch64-linux-gnu/lib")
set(ENV{PKG_CONFIG_LIBDIR} "/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu /usr/lib/aarch64-linux-gnu /usr)
