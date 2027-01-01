anof_add_unit_test(anof_sqlite_foundation_unittest SqliteFoundation_unittest.cc)
set_tests_properties(anof_sqlite_foundation_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite")
target_link_libraries(anof_sqlite_foundation_unittest PRIVATE
        anof_sqlite_foundation SQLite::SQLite3
)
target_compile_options(anof_sqlite_foundation_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_transaction_unittest SqliteMetadataTransaction_unittest.cc)
set_tests_properties(anof_sqlite_transaction_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite")
target_link_libraries(anof_sqlite_transaction_unittest PRIVATE
        anof_infrastructure SQLite::SQLite3
)
target_compile_options(anof_sqlite_transaction_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_node_unittest SqliteNodeRepository_unittest.cc)
set_tests_properties(anof_sqlite_node_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite")
target_link_libraries(anof_sqlite_node_unittest PRIVATE
        anof_infrastructure SQLite::SQLite3
)
target_compile_options(anof_sqlite_node_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_persistence_contract_test(
        anof_sqlite_contract_unittest
        SqliteTestMetadataBackend.cc
        anof_infrastructure
)
set_tests_properties(anof_sqlite_contract_unittest PROPERTIES TIMEOUT 60 LABELS "persistence_contract;sqlite")
target_compile_options(anof_sqlite_contract_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_quota_audit_unittest SqliteQuotaAudit_unittest.cc)
set_tests_properties(anof_sqlite_quota_audit_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite")
target_sources(anof_sqlite_quota_audit_unittest PRIVATE
        SqliteTestMetadataBackend.cc
)
target_link_libraries(anof_sqlite_quota_audit_unittest PRIVATE
        anof_infrastructure SQLite::SQLite3
)
target_compile_options(anof_sqlite_quota_audit_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_acceptance_unittest SqliteAcceptance_unittest.cc)
set_tests_properties(anof_sqlite_acceptance_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite")
target_sources(anof_sqlite_acceptance_unittest PRIVATE
        SqliteFaultVfs.cc
        SqliteTestMetadataBackend.cc
)
target_link_libraries(anof_sqlite_acceptance_unittest PRIVATE
        anof_infrastructure SQLite::SQLite3
)
target_compile_options(anof_sqlite_acceptance_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

# 本模块头文件独立编译，不修改根会话维护的公共头文件清单。
set(sqlite_headers
        SqliteInstanceBootstrap.h
        SqliteInitializedState.h
        SqliteInstanceFiles.h
        SqliteBootstrapInternal.h
        SqliteInstanceMaintenance.h
        SqliteOfflineUserLimit.h
        SqliteAuditRepository.h
        SqliteAuthorizationReader.h
        SqliteConnection.h
        SqliteError.h
        SqliteMetadataStore.h
        SqliteMetadataStoreInternal.h
        SqliteMetadataReadSnapshot.h
        SqliteMetadataTransaction.h
        SqliteSchema.h
        SqliteFunctions.h
        SqliteNodeRepository.h
        SqliteOptions.h
        SqliteQuotaRepository.h
        SqliteSpaceRepository.h
        SqliteStatement.h
        SqliteTransactionContext.h
        SqliteValue.h
)
set(sqlite_header_sources)
foreach (header IN LISTS sqlite_headers)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <anof/infrastructure/persistence/sqlite/${header}>\n")
    list(APPEND sqlite_header_sources "${source}")
endforeach ()
add_library(anof_sqlite_headers_check OBJECT ${sqlite_header_sources})
target_link_libraries(anof_sqlite_headers_check PRIVATE anof_infrastructure)

anof_add_unit_test(anof_sqlite_instance_maintenance_unittest SqliteInstanceMaintenance_unittest.cc)
set_tests_properties(anof_sqlite_instance_maintenance_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;instance")
target_link_libraries(anof_sqlite_instance_maintenance_unittest PRIVATE
        anof_infrastructure SQLite::SQLite3
)
target_compile_options(anof_sqlite_instance_maintenance_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_instance_preparation_unittest InstancePreparation_unittest.cc)
set_tests_properties(anof_sqlite_instance_preparation_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;instance;process")
target_link_libraries(anof_sqlite_instance_preparation_unittest PRIVATE
        anof_infrastructure Threads::Threads
)
target_compile_definitions(anof_sqlite_instance_preparation_unittest PRIVATE
        INSTANCE_LOCK_PROBE="$<TARGET_FILE:anof_instance_lock_probe>"
)
target_compile_options(anof_sqlite_instance_preparation_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)
add_dependencies(anof_sqlite_instance_preparation_unittest anof_instance_lock_probe)

set(foundation_headers SqliteSchema.h SqliteConnection.h SqliteStatement.h SqliteValue.h SqliteError.h SqliteFunctions.h SqliteOptions.h)
set(foundation_header_sources)
foreach (header IN LISTS foundation_headers)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/foundation_headers/${header}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <anof/infrastructure/persistence/sqlite/${header}>\n")
    list(APPEND foundation_header_sources "${source}")
endforeach ()
add_library(anof_sqlite_foundation_headers_check OBJECT ${foundation_header_sources})
target_link_libraries(anof_sqlite_foundation_headers_check PRIVATE anof_application)

anof_add_unit_test(anof_sqlite_identity_unittest SqliteIdentity_unittest.cc)
set_tests_properties(anof_sqlite_identity_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;identity")
target_link_libraries(anof_sqlite_identity_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_identity_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

set(identity_headers SqliteAuthorizationReader.h SqliteUserRepository.h SqliteSessionRepository.h SqliteInviteRepository.h SqliteSettingsRepository.h SqliteIdentityAuditRepository.h SqliteIdentitySql.h SqliteTransactionContext.h)
set(identity_header_sources)
foreach (header IN LISTS identity_headers)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/identity_headers/${header}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <anof/infrastructure/persistence/sqlite/${header}>\n")
    list(APPEND identity_header_sources "${source}")
endforeach ()
add_library(anof_sqlite_identity_headers_check OBJECT ${identity_header_sources})
target_link_libraries(anof_sqlite_identity_headers_check PRIVATE anof_application)

anof_add_unit_test(anof_sqlite_read_snapshot_unittest SqliteReadSnapshot_unittest.cc)
set_tests_properties(anof_sqlite_read_snapshot_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite")
target_sources(anof_sqlite_read_snapshot_unittest PRIVATE
        SqliteTestMetadataBackend.cc
)
target_link_libraries(anof_sqlite_read_snapshot_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_read_snapshot_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_instance_bootstrap_unittest SqliteInstanceBootstrap_unittest.cc)
set_tests_properties(anof_sqlite_instance_bootstrap_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;instance;process")
target_sources(anof_sqlite_instance_bootstrap_unittest PRIVATE
        SqliteFaultVfs.cc
)
target_link_libraries(anof_sqlite_instance_bootstrap_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_instance_bootstrap_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_m2_boundaries_unittest SqliteM2Boundaries_unittest.cc)
set_tests_properties(anof_sqlite_m2_boundaries_unittest PROPERTIES TIMEOUT 45 LABELS "integration;sqlite;instance;concurrency;process")
target_link_libraries(anof_sqlite_m2_boundaries_unittest PRIVATE anof_infrastructure Threads::Threads)
target_compile_options(anof_sqlite_m2_boundaries_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_transfer_contract_test(anof_sqlite_transfer_contract_unittest SqliteTestTransferBackend.cc anof_infrastructure)
set_tests_properties(anof_sqlite_transfer_contract_unittest PROPERTIES TIMEOUT 60 LABELS "persistence_contract;sqlite;transfer")
target_sources(anof_sqlite_transfer_contract_unittest PRIVATE SqliteTestMetadataBackend.cc)
anof_add_unit_test(anof_sqlite_transfer_unittest SqliteTransfer_unittest.cc)
set_tests_properties(anof_sqlite_transfer_unittest PROPERTIES TIMEOUT 45 LABELS "integration;sqlite;transfer")
target_sources(anof_sqlite_transfer_unittest PRIVATE
        SqliteTestTransferBackend.cc
        SqliteTestMetadataBackend.cc
)
target_link_libraries(anof_sqlite_transfer_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_transfer_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)
set(transfer_headers SqliteAccountDeletionRepository.h SqliteBrowseRepositories.h SqliteBrowseSchema.h SqliteListingReader.h SqliteTreeRepository.h SqliteTrashRepository.h SqliteNodeAccountingRepository.h SqliteDriveAuditRepository.h SqliteUploadRepository.h SqliteBlobRepository.h SqliteStorageRepository.h SqliteTransferAuditRepository.h)
set(transfer_header_sources)
foreach (header IN LISTS transfer_headers)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/transfer_headers/${header}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <anof/infrastructure/persistence/sqlite/${header}>\n")
    list(APPEND transfer_header_sources "${source}")
endforeach ()
add_library(anof_sqlite_transfer_headers_check OBJECT ${transfer_header_sources})
target_link_libraries(anof_sqlite_transfer_headers_check PRIVATE anof_application)

anof_add_unit_test(anof_sqlite_drive_contract_unittest SqliteTestDriveBackend.cc)
set_tests_properties(anof_sqlite_drive_contract_unittest PROPERTIES TIMEOUT 45 LABELS "sqlite;drive;persistence_contract")
target_sources(anof_sqlite_drive_contract_unittest PRIVATE
        SqliteTestMetadataBackend.cc
        $<TARGET_OBJECTS:anof_drive_contract_cases>
)
target_link_libraries(anof_sqlite_drive_contract_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
anof_add_unit_test(anof_sqlite_drive_unittest SqliteDrive_unittest.cc)
set_tests_properties(anof_sqlite_drive_unittest PROPERTIES TIMEOUT 45 LABELS "integration;sqlite;drive")
target_sources(anof_sqlite_drive_unittest PRIVATE
        SqliteTestDriveBackend.cc
        SqliteTestMetadataBackend.cc
)
target_link_libraries(anof_sqlite_drive_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_drive_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_maintenance_unittest SqliteMaintenance_unittest.cc)
set_tests_properties(anof_sqlite_maintenance_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;maintenance;filesystem;security")
target_sources(anof_sqlite_maintenance_unittest PRIVATE
        SqliteFaultVfs.cc
)
target_link_libraries(anof_sqlite_maintenance_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_maintenance_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_browse_unittest SqliteBrowse_unittest.cc)
set_tests_properties(anof_sqlite_browse_unittest PROPERTIES TIMEOUT 45 LABELS "integration;sqlite;browse")
target_sources(anof_sqlite_browse_unittest PRIVATE SqliteFaultVfs.cc)
target_link_libraries(anof_sqlite_browse_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_browse_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_account_deletion_contract_unittest SqliteTestAccountDeletionBackend.cc)
set_tests_properties(anof_sqlite_account_deletion_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity;persistence_contract")
target_link_libraries(anof_sqlite_account_deletion_contract_unittest PRIVATE anof_infrastructure anof_account_deletion_contract_cases SQLite::SQLite3)
target_compile_options(anof_sqlite_account_deletion_contract_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_account_deletion_unittest SqliteAccountDeletion_unittest.cc)
set_tests_properties(anof_sqlite_account_deletion_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity;maintenance")
target_sources(anof_sqlite_account_deletion_unittest PRIVATE SqliteFaultVfs.cc)
target_link_libraries(anof_sqlite_account_deletion_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_account_deletion_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_deletion_listing_contract_unittest SqliteTestDeletionListingBackend.cc)
set_tests_properties(anof_sqlite_deletion_listing_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity;persistence_contract")
target_link_libraries(anof_sqlite_deletion_listing_contract_unittest PRIVATE anof_infrastructure anof_deletion_listing_contract_cases SQLite::SQLite3)
target_compile_options(anof_sqlite_deletion_listing_contract_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_transfer_policy_contract_unittest SqliteTestTransferPolicyBackend.cc)
set_tests_properties(anof_sqlite_transfer_policy_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;drive;transfer;persistence_contract")
target_link_libraries(anof_sqlite_transfer_policy_contract_unittest PRIVATE anof_infrastructure anof_transfer_policy_contract_cases SQLite::SQLite3)
target_compile_options(anof_sqlite_transfer_policy_contract_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_upload_capacity_contract_unittest SqliteTestTransferBackend.cc)
target_sources(anof_sqlite_upload_capacity_contract_unittest PRIVATE SqliteTestMetadataBackend.cc SqliteTestTransferPolicyBackend.cc)
target_link_libraries(anof_sqlite_upload_capacity_contract_unittest PRIVATE anof_infrastructure anof_upload_capacity_contract_cases SQLite::SQLite3)
set_tests_properties(anof_sqlite_upload_capacity_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;transfer;persistence_contract")

anof_add_unit_test(anof_sqlite_session_management_contract_unittest SqliteTestMetadataBackend.cc)
set_tests_properties(anof_sqlite_session_management_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity;persistence_contract")
target_link_libraries(anof_sqlite_session_management_contract_unittest PRIVATE anof_infrastructure anof_session_management_contract_cases SQLite::SQLite3)

anof_add_unit_test(anof_sqlite_session_management_unittest SqliteSessionManagement_unittest.cc)
set_tests_properties(anof_sqlite_session_management_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;identity")
target_link_libraries(anof_sqlite_session_management_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_session_management_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_invite_history_contract_unittest SqliteTestMetadataBackend.cc)
set_tests_properties(anof_sqlite_invite_history_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity;persistence_contract")
target_link_libraries(anof_sqlite_invite_history_contract_unittest PRIVATE anof_infrastructure anof_invite_history_contract_cases SQLite::SQLite3)

anof_add_unit_test(anof_sqlite_admin_resource_contract_unittest SqliteTestAdminResourceBackend.cc)
set_tests_properties(anof_sqlite_admin_resource_contract_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity;persistence_contract")
target_sources(anof_sqlite_admin_resource_contract_unittest PRIVATE SqliteFaultVfs.cc)
target_link_libraries(anof_sqlite_admin_resource_contract_unittest PRIVATE anof_infrastructure anof_admin_resource_contract_cases SQLite::SQLite3)
target_compile_options(anof_sqlite_admin_resource_contract_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_content_unittest SqliteContent_unittest.cc)
set_tests_properties(anof_sqlite_content_unittest PROPERTIES TIMEOUT 90 LABELS "integration;sqlite;storage")
target_link_libraries(anof_sqlite_content_unittest PRIVATE anof_infrastructure SQLite::SQLite3 PkgConfig::Sodium)
target_compile_options(anof_sqlite_content_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_history_deletion_unittest SqliteTestTransferBackend.cc)
target_sources(anof_sqlite_history_deletion_unittest PRIVATE SqliteTestMetadataBackend.cc SqliteHistoryDeletion_unittest.cc)
target_link_libraries(anof_sqlite_history_deletion_unittest PRIVATE anof_infrastructure anof_history_deletion_contract_cases SQLite::SQLite3)
set_tests_properties(anof_sqlite_history_deletion_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;transfer;identity;persistence_contract")

anof_add_unit_test(anof_sqlite_share_unittest SqliteShare_unittest.cc)
target_link_libraries(anof_sqlite_share_unittest PRIVATE anof_infrastructure anof_share_contract_cases SQLite::SQLite3)
set_tests_properties(anof_sqlite_share_unittest PROPERTIES TIMEOUT 90 LABELS "integration;sqlite;sharing;persistence_contract")

# 仅供手工测量，时间和查询计划不作为 CTest 的通过条件。
add_executable(anof_sqlite_probe EXCLUDE_FROM_ALL
        SqliteProbe.cc SqliteTestDriveBackend.cc SqliteTestMetadataBackend.cc)
target_link_libraries(anof_sqlite_probe PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_probe PRIVATE -Wall -Wextra -Wconversion -Wshadow)

anof_add_unit_test(anof_sqlite_activity_contract_unittest SqliteTestMetadataBackend.cc)
target_link_libraries(anof_sqlite_activity_contract_unittest PRIVATE
        anof_infrastructure anof_activity_contract_cases SQLite::SQLite3)
set_tests_properties(anof_sqlite_activity_contract_unittest PROPERTIES TIMEOUT 30 LABELS "integration;sqlite;persistence_contract")

anof_add_unit_test(anof_sqlite_activity_unittest SqliteActivity_unittest.cc)
target_sources(anof_sqlite_activity_unittest PRIVATE SqliteTestMetadataBackend.cc)
target_link_libraries(anof_sqlite_activity_unittest PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_activity_unittest PRIVATE -Wall -Wextra -Wconversion -Wshadow)
set_tests_properties(anof_sqlite_activity_unittest PROPERTIES TIMEOUT 60 LABELS "integration;sqlite;identity")

# 与第三步探针共享种子和计时器，使用正式结构执行查询和索引对照。
add_executable(anof_sqlite_activity_probe EXCLUDE_FROM_ALL
        SqliteProbe.cc SqliteTestDriveBackend.cc SqliteTestMetadataBackend.cc)
target_link_libraries(anof_sqlite_activity_probe PRIVATE anof_infrastructure SQLite::SQLite3)
target_compile_options(anof_sqlite_activity_probe PRIVATE -Wall -Wextra -Wconversion -Wshadow)
