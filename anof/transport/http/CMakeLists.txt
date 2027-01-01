add_library(anof_http STATIC
        internal/ActivityHandler.cc
        internal/ActivityProtocol.cc
        internal/ActivityResponse.cc
        internal/AdminResourceHandler.cc
        internal/TransferPolicyHandler.cc
        internal/BatchHandler.cc
        internal/Sharing.cc
        BrowseProtocol.cc
        BrowseResponse.cc
        BrowseHandlers.cc
        DriveRequest.cc
        DriveResponse.cc
        DriveHandlers.cc
        DownloadResponse.cc
        DownloadStream.cc
        TransferRequest.cc
        TransferResponse.cc
        UploadStream.cc
        BrowserSecurity.cc
        RequestCredentials.cc
        CreateDirectoryJson.cc
        JsonResponse.cc
        IdentityStream.cc
        AccountResponse.cc
        internal/AccountDeletionHandler.cc
        AccountRequest.cc
        IdentityRequest.cc
        IdentityResponse.cc
        internal/IdentityJson.cc
        internal/FlatJson.cc
        RequestTrace.cc
        HttpApi.cc
        CreateDirectoryHandler.cc
)
target_link_libraries(anof_http PUBLIC anof_application muduox_http PRIVATE muduox_router muduox_middleware nlohmann_json::nlohmann_json)
target_compile_options(anof_http PRIVATE -Wall -Wextra -Wconversion -Wshadow)

if (ANOF_BUILD_TESTS)
    add_subdirectory(tests)
endif ()
