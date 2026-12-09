cmake_minimum_required(VERSION 3.16)
project(imagepp VERSION 0.7.0 LANGUAGES CXX)
include(${CMAKE_SOURCE_DIR}/.expresspp/deps.cmake OPTIONAL)  # packages from `expresspp install` (if you use the CLI)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # clangd / VS Code IntelliSense
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

find_package(expresspp CONFIG REQUIRED)  # Express++ (+ dotenv, morgan, cors, helmet, multer, crypto ...)
find_package(vipspp 0.1.1 CONFIG REQUIRED)   # image transforms on libvips (github.com/Araham7/vipspp)
# metadata database (apt: libsqlite3-dev). pkg-config, not find_package(SQLite3): Drogon ships its own
# FindSQLite3.cmake, and loading both clashes ("SQLite3_lib already exists")
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)

# everything except main.cc goes into a library, so tests can use the same code
file(GLOB_RECURSE IMAGEPP_SOURCES CONFIGURE_DEPENDS src/*.cc)
list(FILTER IMAGEPP_SOURCES EXCLUDE REGEX ".*/src/main\\.cc$")
add_library(imagepp_core STATIC ${IMAGEPP_SOURCES})
target_include_directories(imagepp_core PUBLIC src)
target_compile_definitions(imagepp_core PUBLIC IMAGEPP_VERSION="${PROJECT_VERSION}")
target_compile_options(imagepp_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(imagepp_core PUBLIC expresspp::expresspp vipspp::vipspp PkgConfig::SQLITE3)

add_executable(imagepp src/main.cc)
target_link_libraries(imagepp PRIVATE imagepp_core)

option(IMAGEPP_BUILD_TESTS "Build the imagepp tests" ON)
if(IMAGEPP_BUILD_TESTS)
  enable_testing()
  foreach(t storage image_info metadata auth transform cache lifecycle strip)
    add_executable(${t}_test tests/${t}.test.cc)
    target_link_libraries(${t}_test PRIVATE imagepp_core)
    target_compile_definitions(${t}_test PRIVATE IMAGEPP_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME ${t} COMMAND ${t}_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  endforeach()
endif()
