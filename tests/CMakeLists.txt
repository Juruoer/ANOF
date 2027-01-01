add_subdirectory(persistence_contract)
add_subdirectory(support)

# 每个公共头文件单独编译，防止依赖其他头文件的偶然 include 顺序。
set(public_headers
        anof/core/SettingChange.h
        anof/domain/identity/LoginOrigin.h
        anof/domain/identity/Activity.h
        anof/domain/drive/StorageComposition.h
        anof/application/ports/ActivityRepository.h
        anof/application/ports/ActivityDispatcher.h
        tests/support/ActivityFixture.h
        tests/persistence_contract/ActivitySamples.h
        anof/domain/identity/SessionSettings.h
        anof/application/ports/SessionManagementRepository.h
        anof/application/ports/SessionManagementDispatcher.h
        anof/application/ports/ServerInfo.h
        anof/domain/transfer/PreviewInput.h
        tests/support/PreviewInputFixture.h
        tests/support/SessionManagementFixture.h
        anof/application/sharing/ShareCommands.h
        anof/application/sharing/ShareSaveBudget.h
        anof/application/sharing/SaveSharedBatch.h
        anof/application/drive/CopyNode.h
        anof/application/ports/ShareDispatcher.h
        anof/domain/sharing/MaskedSharerName.h
        anof/domain/sharing/SharingSettings.h
        tests/support/SharingFixture.h
        tests/support/ShareDispatcherFixture.h
        anof/domain/transfer/Preview.h
        anof/domain/transfer/PreviewProbe.h
        anof/application/ports/ContentStore.h
        anof/application/transfer/ContentTransfer.h
        anof/application/ports/ContentPatchCleanup.h
        anof/application/ports/ContentMaintenance.h
        anof/domain/transfer/Content.h
        anof/domain/transfer/ContentEncoding.h
        anof/domain/instance/InstanceFormat.h
        anof/domain/browse/Listing.h
        anof/domain/drive/SpacePath.h
        anof/application/browse/BrowseCommands.h
        anof/application/browse/BrowseService.h
        anof/application/ports/BrowseDispatcher.h
        anof/runtime/BrowseExecutor.h
        anof/application/ports/BrowseMetadataStore.h
        anof/application/ports/CursorAuthenticator.h
        anof/application/maintenance/BrowseInitialization.h
        apps/anof/ShutdownSignals.h
        anof/core/Error.h
        anof/core/Result.h
        anof/core/Id.h
        anof/core/Quantity.h
        anof/core/Clock.h
        anof/domain/identity/Principal.h
        anof/domain/identity/SessionDigest.h
        anof/domain/drive/Node.h
        anof/domain/drive/Space.h
        anof/domain/drive/Quota.h
        anof/domain/drive/DirectoryPolicy.h
        anof/application/drive/CreateDirectory.h
        anof/application/ports/MetadataStore.h
        anof/application/ports/MetadataTransaction.h
        anof/application/ports/AuthorizationReader.h
        anof/application/ports/SpaceRepository.h
        anof/application/ports/NodeRepository.h
        anof/application/ports/QuotaRepository.h
        anof/application/ports/AuditRepository.h
        anof/application/ports/NodeIdGenerator.h
        anof/application/ports/CreateDirectoryDispatcher.h
        anof/application/ports/SessionTokenCodec.h
        anof/application/ports/RequestIdentity.h
        anof/runtime/IdentityExecutor.h
        anof/runtime/InstanceIdentity.h
        anof/runtime/AuthenticationLimiter.h
        anof/runtime/CompletionPump.h
        anof/runtime/MetadataExecutor.h
        anof/runtime/DiskExecutor.h
        anof/runtime/TransferRateBucket.h
        anof/runtime/UploadExecutor.h
        anof/application/transfer/DownloadService.h
        anof/application/transfer/UploadService.h
        anof/application/transfer/TransferRecovery.h
        anof/application/ports/InstancePreparation.h
        anof/application/maintenance/PrepareInstance.h
        anof/runtime/InstanceInitialization.h
        anof/runtime/InstancePasswordPolicy.h
        anof/runtime/InstanceServer.h
        anof/runtime/AnofRuntime.h
        tests/persistence_contract/TestMetadataBackend.h
)
set(header_sources)
foreach (header IN LISTS public_headers)
    string(REPLACE "/" "_" source_name "${header}")
    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${source_name}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <${header}>\n")
    list(APPEND header_sources "${source}")
endforeach ()
add_library(anof_public_headers_check OBJECT ${header_sources})
target_link_libraries(anof_public_headers_check PRIVATE anof_application anof_instance_runtime)

add_subdirectory(integration)

