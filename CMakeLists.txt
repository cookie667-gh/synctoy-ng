cmake_minimum_required(VERSION 3.25)

project(synctoy-ng
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(synctoy_core
    src/directory_scanner.cpp
    src/snapshot.cpp
    src/snapshot_store.cpp
)

target_include_directories(synctoy_core PUBLIC
    include
)

add_executable(synctoy-ng
    src/main.cpp
)

target_link_libraries(synctoy-ng PRIVATE
    synctoy_core
)

include(CTest)

option(SYNCTOY_ENABLE_INTEGRATION_TESTS
    "Enable platform-specific integration tests"
    OFF
)

if(BUILD_TESTING)
    add_executable(synctoy-tests
        tests/directory_scanner_tests.cpp
    )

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

    add_executable(synctoy-snapshot-store-tests tests/snapshot_store_tests.cpp)
    target_link_libraries(synctoy-snapshot-store-tests PRIVATE synctoy_core)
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

