cmake_minimum_required(VERSION 3.25)

project(synctoy-ng
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(synctoy_core
    src/directory_scanner.cpp
    src/execution_hash.cpp
    src/execution_journal.cpp
    src/snapshot.cpp
    src/snapshot_store.cpp
    src/sync_preview.cpp
)

target_include_directories(synctoy_core PUBLIC
    include
)
target_link_libraries(synctoy_core PRIVATE Threads::Threads)

if(WIN32)
    target_link_libraries(synctoy_core PRIVATE bcrypt advapi32)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(synctoy_core PRIVATE OpenSSL::Crypto)
endif()

add_executable(synctoy-ng
    src/main.cpp
)

target_link_libraries(synctoy-ng PRIVATE
    synctoy_core
)

if(MINGW)
    target_link_options(synctoy-ng PRIVATE -municode)
endif()

include(CTest)

option(SYNCTOY_ENABLE_INTEGRATION_TESTS
    "Enable platform-specific integration tests"
    OFF
)

if(BUILD_TESTING)
    add_executable(synctoy-tests
        tests/directory_scanner_tests.cpp
    )

    add_executable(synctoy-execution-journal-tests tests/execution_journal_tests.cpp)
    target_link_libraries(synctoy-execution-journal-tests PRIVATE synctoy_core Threads::Threads)
    target_include_directories(synctoy-execution-journal-tests PRIVATE src)
    add_test(NAME execution_journal_tests COMMAND synctoy-execution-journal-tests)
    set_tests_properties(execution_journal_tests PROPERTIES TIMEOUT 30)
    if(WIN32)
        add_test(NAME ntfs_replacement_regression_tests
            COMMAND synctoy-execution-journal-tests --ntfs-replacement-regressions)
        set_tests_properties(ntfs_replacement_regression_tests PROPERTIES TIMEOUT 30)
    endif()

    target_link_libraries(synctoy-tests PRIVATE
        synctoy_core
    )

    target_include_directories(synctoy-tests PRIVATE src)

    add_test(
        NAME directory_scanner_tests
        COMMAND synctoy-tests
    )

    add_executable(synctoy-snapshot-tests tests/snapshot_tests.cpp)
    target_link_libraries(synctoy-snapshot-tests PRIVATE synctoy_core)
    add_test(NAME snapshot_tests COMMAND synctoy-snapshot-tests)

    add_executable(synctoy-sync-preview-tests tests/sync_preview_tests.cpp)
    target_link_libraries(synctoy-sync-preview-tests PRIVATE synctoy_core)
    add_test(NAME sync_preview_tests COMMAND synctoy-sync-preview-tests)

    if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME preview_cli_tests COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:synctoy-ng>"
            "-DFIXTURE_TOOL=$<TARGET_FILE:synctoy-sync-preview-tests>"
            "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/preview_cli_tests.cmake")
        set_tests_properties(preview_cli_tests PROPERTIES TIMEOUT 30)
        add_test(NAME sync_cli_tests COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:synctoy-ng>"
            "-DEXECUTION_FIXTURE=$<TARGET_FILE:synctoy-execution-journal-tests>"
            "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sync_cli_tests.cmake")
        set_tests_properties(sync_cli_tests PROPERTIES TIMEOUT 30)
    endif()

    add_executable(synctoy-snapshot-store-tests tests/snapshot_store_tests.cpp)
    target_link_libraries(synctoy-snapshot-store-tests PRIVATE synctoy_core)
    target_include_directories(synctoy-snapshot-store-tests PRIVATE src)
    add_test(NAME snapshot_store_tests COMMAND synctoy-snapshot-store-tests)
    set_tests_properties(snapshot_store_tests PROPERTIES TIMEOUT 30)

    if(WIN32)
        add_test(NAME snapshot_store_unc_tests COMMAND synctoy-snapshot-store-tests --unc)
        set_tests_properties(snapshot_store_unc_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    endif()

    if(SYNCTOY_ENABLE_INTEGRATION_TESTS AND WIN32)
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_scanner_tests.cpp")
            message(FATAL_ERROR
                "SYNCTOY_ENABLE_INTEGRATION_TESTS requires tests/windows_scanner_tests.cpp. "
                "The Windows integration suite is not implemented. "
                "Configure with -DSYNCTOY_ENABLE_INTEGRATION_TESTS=OFF to run the scanner tests."
            )
        endif()

        add_executable(synctoy-integration-tests
            tests/windows_scanner_tests.cpp
        )

        target_link_libraries(synctoy-integration-tests PRIVATE
            synctoy_core
        )

        add_test(
            NAME windows_scanner_tests
            COMMAND synctoy-integration-tests
        )
    endif()
endif()