# 领域与端口独立于具体后端；每个头文件独立编译。
set(contract_headers
        anof/application/identity/AdminResourceService.h
        anof/runtime/AdminResourceExecutor.h
        anof/domain/instance/QuotaDefaults.h
        anof/domain/transfer/InstanceTransferLimits.h
        anof/application/ports/AdminResourceDispatcher.h
        tests/support/AdminResourceDispatcherFixture.h
        tests/persistence_contract/TestAdminResourceBackend.h
        anof/domain/identity/InviteHistory.h
        anof/domain/identity/LoginPolicy.h
        anof/application/ports/InviteHistoryRepository.h
        anof/application/ports/InviteHistoryDispatcher.h
        anof/application/ports/InviteProtection.h
        tests/support/InviteHistoryFixture.h
        anof/domain/transfer/TransferPolicySettings.h
        anof/application/ports/TransferPolicyRepository.h
        anof/application/transfer/PolicyService.h
        anof/application/ports/TransferPolicyDispatcher.h
        anof/application/ports/TransferByteAllowance.h
        anof/application/ports/DirectoryCopyRepository.h
        tests/persistence_contract/TestTransferPolicyBackend.h
        anof/domain/identity/DeletionListing.h
        anof/application/batch/BatchCommands.h
        anof/application/batch/BatchProgress.h
        anof/application/batch/BatchSession.h
        anof/application/ports/BatchDispatcher.h
        anof/application/ports/DeletionListingStore.h
        tests/persistence_contract/TestDeletionListingBackend.h
        anof/domain/identity/AccountDeletion.h
        anof/application/identity/AccountDeletionCleanup.h
        anof/application/identity/AccountDeletionCommands.h
        anof/application/ports/AccountDeletionDispatcher.h
        anof/application/ports/AccountDeletionStore.h
        tests/persistence_contract/TestAccountDeletionBackend.h
        anof/application/transfer/UploadPresentation.h
        anof/domain/drive/Blob.h
        anof/domain/transfer/TransferValues.h
        anof/domain/transfer/Upload.h
        anof/domain/transfer/TransferPolicy.h
        anof/domain/transfer/Storage.h
        anof/application/transfer/TransferCommands.h
        anof/application/maintenance/TransferInitialization.h
        anof/application/ports/UploadRepository.h
        anof/application/ports/BlobRepository.h
        anof/application/ports/StorageRepository.h
        anof/application/ports/TransferAuditRepository.h
        anof/application/ports/TransferMetadataStore.h
        anof/application/ports/TransferFileStore.h
        anof/application/ports/TransferIdGenerator.h
        anof/application/ports/TransferDispatcher.h
        anof/core/Clock.h
        anof/core/Error.h
        anof/core/Id.h
        anof/core/Page.h
        anof/core/Quantity.h
        anof/core/Result.h
        anof/domain/drive/DirectoryPolicy.h
        anof/domain/drive/Node.h
        anof/domain/drive/NodeDetails.h
        anof/domain/drive/Quota.h
        anof/domain/drive/Space.h
        anof/domain/identity/AuthenticationSource.h
        anof/application/identity/AccountService.h
        anof/application/identity/SessionAuthorization.h
        anof/application/identity/ActivityService.h
        anof/application/identity/AccountCommands.h
        anof/application/identity/IdentityService.h
        anof/application/identity/InviteBinding.h
        anof/domain/identity/IdentityEvent.h
        anof/domain/identity/IdentityValues.h
        anof/domain/identity/Invite.h
        anof/domain/identity/Principal.h
        anof/domain/identity/Secrets.h
        anof/domain/identity/Session.h
        anof/domain/identity/SessionDigest.h
        anof/domain/identity/User.h
        anof/domain/instance/InstanceSettings.h
        anof/application/RequestContext.h
        anof/application/drive/CreateDirectory.h
        anof/application/identity/IdentityCommands.h
        anof/application/maintenance/InitializeInstance.h
        anof/application/maintenance/Initialization.h
        anof/application/maintenance/PrepareInstance.h
        anof/application/ports/AuditRepository.h
        anof/application/ports/AuthorizationReader.h
        anof/application/ports/CreateDirectoryDispatcher.h
        anof/application/ports/CredentialIssuer.h
        anof/application/ports/IdentityAuditRepository.h
        anof/application/ports/IdentityDispatcher.h
        anof/application/ports/IdentityIdGenerator.h
        anof/application/ports/InstanceInitialization.h
        anof/application/ports/InstancePreparation.h
        anof/application/ports/InstanceSettingsRepository.h
        anof/application/ports/InviteRepository.h
        anof/application/ports/InviteTokenCodec.h
        anof/application/ports/MetadataReadSnapshot.h
        anof/application/ports/MetadataStore.h
        anof/application/ports/MetadataTransaction.h
        anof/application/ports/NodeIdGenerator.h
        anof/application/ports/NodeRepository.h
        anof/application/ports/PasswordHasher.h
        anof/application/ports/QuotaRepository.h
        anof/application/ports/RequestIdentity.h
        anof/application/ports/SessionRepository.h
        anof/application/ports/SessionTokenCodec.h
        anof/application/ports/SpaceRepository.h
        anof/application/ports/TaskDispatcher.h
        anof/application/ports/UserRepository.h
)
set(contract_header_sources)
foreach (header IN LISTS contract_headers)
    string(REPLACE "/" "_" source_name "${header}")
    set(source "${CMAKE_CURRENT_BINARY_DIR}/contract_headers/${source_name}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <${header}>\n")
    list(APPEND contract_header_sources "${source}")
