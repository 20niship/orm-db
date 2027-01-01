cmake_minimum_required(VERSION 3.30)
project(orm_db VERSION 0.1.0 LANGUAGES C CXX)

option(ORM_WITH_SQLITE   "SQLite ドライバ" ON)
option(ORM_WITH_POSTGRES "PostgreSQL ドライバ (libpq を find_package)" OFF)
option(ORM_WITH_MYSQL    "MySQL/MariaDB ドライバ" OFF)
option(ORM_FETCH_SQLITE  "SQLite amalgamation を FetchContent する" OFF)
option(ORM_FETCH_MARIADB "MariaDB Connector/C を FetchContent する" OFF)
option(ORM_BUILD_TESTS   "テストをビルド" ${PROJECT_IS_TOP_LEVEL})
option(ORM_INSTALL       "install / export の規則を作る" ${PROJECT_IS_TOP_LEVEL})

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
  message(FATAL_ERROR "C++26 reflection が必要: GCC 16 以降を指定してください (-DCMAKE_CXX_COMPILER=g++-16)")
endif()

include(FetchContent)
include(GNUInstallDirs)

# orm::orm は本体と有効にした全 driver。必要な driver だけなら orm::sqlite などを link する (本体も付いてくる)。
function(orm_library name)
  add_library(orm_${name} STATIC ${ARGN})
  add_library(orm::${name} ALIAS orm_${name})
  set_target_properties(orm_${name} PROPERTIES EXPORT_NAME ${name})
  target_compile_options(orm_${name} PRIVATE -Wall -Wextra)
endfunction()

add_library(orm INTERFACE)
add_library(orm::orm ALIAS orm)

orm_library(core
  src/orm/async.cpp
  src/orm/codec.cpp
  src/orm/core.cpp
  src/orm/db.cpp
  src/orm/pool.cpp
  src/orm/types.cpp
  src/drv/mysql/ddl.cpp
  src/drv/postgres/ddl.cpp
  src/drv/sqlite/ddl.cpp
  src/drv/mysql/introspect.cpp
  src/drv/postgres/introspect.cpp
  src/drv/sqlite/introspect.cpp
  src/orm/introspect/catalog.cpp
  src/orm/introspect/codegen.cpp
  src/orm/migrate/cli.cpp
  src/orm/migrate/ddl.cpp
  src/orm/migrate/diff.cpp
  src/orm/migrate/runner.cpp
  src/orm/migrate/snapshot.cpp)
target_include_directories(orm_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/orm-db>)
target_compile_features(orm_core PUBLIC cxx_std_26)
target_compile_options(orm_core PUBLIC -freflection)
if(MINGW)
  # template が多く、PE/COFF の section 数の上限を超える。
  target_compile_options(orm_core PUBLIC -Wa,-mbig-obj)
endif()
target_link_libraries(orm INTERFACE orm_core)

function(orm_driver name)
  orm_library(${name} ${ARGN})
  string(TOUPPER ${name} upper)
  target_compile_definitions(orm_${name} PUBLIC ORM_WITH_${upper})
  target_link_libraries(orm_${name} PUBLIC orm_core)
  target_link_libraries(orm INTERFACE orm_${name})
endfunction()

