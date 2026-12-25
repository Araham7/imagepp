cmake_minimum_required(VERSION 3.16)
project(imagepp VERSION 0.29.0 LANGUAGES CXX)
include(${CMAKE_SOURCE_DIR}/.expresspp/deps.cmake OPTIONAL)  # packages from `expresspp install` (if you use the CLI)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # clangd / VS Code IntelliSense
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

find_package(expresspp 0.6.1 CONFIG REQUIRED)  # Express++ 0.6.1 (named worker pools, TCP_NODELAY) (+ dotenv, morgan, cors, helmet, multer, crypto ...)
find_package(vipspp 0.7.0 CONFIG REQUIRED)   # image transforms on libvips (github.com/Araham7/vipspp)
find_package(bullmqpp 0.2.1 CONFIG REQUIRED) # video jobs in the background (github.com/Araham7/bullmqpp)
# metadata database (apt: libsqlite3-dev). pkg-config, not find_package(SQLite3): Drogon ships its own
# FindSQLite3.cmake, and loading both clashes ("SQLite3_lib already exists")
find_package(PkgConfig REQUIRED)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)   # upload from URL
pkg_check_modules(LIBPQ REQUIRED IMPORTED_TARGET libpq)
pkg_check_modules(HIREDIS REQUIRED IMPORTED_TARGET hiredis)  # CLUSTER_BUS=redis (and bullmqpp's queue)    # METADATA_DRIVER=postgres (Stage 8b)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(QPDF REQUIRED IMPORTED_TARGET libqpdf)    # PDF metadata removal on upload (apt: libqpdf-dev)

# everything except main.cc goes into a library, so tests can use the same code
file(GLOB_RECURSE IMAGEPP_SOURCES CONFIGURE_DEPENDS src/*.cc)
list(FILTER IMAGEPP_SOURCES EXCLUDE REGEX ".*/src/main\\.cc$")
add_library(imagepp_core STATIC ${IMAGEPP_SOURCES})
target_include_directories(imagepp_core PUBLIC src)
target_compile_definitions(imagepp_core PUBLIC IMAGEPP_VERSION="${PROJECT_VERSION}")
target_compile_options(imagepp_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(imagepp_core PUBLIC expresspp::expresspp vipspp::vipspp bullmqpp::bullmqpp PkgConfig::SQLITE3 PkgConfig::LIBPQ PkgConfig::HIREDIS PkgConfig::CURL PkgConfig::QPDF)

# g_face: OpenCV face detection when available (apt: libopencv-objdetect-dev libopencv-imgproc-dev
# opencv-data); without it g_face falls back to libvips' attention crop
option(IMAGEPP_WITH_OPENCV "Use OpenCV for g_face" ON)
if(IMAGEPP_WITH_OPENCV)
  find_path(OPENCV_INCLUDE_DIR opencv2/objdetect.hpp PATH_SUFFIXES opencv4)
  find_library(OPENCV_CORE opencv_core)
  find_library(OPENCV_IMGPROC opencv_imgproc)
  find_library(OPENCV_OBJDETECT opencv_objdetect)
  if(OPENCV_INCLUDE_DIR AND OPENCV_CORE AND OPENCV_IMGPROC AND OPENCV_OBJDETECT)
    target_include_directories(imagepp_core SYSTEM PRIVATE ${OPENCV_INCLUDE_DIR})
    target_link_libraries(imagepp_core PUBLIC ${OPENCV_OBJDETECT} ${OPENCV_IMGPROC} ${OPENCV_CORE})
    target_compile_definitions(imagepp_core PUBLIC IMAGEPP_HAVE_OPENCV=1)
    message(STATUS "imagepp: face detection with OpenCV (${OPENCV_INCLUDE_DIR})")
  else()
    message(STATUS "imagepp: OpenCV not found, g_face uses the attention crop")
  endif()
endif()

# AI features (Stage 10d): tagging, background removal and moderation with OpenCV's dnn module (ONNX /
# Caffe models from tools/fetch-models.sh), object removal with OpenCV photo, OCR with Tesseract.
# apt: libopencv-dnn-dev libopencv-photo-dev libtesseract-dev tesseract-ocr-eng (pictures in / out: libvips)
option(IMAGEPP_WITH_AI "Build the AI features (needs OpenCV dnn/photo and Tesseract)" ON)
if(IMAGEPP_WITH_AI)
  find_path(OPENCV_DNN_INCLUDE_DIR opencv2/dnn.hpp PATH_SUFFIXES opencv4)
  find_path(OPENCV_PHOTO_INCLUDE_DIR opencv2/photo.hpp PATH_SUFFIXES opencv4)
  find_library(OPENCV_DNN opencv_dnn)
  find_library(OPENCV_PHOTO opencv_photo)
  find_library(OPENCV_CORE_AI opencv_core)
  find_library(OPENCV_IMGPROC_AI opencv_imgproc)
  pkg_check_modules(TESSERACT IMPORTED_TARGET tesseract)
  if(OPENCV_DNN_INCLUDE_DIR AND OPENCV_PHOTO_INCLUDE_DIR AND OPENCV_DNN AND OPENCV_PHOTO AND OPENCV_CORE_AI
     AND OPENCV_IMGPROC_AI AND TESSERACT_FOUND)
    target_include_directories(imagepp_core SYSTEM PRIVATE ${OPENCV_DNN_INCLUDE_DIR})
    target_link_libraries(imagepp_core PUBLIC ${OPENCV_DNN} ${OPENCV_PHOTO} ${OPENCV_IMGPROC_AI} ${OPENCV_CORE_AI}
                          PkgConfig::TESSERACT)
    target_compile_definitions(imagepp_core PUBLIC IMAGEPP_HAVE_AI=1)
    message(STATUS "imagepp: AI features with OpenCV dnn/photo + Tesseract ${TESSERACT_VERSION}")
  else()
    message(STATUS "imagepp: AI features off (OpenCV dnn/photo or Tesseract not found)")
  endif()
endif()

add_executable(imagepp src/main.cc)
target_link_libraries(imagepp PRIVATE imagepp_core)

option(IMAGEPP_BUILD_TESTS "Build the imagepp tests" ON)
if(IMAGEPP_BUILD_TESTS)
  enable_testing()
  foreach(t storage image_info metadata auth transform cache lifecycle strip render organize watermark media webhooks moderation dashboard ai video fixes)
    add_executable(${t}_test tests/${t}.test.cc)
    target_link_libraries(${t}_test PRIVATE imagepp_core)
    target_compile_definitions(${t}_test PRIVATE IMAGEPP_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME ${t} COMMAND ${t}_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  endforeach()
endif()