endforeach ()
add_library(anof_contract_headers_check OBJECT ${contract_header_sources})
target_link_libraries(anof_contract_headers_check PRIVATE anof_application)

set(setup_headers
        apps/anof/Init.h
        apps/anof/TerminalPassword.h
        anof/runtime/InstanceInitialization.h
        anof/runtime/InstancePasswordPolicy.h
)
set(setup_header_sources)
foreach (header IN LISTS setup_headers)
    string(REPLACE "/" "_" source_name "${header}")
    set(source "${CMAKE_CURRENT_BINARY_DIR}/setup_headers/${source_name}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <${header}>\n")
    list(APPEND setup_header_sources "${source}")
endforeach ()
add_library(anof_setup_headers_check OBJECT ${setup_header_sources})
target_link_libraries(anof_setup_headers_check PRIVATE anof_application)

add_library(anof_identity_headers_check OBJECT
        ${CMAKE_CURRENT_BINARY_DIR}/headers/anof_runtime_IdentityExecutor.h.cc
        ${CMAKE_CURRENT_BINARY_DIR}/headers/anof_runtime_InstanceIdentity.h.cc
        ${CMAKE_CURRENT_BINARY_DIR}/headers/anof_runtime_AuthenticationLimiter.h.cc)
target_link_libraries(anof_identity_headers_check PRIVATE anof_runtime)

add_subdirectory(diagnostics)

# M4根侧端口独立验证，不经尚未交付schema4的具体适配器。
set(drive_headers
        anof/application/drive/MaintenanceService.h
        anof/application/drive/PurgeTree.h
        anof/runtime/BlobAccessRegistry.h
        anof/runtime/MaintenanceExecutor.h
        anof/application/drive/DriveService.h
        anof/runtime/DriveExecutor.h
        anof/domain/drive/Trash.h
        anof/domain/drive/TreePolicy.h
        anof/domain/drive/NodeAccounting.h
        anof/domain/drive/Blob.h
        anof/application/drive/DriveCommands.h
        anof/application/ports/DriveMetadataStore.h
        anof/application/ports/TreeRepository.h
        anof/application/ports/TrashRepository.h
        anof/application/ports/NodeAccountingRepository.h
        anof/application/ports/DriveAuditRepository.h
        anof/application/ports/DriveIdGenerator.h
        anof/application/ports/DriveDispatcher.h
        tests/persistence_contract/TestDriveBackend.h
)
set(drive_header_sources)
foreach (header IN LISTS drive_headers)
    string(REPLACE "/" "_" source_name "${header}")
    set(source "${CMAKE_CURRENT_BINARY_DIR}/drive_headers/${source_name}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <${header}>\n")
    list(APPEND drive_header_sources "${source}")
endforeach ()
add_library(anof_drive_headers_check OBJECT ${drive_header_sources})
target_link_libraries(anof_drive_headers_check PRIVATE anof_application)

# 公共维护端口不依赖具体数据库、文件适配或HTTP实现。
set(maintenance_headers
        anof/application/maintenance/Backup.h
        anof/runtime/InstanceMaintenance.h
        anof/runtime/LogSink.h
        anof/runtime/AuditRetentionExecutor.h
        anof/application/maintenance/Fsck.h
        anof/application/ports/MaintenanceDigest.h
        anof/application/ports/MaintenanceRecovery.h
        anof/runtime/OfflineRecovery.h
        anof/domain/maintenance/MaintenanceValues.h
        anof/domain/identity/PublicOrigin.h
        anof/application/ports/MaintenanceResult.h
        anof/application/ports/MaintenanceIdGenerator.h
        anof/application/ports/OfflineInstanceAccess.h
        anof/application/ports/MaintenanceStateReader.h
        anof/application/ports/MetadataInspection.h
        anof/application/ports/MetadataSnapshot.h
        anof/application/ports/MetadataRepair.h
        anof/application/ports/MaintenanceFileStore.h
        anof/application/ports/AuditRetention.h
)
set(maintenance_header_sources)
foreach (header IN LISTS maintenance_headers)
    string(REPLACE "/" "_" source_name "${header}")
    set(source "${CMAKE_CURRENT_BINARY_DIR}/maintenance_headers/${source_name}.cc")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <${header}>\n")
    list(APPEND maintenance_header_sources "${source}")
endforeach ()
add_library(anof_maintenance_headers_check OBJECT ${maintenance_header_sources})
target_link_libraries(anof_maintenance_headers_check PRIVATE anof_application)

add_subdirectory(deployment)

add_subdirectory(build)
