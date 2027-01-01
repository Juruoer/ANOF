set(ANOF_TEST_NGINX "" CACHE FILEPATH "Explicit nginx executable for isolated TLS proxy acceptance")
find_package(Python3 3.12 REQUIRED COMPONENTS Interpreter)
add_test(NAME anof_activity_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/activity.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_activity_process_test PROPERTIES TIMEOUT 90 LABELS "integration;identity;http;sqlite;process;storage")
add_test(NAME anof_session_management_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/session_management.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_session_management_process_test PROPERTIES TIMEOUT 60 LABELS "integration;identity;http;sqlite;process")
add_test(NAME anof_account_deletion_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/account_deletion.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_account_deletion_process_test PROPERTIES TIMEOUT 90 LABELS "integration;identity;maintenance;http;sqlite;process")
add_test(NAME anof_content_maintenance_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/content_maintenance.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_content_maintenance_process_test PROPERTIES TIMEOUT 90 LABELS "integration;http;sqlite;maintenance;process")
add_test(NAME anof_content_user_limit_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/content_maintenance.py" "$<TARGET_FILE:anof>" --limits)
set_tests_properties(anof_content_user_limit_process_test PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;maintenance;process")
add_test(NAME anof_share_access_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/share_access.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_share_access_process_test PROPERTIES TIMEOUT 60 LABELS "integration;http;sqlite;process;sharing;transfer")
add_test(NAME anof_shared_preview_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/shared_preview.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_shared_preview_process_test PROPERTIES TIMEOUT 90 LABELS "integration;http;sqlite;process;sharing;transfer;maintenance")
add_test(NAME anof_upload_window_process_test COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/upload_window.py" "$<TARGET_FILE:anof>")
set_tests_properties(anof_upload_window_process_test PROPERTIES TIMEOUT 90 LABELS "integration;http;sqlite;process;transfer")
if (ANOF_TEST_NGINX)
    if (NOT EXISTS "${ANOF_TEST_NGINX}")
        message(FATAL_ERROR "ANOF_TEST_NGINX must name an existing executable")
    endif ()
    find_program(ANOF_TEST_OPENSSL openssl REQUIRED)
    add_test(NAME anof_tls_proxy_integration_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tls_proxy.py" --anof "$<TARGET_FILE:anof>"
            --nginx "${ANOF_TEST_NGINX}" --openssl "${ANOF_TEST_OPENSSL}")
    set_tests_properties(anof_tls_proxy_integration_test PROPERTIES TIMEOUT 60 LABELS "integration;http;tls;security;process")
else ()
    message(STATUS "TLS proxy acceptance disabled: supply ANOF_TEST_NGINX explicitly")
endif ()

if (ANOF_ENABLE_INSTALL AND ANOF_BUNDLE_SQLITE)
    set(install_args --cmake "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}"
            --bindir "${CMAKE_INSTALL_BINDIR}" --libdir "${CMAKE_INSTALL_LIBDIR}"
            --datadir "${CMAKE_INSTALL_DATADIR}" --sqlite-version "${SQLite3_VERSION}" --anof-version "${ANOF_VERSION}")
    add_test(NAME anof_server_install_test COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/install_smoke.py" ${install_args})
    set_tests_properties(anof_server_install_test PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE LABELS "integration;deployment;install;process")
    if (ANOF_TEST_NGINX)
        add_test(NAME anof_install_deployment_test COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/install_smoke.py"
                ${install_args} --nginx "${ANOF_TEST_NGINX}" --openssl "${ANOF_TEST_OPENSSL}")
        set_tests_properties(anof_install_deployment_test PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE LABELS "integration;deployment;install;tls;process")
    endif ()
endif ()
