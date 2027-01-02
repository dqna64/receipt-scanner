find_package(Catch2 3 CONFIG REQUIRED)

add_executable(unit_tests
  trivial_test.cpp
  db_test.cpp
  auth_test.cpp
  sigv4_test.cpp
  image_store_test.cpp
  image_normalizer_test.cpp
  receipt_test.cpp
  ledger_test.cpp
  scan_worker_test.cpp
  match_test.cpp
  recurring_test.cpp
  browse_test.cpp
  stats_test.cpp
  anthropic_provider_test.cpp
)
target_link_libraries(unit_tests PRIVATE receipt_scanner_lib Catch2::Catch2WithMain)
# Fixture images live in the source tree (tests/fixtures/), not the build dir -- this lets
# the test binary find them regardless of where/how it was built (CI vs local, in/out-of-tree).
target_compile_definitions(unit_tests PRIVATE RECEIPT_SCANNER_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

include(CTest)
include(Catch)
# Every test runs after prepare_test_db, which rebuilds the tests' own database; ctest runs it for a
# filtered run (-R) too. The timeout turns a hung connection into a failure.
add_test(NAME prepare_test_db COMMAND "${CMAKE_SOURCE_DIR}/scripts/prepare-test-db.sh")
set_tests_properties(prepare_test_db PROPERTIES FIXTURES_SETUP test_db TIMEOUT 60)
catch_discover_tests(unit_tests PROPERTIES FIXTURES_REQUIRED test_db TIMEOUT 120)
