#pragma once
#include <anof/application/ports/TransferFileStore.h>
#include <anof/runtime/IdentityExecutor.h>

#include <filesystem>

namespace anof::runtime {
Result<std::unique_ptr<TransferFileStore>> makeInstanceTransferFiles(const InstanceLease& lease, const ContentProtection& keys);
// 仅在对应 worker 调用；数据库及密码策略与实例初始化使用同一基线。
Result<MetadataWorkerResources> makeInstanceMetadataResources(const std::filesystem::path& database);
// 在线 worker 持锁加载密钥。仅路径的工厂用于无需签发或回看邀请的离线任务。
Result<MetadataWorkerResources> makeInstanceMetadataResources(const InstanceLease& lease);
Result<MetadataWorkerResources> makeInstanceMetadataResources(
    const InstanceLease&, const ContentProtection&);
Result<PasswordWorkerResources> makeInstancePasswordResources();
}  // namespace anof::runtime
