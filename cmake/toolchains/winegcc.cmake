# Winelib: Linux programs that can also call the Windows API, built with
# winegcc. Used for the Windows plugin bridge (bridge/CMakeLists.txt).
# Debian/Ubuntu install the tools with a -stable suffix.
set(CMAKE_SYSTEM_NAME Linux)
find_program(RGSDAW_WINEGCC NAMES winegcc winegcc-stable REQUIRED)
find_program(RGSDAW_WINEGXX NAMES wineg++ wineg++-stable REQUIRED)
set(CMAKE_C_COMPILER "${RGSDAW_WINEGCC}")
set(CMAKE_CXX_COMPILER "${RGSDAW_WINEGXX}")
# winegcc writes name.exe (a stub) and name.exe.so (the program).
set(CMAKE_EXECUTABLE_SUFFIX ".exe")
