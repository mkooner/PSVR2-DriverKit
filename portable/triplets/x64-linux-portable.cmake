# The libraries inside our programs, except libusb: that one is under the LGPL, so it stays a file of its own that can be replaced.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
if(PORT STREQUAL "libusb")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
