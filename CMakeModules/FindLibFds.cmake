#  FDS_FOUND - System has libfds
#  FDS_INCLUDE_DIRS - The libfds include directories
#  FDS_LIBRARIES - The libraries needed to use libfds
#  FDS_DEFINITIONS - Compiler switches required for using libfds
#
# If libfds is not installed, it is downloaded and built together with the
# project (and installed with it). Set LIBFDS_FETCH=ON to do so even if it is
# installed, or FETCHCONTENT_SOURCE_DIR_LIBFDS=<path> to use a local checkout.

if (NOT LIBFDS_FETCH AND NOT FETCHCONTENT_SOURCE_DIR_LIBFDS)
    # use pkg-config to get the directories and then use these values
    # in the find_path() and find_library() calls
    find_package(PkgConfig)
    pkg_check_modules(PC_FDS QUIET libfds)
    set(FDS_DEFINITIONS ${PC_FDS_CFLAGS_OTHER})

    find_path(
        FDS_INCLUDE_DIR libfds.h
        HINTS ${PC_FDS_INCLUDEDIR} ${PC_FDS_INCLUDE_DIRS}
        PATH_SUFFIXES include
    )

    find_library(
        FDS_LIBRARY NAMES fds libfds
        HINTS ${PC_FDS_LIBDIR} ${PC_FDS_LIBRARY_DIRS}
        PATH_SUFFIXES lib lib64
    )
endif()

if (NOT FDS_LIBRARY OR NOT FDS_INCLUDE_DIR OR LIBFDS_FETCH OR FETCHCONTENT_SOURCE_DIR_LIBFDS)
    if (CMAKE_VERSION VERSION_LESS "3.14")
        message(FATAL_ERROR
            "Building libfds with FetchContent requires CMake 3.14 or newer "
            "(running ${CMAKE_VERSION}). Upgrade CMake or use an installed libfds.")
    endif()

    include(FetchContent)
    FetchContent_Declare(libfds
        GIT_REPOSITORY https://github.com/CESNET/libfds.git
        GIT_TAG        master
    )
    FetchContent_MakeAvailable(libfds)

    set(FDS_LIBRARY fds)
    set(FDS_INCLUDE_DIR "${libfds_SOURCE_DIR}/include" "${libfds_BINARY_DIR}/include")
    get_directory_property(PC_FDS_VERSION DIRECTORY "${libfds_SOURCE_DIR}" DEFINITION LIBFDS_VERSION)
    # The installed library may be in a directory unknown to the dynamic linker
    list(APPEND CMAKE_INSTALL_RPATH "${INSTALL_DIR_LIB}")
endif()

if (PC_FDS_VERSION)
    # Version extracted from pkg-config
    set(FDS_VERSION_STRING ${PC_FDS_VERSION})
elseif(FDS_INCLUDE_DIR AND EXISTS "${FDS_INCLUDE_DIR}/libfds/api.h")
    # Try to extract library version from a header file
    file(STRINGS "${FDS_INCLUDE_DIR}/libfds/api.h" libfds_version_str
         REGEX "^#define[\t ]+FDS_VERSION_STR[\t ]+\".*\"")

    string(REGEX REPLACE "^#define[\t ]+FDS_VERSION_STR[\t ]+\"([^\"]*)\".*" "\\1"
           FDS_VERSION_STRING "${libfds_version_str}")
    unset(libfds_version_str)
endif()

# handle the QUIETLY and REQUIRED arguments and set LIBFDS_FOUND to TRUE
# if all listed variables are TRUE
include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(LibFds
    REQUIRED_VARS FDS_LIBRARY FDS_INCLUDE_DIR
    VERSION_VAR FDS_VERSION_STRING
)

set(FDS_LIBRARIES ${FDS_LIBRARY})
set(FDS_INCLUDE_DIRS ${FDS_INCLUDE_DIR})
mark_as_advanced(FDS_INCLUDE_DIR FDS_LIBRARY)
