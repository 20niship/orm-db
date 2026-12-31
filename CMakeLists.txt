cmake_minimum_required(VERSION 3.30)
project(orm_db VERSION 0.1.0 LANGUAGES C CXX)

option(ORM_WITH_SQLITE   "SQLite ドライバ" ON)
option(ORM_WITH_POSTGRES "PostgreSQL ドライバ (libpq を find_package)" OFF)
option(ORM_WITH_MYSQL    "MySQL/MariaDB ドライバ" OFF)
option(ORM_FETCH_SQLITE  "SQLite amalgamation を FetchContent する" OFF)
option(ORM_FETCH_MARIADB "MariaDB Connector/C を FetchContent する" OFF)
option(ORM_BUILD_TESTS   "テストをビルド" ${PROJECT_IS_TOP_LEVEL})

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
  message(FATAL_ERROR "C++26 reflection が必要: GCC 16 以降を指定してください (-DCMAKE_CXX_COMPILER=g++-16)")
endif()

include(FetchContent)

add_library(orm INTERFACE)
add_library(orm::orm ALIAS orm)
target_include_directories(orm INTERFACE include)
target_compile_features(orm INTERFACE cxx_std_26)
target_compile_options(orm INTERFACE -freflection)

if(ORM_WITH_SQLITE)
  if(ORM_FETCH_SQLITE)
    FetchContent_Declare(sqlite_amalgamation
      URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
      URL_HASH SHA256=c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782
      DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(sqlite_amalgamation)
    add_library(orm_sqlite3 STATIC ${sqlite_amalgamation_SOURCE_DIR}/sqlite3.c)
    target_include_directories(orm_sqlite3 PUBLIC ${sqlite_amalgamation_SOURCE_DIR})
    find_package(Threads REQUIRED)
    target_link_libraries(orm_sqlite3 PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    target_link_libraries(orm INTERFACE orm_sqlite3)
  else()
    find_package(SQLite3 3.37 REQUIRED)
    target_link_libraries(orm INTERFACE SQLite3::SQLite3)
  endif()
  target_compile_definitions(orm INTERFACE ORM_WITH_SQLITE)
endif()

if(ORM_WITH_POSTGRES)
  # libpq は CMake プロジェクトではないので FetchContent しない。
  find_package(PostgreSQL REQUIRED)
  target_link_libraries(orm INTERFACE PostgreSQL::PostgreSQL)
  target_compile_definitions(orm INTERFACE ORM_WITH_POSTGRES)
endif()

if(ORM_WITH_MYSQL)
  if(ORM_FETCH_MARIADB)
    set(WITH_UNIT_TESTS OFF CACHE BOOL "")
    set(WITH_EXTERNAL_ZLIB ON CACHE BOOL "")
    FetchContent_Declare(mariadb_connector_c
      GIT_REPOSITORY https://github.com/mariadb-corporation/mariadb-connector-c.git
      GIT_TAG v3.4.12
      GIT_SHALLOW ON
      EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(mariadb_connector_c)
    target_link_libraries(orm INTERFACE mariadbclient)
    target_include_directories(orm SYSTEM INTERFACE
      ${mariadb_connector_c_SOURCE_DIR}/include ${mariadb_connector_c_BINARY_DIR}/include)
  else()
    find_package(PkgConfig REQUIRED)
    pkg_search_module(MYSQL REQUIRED IMPORTED_TARGET libmariadb mysqlclient)
    target_link_libraries(orm INTERFACE PkgConfig::MYSQL)
  endif()
  target_compile_definitions(orm INTERFACE ORM_WITH_MYSQL)
endif()

if(ORM_BUILD_TESTS)
  enable_testing()
  FetchContent_Declare(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.5.3.tar.gz
    URL_HASH SHA256=174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL)
  set(DOCTEST_WITH_TESTS OFF CACHE BOOL "")
  FetchContent_MakeAvailable(doctest)

  add_executable(orm_test tests/main.cpp tests/test_core.cpp tests/test_crud.cpp tests/test_migrate.cpp)
  target_link_libraries(orm_test PRIVATE orm::orm doctest::doctest)
  target_compile_options(orm_test PRIVATE -Wall -Wextra)
  add_test(NAME orm_test COMMAND orm_test)

  if(ORM_WITH_SQLITE)
    add_executable(blog_example examples/blog.cpp)
    target_link_libraries(blog_example PRIVATE orm::orm)
  endif()
endif()
