cmake_minimum_required(VERSION 3.15)
project(audio-core C)

# Built by build/ffmpeg-audio.sh, for the same target as this.
set(FFMPEG_SOURCE "" CACHE PATH "FFmpeg source tree")
set(FFMPEG_BUILD "" CACHE PATH "FFmpeg build tree")
set(FDK_AAC "" CACHE PATH "fdk-aac install prefix")

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 17)
set(THREADS_PREFER_PTHREAD_FLAG ON)

add_library(core STATIC
  src/core/analyzer.c
  src/core/context.c
  src/core/encoder.c
  src/core/extractor.c
  src/core/graph.c
  src/core/input.c
  src/core/open.c
  src/core/output.c
  src/core/queue.c
  src/core/reader.c
  src/core/segment.c
  src/core/writer.c
  src/features.c
  src/layout.c)
target_include_directories(core PUBLIC ${FFMPEG_BUILD} ${FFMPEG_SOURCE} ${FDK_AAC}/include)
target_compile_options(core PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
target_link_libraries(core PUBLIC
  ${FFMPEG_BUILD}/libavfilter/libavfilter.a
  ${FFMPEG_BUILD}/libavformat/libavformat.a
  ${FFMPEG_BUILD}/libavcodec/libavcodec.a
  ${FFMPEG_BUILD}/libswresample/libswresample.a
  ${FFMPEG_BUILD}/libavutil/libavutil.a
  ${FDK_AAC}/lib/libfdk-aac.a
  m)

if(EMSCRIPTEN)
  add_compile_options(-msimd128 -pthread)
  target_compile_options(core PRIVATE -msimd128 -pthread)
  add_executable(audio-core src/wasm.c)
  target_link_libraries(audio-core core)
  target_link_options(audio-core PRIVATE
    -O3 -pthread
    --js-library ${CMAKE_SOURCE_DIR}/src/library.js
    -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=worker,node
    -sFILESYSTEM=0
    # Memory grows as needed. Browsers may reserve the maximum at once.
    -sINITIAL_MEMORY=64MB -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=512MB
    -sSTACK_SIZE=1MB
    # The threads of one job: the encoders, reader, writer, analyzer, extractor.
    "-sPTHREAD_POOL_SIZE=Module['encoders']+4" -sPTHREAD_POOL_SIZE_STRICT=0
    # noExitRuntime is not used, but unless it is listed the runtime exits after
    # the first call from a thread.
    -sINCOMING_MODULE_JS_API=locateFile,mainScriptUrlOrBlob,wasmMemory,noExitRuntime
    -sEXPORTED_RUNTIME_METHODS=wasmMemory,UTF8ToString,stringToNewUTF8
    -sEXPORTED_FUNCTIONS=_wasm_open,_wasm_start,_wasm_free,_ac_input_ready,_ac_output_taken,_ac_progress,_ac_info,_ac_result,_ac_points,_ac_cancel,_ac_close,_malloc,_free)
  set_target_properties(audio-core PROPERTIES SUFFIX .js LINK_DEPENDS ${CMAKE_SOURCE_DIR}/src/library.js)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(core PUBLIC Threads::Threads)
  add_executable(host test/host.c)
  target_link_libraries(host core)
  add_executable(layout test/layout.c)
  target_link_libraries(layout core)
endif()