if(ORM_WITH_SQLITE)
  orm_driver(sqlite src/drv/sqlite/driver.cpp)
  if(ORM_FETCH_SQLITE)
    FetchContent_Declare(sqlite_amalgamation
      URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
      URL_HASH SHA256=c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782
      DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(sqlite_amalgamation)
    add_library(orm_sqlite3 STATIC ${sqlite_amalgamation_SOURCE_DIR}/sqlite3.c)
    target_include_directories(orm_sqlite3 PUBLIC $<BUILD_INTERFACE:${sqlite_amalgamation_SOURCE_DIR}>)
    find_package(Threads REQUIRED)
    target_link_libraries(orm_sqlite3 PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    target_link_libraries(orm_sqlite PUBLIC orm_sqlite3)
  else()
    find_package(SQLite3 3.38 REQUIRED)
    # SQLite3::SQLite3 は CMake 4.3 から。それより前は SQLite::SQLite3。
    if(TARGET SQLite3::SQLite3)
      target_link_libraries(orm_sqlite PUBLIC SQLite3::SQLite3)
    else()
      target_link_libraries(orm_sqlite PUBLIC SQLite::SQLite3)
    endif()
  endif()
endif()

if(ORM_WITH_POSTGRES)
  # libpq は CMake プロジェクトではないので FetchContent しない。
  find_package(PostgreSQL REQUIRED)
  orm_driver(postgres src/drv/postgres/driver.cpp src/drv/postgres/placeholders.cpp)
  target_link_libraries(orm_postgres PUBLIC PostgreSQL::PostgreSQL)
endif()

if(ORM_WITH_MYSQL)
  orm_driver(mysql src/drv/mysql/driver.cpp)
  if(ORM_FETCH_MARIADB)
    set(WITH_UNIT_TESTS OFF CACHE BOOL "")
    set(WITH_EXTERNAL_ZLIB ON CACHE BOOL "")
    FetchContent_Declare(mariadb_connector_c
      GIT_REPOSITORY https://github.com/mariadb-corporation/mariadb-connector-c.git
      GIT_TAG v3.4.12
      GIT_SHALLOW ON
      EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(mariadb_connector_c)
    target_link_libraries(orm_mysql PUBLIC mariadbclient)
    target_include_directories(orm_mysql SYSTEM PUBLIC
      ${mariadb_connector_c_SOURCE_DIR}/include ${mariadb_connector_c_BINARY_DIR}/include)
  else()
    find_package(PkgConfig REQUIRED)
    pkg_search_module(MYSQL REQUIRED IMPORTED_TARGET libmariadb mysqlclient)
    target_link_libraries(orm_mysql PUBLIC PkgConfig::MYSQL)
  endif()
endif()

# ---- install / export ----
if(ORM_INSTALL AND ORM_WITH_MYSQL AND ORM_FETCH_MARIADB)
  # FetchContent した Connector/C は export できない。
  message(STATUS "orm: install rules are disabled with ORM_FETCH_MARIADB")
elseif(ORM_INSTALL)
  include(CMakePackageConfigHelpers)
  set(config_dir ${CMAKE_INSTALL_LIBDIR}/cmake/orm)
  set(include_dir ${CMAKE_INSTALL_INCLUDEDIR}/orm-db)
  set(targets orm orm_core)
  install(DIRECTORY src/orm src/drv DESTINATION ${include_dir} FILES_MATCHING PATTERN "*.hpp"
    PATTERN "driver.hpp" EXCLUDE PATTERN "placeholders.hpp" EXCLUDE)
  foreach(driver sqlite postgres mysql)
    if(TARGET orm_${driver})
      list(APPEND targets orm_${driver})
      install(FILES src/drv/${driver}/driver.hpp DESTINATION ${include_dir}/drv/${driver})
    endif()
  endforeach()
  if(TARGET orm_postgres)
    install(FILES src/drv/postgres/placeholders.hpp DESTINATION ${include_dir}/drv/postgres)
  endif()
  if(TARGET orm_sqlite3)
    list(APPEND targets orm_sqlite3)
    set_target_properties(orm_sqlite3 PROPERTIES EXPORT_NAME sqlite3)
    target_include_directories(orm_sqlite3 PUBLIC $<INSTALL_INTERFACE:${include_dir}>)
    install(FILES ${sqlite_amalgamation_SOURCE_DIR}/sqlite3.h DESTINATION ${include_dir})
  endif()
  install(TARGETS ${targets} EXPORT ormTargets)
  install(EXPORT ormTargets NAMESPACE orm:: DESTINATION ${config_dir})
  configure_package_config_file(cmake/ormConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/ormConfig.cmake INSTALL_DESTINATION ${config_dir})
  # 0.x の間は、minor が違えば互換性がないとみなす。
  write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/ormConfigVersion.cmake COMPATIBILITY SameMinorVersion)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/ormConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/ormConfigVersion.cmake DESTINATION ${config_dir})
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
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

  add_executable(orm_test tests/main.cpp tests/test_core.cpp tests/test_crud.cpp tests/test_migrate.cpp tests/test_types.cpp tests/test_query.cpp tests/test_tls.cpp
    tests/test_review.cpp tests/test_strategy.cpp tests/test_relation.cpp tests/test_rollback.cpp
    tests/test_primary_key.cpp tests/test_circular.cpp tests/test_insert.cpp
    tests/test_migration_safety.cpp tests/test_introspect.cpp tests/test_async.cpp
    tests/test_sql_count.cpp tests/fuzz/test_fuzz.cpp)
  target_link_libraries(orm_test PRIVATE orm::orm doctest::doctest)
  target_compile_options(orm_test PRIVATE -Wall -Wextra)
  # pull の出力をテストの中でコンパイルするために使う。
  target_compile_definitions(orm_test PRIVATE
    "ORM_TEST_CXX=\"${CMAKE_CXX_COMPILER}\""
    "ORM_TEST_CXX_FLAGS=\"${CMAKE_CXX_FLAGS}\""
    "ORM_TEST_INCLUDE=\"${CMAKE_CURRENT_SOURCE_DIR}/src\""
    "ORM_TEST_CORE_LIB=\"$<TARGET_FILE:orm_core>\"")
  target_compile_definitions(orm_test PRIVATE "ORM_TEST_FIXTURES=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures\"")
  if(NOT ORM_WITH_POSTGRES)
    # ? 変換は libpq に依存しないので、driver が無効でもテストする。
    target_sources(orm_test PRIVATE src/drv/postgres/placeholders.cpp)
  endif()
  add_test(NAME orm_test COMMAND orm_test)

  # コンパイルに失敗することを確認する。想定した診断が出なければテストは失敗する。
  function(orm_compile_fail name expected)
    add_library(compile_fail_${name} OBJECT EXCLUDE_FROM_ALL tests/compile_fail/${name}.cpp)
    target_link_libraries(compile_fail_${name} PRIVATE orm::core)
    add_test(NAME compile_fail_${name} COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target compile_fail_${name})
    set_tests_properties(compile_fail_${name} PROPERTIES
      PASS_REGULAR_EXPRESSION "${expected}"
      ENVIRONMENT LC_ALL=C
      RESOURCE_LOCK build_dir)
  endfunction()
  orm_compile_fail(unknown_index_column "names an unknown column")
  orm_compile_fail(other_table_column "where\\(\\) uses a table that is not joined")
  orm_compile_fail(unjoined_order "order_by\\(\\) uses a table that is not joined")
  orm_compile_fail(unjoined_select "select\\(\\) uses a table that is not joined")
  orm_compile_fail(unjoined_group_by "group_by\\(\\) uses a table that is not joined")
  orm_compile_fail(string_order_by "no matching function for call to 'orm::Query<User>::order_by\\(")
  orm_compile_fail(string_group_by "no matching function for call to 'orm::Query<User>::group_by\\(")
  orm_compile_fail(select_missing_member "must assign each member of Row exactly once")
  orm_compile_fail(select_not_optional "member type does not match the expression")
  orm_compile_fail(unrelated_join "join needs exactly one of the two tables")
  orm_compile_fail(connect_wrong_order "cannot convert 'Post' to 'orm::detail::Referenced")
  orm_compile_fail(connect_without_composite_key "composite primary key of the join table")
  orm_compile_fail(narrow_foreign_key "foreign key and the referenced member must have the same type")
  orm_compile_fail(wide_foreign_key "foreign key and the referenced member must have the same type")
  orm_compile_fail(unknown_reference_column "names an unknown column")
  orm_compile_fail(value_type_mismatch "invalid conversion from 'const char\\*' to 'orm::Col<")
  orm_compile_fail(lossy_numeric_comparison "use of deleted function")
  orm_compile_fail(lossy_aggregate_comparison "use of deleted function")
  orm_compile_fail(runtime_sql_string "no matching function for call to 'orm::Db::query\\(")
  orm_compile_fail(runtime_sql_pointer "call to consteval function 'orm::Sql\\(input\\)' is not a constant expression")
  orm_compile_fail(async_return_query "run\\(\\) must not return a Task or a Query")

  if(ORM_WITH_SQLITE)
    add_executable(blog_example examples/blog.cpp)
    target_link_libraries(blog_example PRIVATE orm::orm)
  endif()
endif()
