add_library(anof_application STATIC
        identity/AdminResourceService.cc
        sharing/ShareService.cc
        sharing/VisitorService.cc
        sharing/SaveSharedBatch.cc
        browse/BrowseCommands.cc
        browse/BrowseService.cc
        maintenance/Backup.cc
        maintenance/Fsck.cc
        maintenance/Repair.cc
        maintenance/RepairInvariant.cc
        maintenance/MaintenanceEncoding.cc
        transfer/ContentPatchCleanup.cc
        transfer/ContentTransfer.cc
        transfer/TransferRecovery.cc
        transfer/DownloadService.cc
        transfer/UploadService.cc
        transfer/PolicyService.cc
        drive/MaintenanceService.cc
        drive/PurgeTree.cc
        drive/DriveService.cc
        drive/DriveCommands.cc
        drive/DirectoryCopyPlan.cc
        drive/CreateDirectory.cc
        identity/AccountDeletionCleanup.cc
        identity/AccountService.cc
        identity/IdentityService.cc
        identity/ActivityService.cc
        maintenance/InitializeInstance.cc
        maintenance/Initialization.cc
        maintenance/PrepareInstance.cc
)
set_property(SOURCE maintenance/Backup.cc APPEND PROPERTY INCLUDE_DIRECTORIES "${PROJECT_BINARY_DIR}/generated")
target_link_libraries(anof_application PUBLIC anof_domain)
target_compile_options(anof_application PRIVATE -Wall -Wextra -Wconversion -Wshadow)

if (ANOF_BUILD_TESTS)
    add_subdirectory(maintenance/tests)
endif ()
