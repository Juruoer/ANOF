# 人工按需运行，不把环境时钟观测作为常规 CTest 断言。
add_executable(anof_timer_probe EXCLUDE_FROM_ALL TimerProbe.cc)
target_link_libraries(anof_timer_probe PRIVATE muduox_net)
target_compile_features(anof_timer_probe PRIVATE cxx_std_17)
set_target_properties(anof_timer_probe PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(anof_timer_probe PRIVATE -Wall -Wextra -Wconversion -Wshadow)

# 复用真实 SQLite 测试后端。计时进程和 gcov 进程分开，避免把插桩开销算进恢复时间。
add_library(anof_recovery_probe_support OBJECT EXCLUDE_FROM_ALL
        RecoveryProbe.cc
        ${PROJECT_SOURCE_DIR}/anof/infrastructure/persistence/sqlite/tests/SqliteTestDriveBackend.cc
        ${PROJECT_SOURCE_DIR}/anof/infrastructure/persistence/sqlite/tests/SqliteTestMetadataBackend.cc)
target_link_libraries(anof_recovery_probe_support PUBLIC anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_recovery_probe_support PRIVATE -Wall -Wextra -Wconversion -Wshadow)
add_executable(anof_recovery_probe EXCLUDE_FROM_ALL)
target_link_libraries(anof_recovery_probe PRIVATE anof_recovery_probe_support)

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_executable(anof_recovery_counts EXCLUDE_FROM_ALL
            ${PROJECT_SOURCE_DIR}/anof/application/transfer/TransferRecovery.cc)
    target_link_libraries(anof_recovery_counts PRIVATE anof_recovery_probe_support)
    target_compile_options(anof_recovery_counts PRIVATE -O0 --coverage)
    target_link_options(anof_recovery_counts PRIVATE --coverage)
endif ()
