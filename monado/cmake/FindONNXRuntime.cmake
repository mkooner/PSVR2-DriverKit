# Copyright 2021-2022, Collabora, Ltd.
#
# SPDX-License-Identifier: BSL-1.0
#
# Distributed under the Boost Software License, Version 1.0.
# (See accompanying file LICENSE_1_0.txt or copy at
# http://www.boost.org/LICENSE_1_0.txt)
#
# Original Author:
# 2021 Moshi Turner <moshiturner@protonmail.com>
# 2021 Rylie Pavlik <rylie.pavlik@collabora.com>

#.rst:
# FindONNXRuntime
# ---------------
#
# Find the ONNX runtime
#
# Targets
# ^^^^^^^
#
# If successful, the following import target is created.
#
# ``ONNXRuntime::ONNXRuntime``
#  Headers only (and the dynamic loader): the library itself is loaded at run time, see aux_onnx.
#
# Cache variables
# ^^^^^^^^^^^^^^^
#
# The following cache variable may also be set to assist/control the operation of this module:
#
# ``ONNXRuntime_ROOT_DIR``
#  The root to search for ONNX runtime.
#

include(FeatureSummary)
set_package_properties(
    ONNXRuntime PROPERTIES
    URL "https://onnxruntime.ai/"
    DESCRIPTION "Machine learning runtime")

set(ONNXRuntime_ROOT_DIR
    "${ONNXRuntime_ROOT_DIR}"
    CACHE PATH "Root to search for ONNXRuntime")

if(WIN32)
    # Windows: there is no pkg-config module for onnxruntime, and in a cross build pkg-config would leak the
    # host's Linux installation (see build_tools/MANIFEST.md: host leakage guard). The headers (and, if present,
    # the import library the loader's XRT_ONNXRUNTIME_LIBDIR hint uses) come from CMAKE_PREFIX_PATH -- e.g.
    # build_tools/prefix/include/onnxruntime.
    find_library(
        ONNXRuntime_LIBRARY
        NAMES onnxruntime
        PATHS ${ONNXRuntime_ROOT_DIR}
        PATH_SUFFIXES bin lib)
    find_path(
        ONNXRuntime_INCLUDE_DIR onnxruntime_cxx_api.h
        PATHS ${ONNXRuntime_ROOT_DIR}
        PATH_SUFFIXES onnxruntime include include/onnxruntime onnxruntime/core/session
                      include/onnxruntime/core/session)
else()
    find_package(PkgConfig)
    pkg_check_modules(PC_ONNXRuntime QUIET libonnxruntime)

    find_library(
        ONNXRuntime_LIBRARY
        NAMES onnxruntime
        PATHS ${ONNXRuntime_ROOT_DIR}
        PATH_SUFFIXES lib
        HINTS ${PC_ONNXRuntime_LIBRARY_DIRS})
    find_path(
        ONNXRuntime_INCLUDE_DIR onnxruntime_cxx_api.h
        PATHS ${ONNXRuntime_ROOT_DIR}
        PATH_SUFFIXES onnxruntime include include/onnxruntime onnxruntime/core/session
                      include/onnxruntime/core/session
        HINTS ${PC_ONNXRuntime_INCLUDE_DIRS})
endif()

include(FindPackageHandleStandardArgs)
# Only the headers are needed to build: the library is loaded when hand tracking starts (aux_onnx's onnx_wrapper.cpp,
# dlopen), whatever version is installed then. Linked directly, a build stopped loading after every onnxruntime update
# (`VERS_1.29.0' not found once 1.32 was installed) and a library that couldn't load (2026-12-16: Arch's 1.32 needs
# protobuf 37, CachyOS had 36.2) failed the whole build. The library found here only gives the folder to look in first.
find_package_handle_standard_args(ONNXRuntime REQUIRED_VARS ONNXRuntime_INCLUDE_DIR)

if(ONNXRuntime_FOUND)
    set(ONNXRuntime_INCLUDE_DIRS ${ONNXRuntime_INCLUDE_DIR})
    if(NOT TARGET ONNXRuntime::ONNXRuntime)
        add_library(ONNXRuntime::ONNXRuntime INTERFACE IMPORTED)
    endif()
    set_target_properties(
        ONNXRuntime::ONNXRuntime PROPERTIES INTERFACE_INCLUDE_DIRECTORIES
                                            "${ONNXRuntime_INCLUDE_DIRS}")
    target_link_libraries(ONNXRuntime::ONNXRuntime INTERFACE ${CMAKE_DL_LIBS})
    if(ONNXRuntime_LIBRARY)
        get_filename_component(_ort_libdir "${ONNXRuntime_LIBRARY}" DIRECTORY)
        target_compile_definitions(ONNXRuntime::ONNXRuntime
                                   INTERFACE "XRT_ONNXRUNTIME_LIBDIR=\"${_ort_libdir}\"")
    endif()
    mark_as_advanced(ONNXRuntime_INCLUDE_DIRS ONNXRuntime_LIBRARY)
endif()

mark_as_advanced(ONNXRuntime_ROOT_DIR)
