# Shared by the official libslicer producer and the standalone comparison tool.
if(CMAKE_VERSION VERSION_LESS "3.27")
    message(FATAL_ERROR "Orca native regression targets require CMake 3.27 or newer")
endif()
cmake_policy(SET CMP0099 NEW)

if(NOT DEFINED ORCA_CANDIDATE_ADAPTER_DIR)
    set(ORCA_CANDIDATE_ADAPTER_DIR "${CMAKE_CURRENT_LIST_DIR}")
endif()
if(NOT DEFINED ORCA_CANDIDATE_COMMIT)
    find_package(Git REQUIRED)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${LIBSLICER_SOURCE_DIR}" rev-parse HEAD
        OUTPUT_VARIABLE ORCA_CANDIDATE_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
endif()

add_executable(OrcaCandidateGCodeProbe
    "${ORCA_CANDIDATE_ADAPTER_DIR}/OrcaCandidateGCodeProbe.cpp")
target_compile_features(OrcaCandidateGCodeProbe PRIVATE cxx_std_17)
target_link_libraries(OrcaCandidateGCodeProbe PRIVATE libslicer::core)
target_compile_definitions(OrcaCandidateGCodeProbe PRIVATE
    ORCA_CANDIDATE_COMMIT="${ORCA_CANDIDATE_COMMIT}")
set_property(TARGET OrcaCandidateGCodeProbe PROPERTY ORCA_CANDIDATE_COMMIT "${ORCA_CANDIDATE_COMMIT}")

add_executable(OrcaSupportOverlapCheck
    "${ORCA_CANDIDATE_ADAPTER_DIR}/OrcaSupportOverlapCheck.cpp")
target_compile_features(OrcaSupportOverlapCheck PRIVATE cxx_std_17)
# The scalar support check requires the core headers and their usage requirements.
target_link_libraries(OrcaSupportOverlapCheck PRIVATE "$<COMPILE_ONLY:libslicer::core>")
if(MSVC)
    target_compile_definitions(OrcaCandidateGCodeProbe PRIVATE _USE_MATH_DEFINES)
    target_compile_definitions(OrcaSupportOverlapCheck PRIVATE
        _USE_MATH_DEFINES BOOST_ALL_NO_LIB __TBB_NO_IMPLICIT_LINKAGE=1
        __TBBMALLOC_NO_IMPLICIT_LINKAGE=1)
endif()

add_test(NAME OrcaSupportOverlapCheck COMMAND OrcaSupportOverlapCheck)
add_test(NAME OrcaMicroFillCoverageCheck
    COMMAND OrcaCandidateGCodeProbe --check-micro-fill-coverage)
if(WIN32 AND GEOPLATFORM_LIBSLICER_INSTALL_DIR)
    set_tests_properties(OrcaMicroFillCoverageCheck PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${GEOPLATFORM_LIBSLICER_INSTALL_DIR}/${CMAKE_INSTALL_BINDIR}")
endif()

if(LIBSLICER_NATIVE_REGRESSION_CMAKE)
    set_target_properties(OrcaCandidateGCodeProbe OrcaSupportOverlapCheck
        PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/orca-native-targets.txt"
        CONTENT "$<TARGET_FILE:OrcaCandidateGCodeProbe>\n$<TARGET_FILE:libslic3r>\n$<TARGET_FILE:libslicer_api>\n")
endif()
