include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/FetchCacheHelper.cmake")

# App geometry consumes Qhull directly. Reuse Orca's pinned dependency recipe
# and canonical cache rather than adding a second Qhull build or libslicer API.
function(geoplatform_fetch_qhull)
    set(QHULL_VERSION "8.0.2")
    if(CMAKE_BUILD_TYPE)
        set(QHULL_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
    else()
        set(QHULL_BUILD_TYPE "Release")
    endif()
    geoplatform_resolve_fetch_cache(QHULL qhull "${QHULL_VERSION}" "${QHULL_BUILD_TYPE}")
    set(FETCH_DEPS_FORWARD_ARGS ${FETCH_CACHE_FORWARD_ARGS})
    include("${GEOPLATFORM_THIRDPARTY_SOURCE_DIR}/OrcaSlicer/deps/Qhull/Qhull.cmake")
    find_package(Qhull ${QHULL_VERSION} CONFIG REQUIRED
        PATHS "${QHULL_INSTALL_DIR}/lib/cmake/Qhull" NO_DEFAULT_PATH)
    # Orca names its static Debug targets with a suffix. Qhull 8.0.2
    # exports the genuine Debug archives under the ordinary target names.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        foreach(pair IN ITEMS "qhullcpp;qhullcpp_d" "qhullstatic_r;qhullstatic_rd")
            list(GET pair 0 target)
            list(GET pair 1 debug_target)
            if(NOT TARGET Qhull::${debug_target})
                get_target_property(archive Qhull::${target} IMPORTED_LOCATION_DEBUG)
                if(NOT EXISTS "${archive}")
                    message(FATAL_ERROR "Qhull Debug archive missing for Qhull::${target}: ${archive}")
                endif()
                add_library(Qhull::${debug_target} ALIAS Qhull::${target})
            endif()
        endforeach()
    endif()
endfunction()

geoplatform_fetch_qhull()
