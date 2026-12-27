// 提供维护契约所需的离线锁、检查副本和持久化适配器。

#pragma once
#include <anof/application/ports/MaintenanceFileStore.h>
#include <anof/application/ports/MetadataInspection.h>
#include <anof/application/ports/MetadataRepair.h>
#include <anof/application/ports/MetadataSnapshot.h>
namespace anof::testing {
/// 后端工厂提供真实私有临时实例；契约用例只使用类型化端口，不执行SQL。
class TestMaintenanceBackend {
public:
    virtual ~TestMaintenanceBackend() = default;

    /// 返回被检查实例的根路径。
    virtual const std::filesystem::path& root() const = 0;

    /// 提供与实例区分的维护工作路径。
    virtual std::filesystem::path work() const = 0;

    /// 借用当前实例锁，使用期不得超过夹具。
    virtual const InstanceLease& lease() const = 0;
    virtual InstanceId instance() const = 0;

    /// 借用只读检查入口。
    virtual MetadataInspection& inspection() = 0;

    /// 借用受限修复入口。
    virtual MetadataRepair& repair() = 0;

    /// 借用元数据快照操作入口。
    virtual MetadataSnapshot& snapshot() = 0;

    /// 借用离线实例访问入口。
    virtual OfflineInstanceAccess& access() = 0;

    /// 借用与实例对应的维护文件入口。
    virtual MaintenanceFileStore& files() = 0;
};

/// 创建持有实例锁及离线适配器的独立环境。
std::unique_ptr<TestMaintenanceBackend> makeTestMaintenanceBackend();
}  // namespace anof::testing
