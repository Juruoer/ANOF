// 提供各类工作线程创建实例资源的工厂。

#pragma once
#include <anof/application/ports/TransferFileStore.h>
#include <anof/runtime/IdentityExecutor.h>

#include <filesystem>

namespace anof::runtime {
/// 在磁盘线程装配文件与内容索引，实例锁及密钥必须覆盖适配器寿命。
Result<std::unique_ptr<TransferFileStore>> makeInstanceTransferFiles(const InstanceLease& lease, const ContentProtection& keys);

/// 在元数据线程启动时加载独立的分享密钥，并核对同一读快照内的实例和密钥标识。
Result<void> bindInstanceShares(MetadataWorkerResources&, const InstanceLease&, SharingSettings);

/// 为不依赖邀请码的元数据任务创建线程资源。
/// 仅按数据库路径打开，不加载邀请密钥，不能用于签发或回看邀请。
Result<MetadataWorkerResources> makeInstanceMetadataResources(const std::filesystem::path& database);

/// 在元数据线程借用租约，打开数据库并核对邀请密钥绑定。
Result<MetadataWorkerResources> makeInstanceMetadataResources(const InstanceLease& lease);

/// 生产入口的重连工厂会借用租约和内容密钥，两者必须活到工作线程退出。
Result<MetadataWorkerResources> makeInstanceMetadataResources(
    const InstanceLease&, const ContentProtection&);

/// 在口令线程创建与初始化策略一致的计算资源。
Result<PasswordWorkerResources> makeInstancePasswordResources();
}  // namespace anof::runtime
