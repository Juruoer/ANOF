// 提供文件树契约使用的初始节点、内容与审计读取入口。

#pragma once
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/domain/drive/SpacePath.h>
#include <tests/persistence_contract/TestTransferBackend.h>
namespace anof::testing {
/// 把一组相关的节点、对象和计费初值作为整体提供给后端。
struct DriveSeed {
    TransferSeed transfer;
    std::vector<BlobRecord> blobRecords;
    std::vector<TrashEntry> trashEntries;
    std::vector<std::pair<NodeId, TrashId>> memberships;
    NodeAccounting nodeAccounting;
    // 每个回收站条目必须由种子显式提供删除时路径，不能从当前树推断。
    std::vector<std::pair<TrashId, SpacePath>> trashPaths{};
};

/// infrastructure第四步提供真实后端。reset拒绝不一致种子，不将mock计入验收。
class TestDriveBackend {
public:
    virtual ~TestDriveBackend() = default;

    /// 按给定种子重新建立测试数据。
    virtual Result<void> reset(const DriveSeed&) = 0;

    /// 新建可独立观察已提交状态的连接。
    virtual Result<std::unique_ptr<DriveMetadataStore>> connect() = 0;

    /// 独立核对文件操作留下的审计记录。
    virtual Result<std::vector<DriveEvent>> readDriveAudit() = 0;
};

/// 创建隔离的文件管理契约环境。
std::unique_ptr<TestDriveBackend> makeTestDriveBackend();
}  // namespace anof::testing
