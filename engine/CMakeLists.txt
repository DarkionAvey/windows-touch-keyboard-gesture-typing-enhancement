# SPDX-License-Identifier: GPL-3.0-only
# gesture-engine.exe: runs the models. Only the parts of ExecuTorch that FUTO's three models use are built, so
# neither Python nor Visual Studio is needed. Called by build.ps1, which downloads the sources named here.
# generated/ holds what ExecuTorch's flatc makes of schema/*.fbs and backends/xnnpack/serialization/runtime_schema.fbs.
cmake_minimum_required(VERSION 3.29)
project(gesture_engine C CXX ASM)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
foreach(name EXECUTORCH XNNPACK CPUINFO PTHREADPOOL FXDIV FP16 FLATBUFFERS ONNXRUNTIME)
  if(NOT IS_DIRECTORY "${${name}_DIR}")
    message(FATAL_ERROR "${name}_DIR isn't set")
  endif()
endforeach()

# --- XNNPACK, with the options ExecuTorch uses on Windows
set(CPUINFO_SOURCE_DIR ${CPUINFO_DIR} CACHE STRING "" FORCE)
set(PTHREADPOOL_SOURCE_DIR ${PTHREADPOOL_DIR} CACHE STRING "" FORCE)
set(FXDIV_SOURCE_DIR ${FXDIV_DIR} CACHE STRING "" FORCE)
set(FP16_SOURCE_DIR ${FP16_DIR} CACHE STRING "" FORCE)
set(XNNPACK_LIBRARY_TYPE static CACHE STRING "" FORCE)
foreach(option XNNPACK_BUILD_BENCHMARKS XNNPACK_BUILD_TESTS XNNPACK_BUILD_ALL_MICROKERNELS XNNPACK_ENABLE_KLEIDIAI XNNPACK_ENABLE_AVXVNNI
               XNNPACK_ENABLE_AVX512VNNIGFNI XNNPACK_ENABLE_AVX256SKX XNNPACK_ENABLE_AVX256VNNI XNNPACK_ENABLE_AVX256VNNIGFNI XNNPACK_ENABLE_AVX512BF16
               CPUINFO_BUILD_TOOLS CPUINFO_BUILD_UNIT_TESTS CPUINFO_BUILD_MOCK_TESTS CPUINFO_BUILD_BENCHMARKS CPUINFO_BUILD_PKG_CONFIG
               PTHREADPOOL_BUILD_TESTS PTHREADPOOL_BUILD_BENCHMARKS FXDIV_BUILD_TESTS FXDIV_BUILD_BENCHMARKS FP16_BUILD_TESTS FP16_BUILD_BENCHMARKS)
  set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
# XNNPACK runs two Python scripts: one renews lists that are already in its source, the other makes a fingerprint
# for its cache files, which aren't used here.
file(READ ${XNNPACK_DIR}/CMakeLists.txt text)
string(REPLACE "\"\${Python_EXECUTABLE}\"" "\"\${CMAKE_COMMAND}\" -E true" text "${text}")
string(REPLACE "\${PROJECT_BINARY_DIR}/cmake/gen/microkernels.cmake" "\${PROJECT_SOURCE_DIR}/cmake/gen/microkernels.cmake" text "${text}")
file(WRITE ${XNNPACK_DIR}/CMakeLists.txt "${text}")
set(Python_EXECUTABLE none)
configure_file(xnnpack-identifier.c ${CMAKE_BINARY_DIR}/xnnpack/build_identifier.c COPYONLY)
add_subdirectory(${XNNPACK_DIR} xnnpack EXCLUDE_FROM_ALL)
set_source_files_properties(${CPUINFO_DIR}/src/x86/windows/init.c TARGET_DIRECTORY cpuinfo PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/cpuinfo-fix.h")

# --- ExecuTorch
set(ET ${EXECUTORCH_DIR})
set(operations log_softmax arange atan2 bitwise_not clamp cumsum embedding expand_copy full_like gt lt native_layer_norm scalar_tensor select_copy
               split_with_sizes_copy squeeze_copy sum unsqueeze_copy where _to_dim_order_copy)
list(TRANSFORM operations REPLACE "(.+)" "${ET}/kernels/portable/cpu/op_\\1.cpp")
file(GLOB sources ${ET}/runtime/backend/*.cpp ${ET}/runtime/core/*.cpp ${ET}/runtime/core/exec_aten/util/*portable.cpp ${ET}/runtime/core/portable_type/*.cpp
     ${ET}/runtime/kernel/*.cpp ${ET}/runtime/platform/*.cpp ${ET}/kernels/portable/cpu/util/*.cpp ${ET}/backends/xnnpack/runtime/*.cpp ${ET}/backends/xnnpack/runtime/profiling/*.cpp
     ${ET}/extension/threadpool/*.cpp)
list(REMOVE_ITEM sources ${ET}/backends/xnnpack/runtime/XNNPACKBackend.cpp)
foreach(name method method_meta program program_validation pte_data_map tensor_parser_exec_aten tensor_parser_portable)
  list(APPEND sources ${ET}/runtime/executor/${name}.cpp)
endforeach()
add_library(executorch STATIC ${sources} ${operations} ${ET}/schema/extended_header.cpp ${ET}/runtime/platform/default/posix.cpp)
target_include_directories(executorch PUBLIC generated ${ET}/.. ${ET}/runtime/core/portable_type/c10 ${FLATBUFFERS_DIR}/include ${XNNPACK_DIR}/include)
target_compile_definitions(executorch PUBLIC C10_USING_CUSTOM_GENERATED_MACROS ET_USE_THREADPOOL ET_ENABLE_PROGRAM_VERIFICATION=0 ET_LOG_ENABLED=0 FLATBUFFERS_MAX_ALIGNMENT=1024)
target_compile_options(executorch PRIVATE -w)
target_link_libraries(executorch PUBLIC XNNPACK pthreadpool cpuinfo)

# --- the engine
set(DECODER ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/futo-swipe-decoder)
add_library(decoder STATIC ${DECODER}/src/beam_search.cpp ${DECODER}/src/trie.cpp ${DECODER}/src/resampler.cpp ${DECODER}/src/unicode_case.cpp)
target_include_directories(decoder PUBLIC ${DECODER}/include)
target_compile_options(decoder PRIVATE -w -include cstring)
# XNNPACKBackend.cpp registers itself, which the linker would drop from a library.
add_executable(gesture-engine main.cpp operations.cpp ${ET}/backends/xnnpack/runtime/XNNPACKBackend.cpp)
set_source_files_properties(${ET}/backends/xnnpack/runtime/XNNPACKBackend.cpp PROPERTIES COMPILE_OPTIONS -w)
target_include_directories(gesture-engine SYSTEM PRIVATE ${ONNXRUNTIME_DIR} $<TARGET_PROPERTY:executorch,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_options(gesture-engine PRIVATE -Wall -Wextra -Wno-deprecated-declarations)
target_compile_definitions(gesture-engine PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(gesture-engine PRIVATE executorch decoder runtimeobject)
target_link_options(gesture-engine PRIVATE -municode -static -s)
