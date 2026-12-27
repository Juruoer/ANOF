// 为传输策略与复制契约提供管理员、测试目标及故障注入入口。

#pragma once

#include <anof/application/ports/DirectoryCopyRepository.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/TransferPolicyRepository.h>

namespace anof::testing {
/// New isolated instance, valid administrator and member, two or more source nodes.
/// Each connect() opens an independent store against the same fixture.
class TestTransferPolicyBackend {
public:
    virtual ~TestTransferPolicyBackend() = default;

    /// 打开独立连接复核事务结果。
    virtual std::unique_ptr<DriveMetadataStore> connect() = 0;

    /// 提供策略作用的普通成员。
    virtual UserId member() const = 0;

    /// 提供执行变更的操作者。
    virtual PolicyChangeActor actor() const = 0;

    /// 准备可供事务执行的目录复制计划。
    virtual DirectoryCopyPlan copyPlan() const = 0;

    /// 统计已持久化的复制审计以排查部分写入。
    virtual std::size_t copyAuditCount() = 0;

    /// 读取传输策略变更的审计证据。
    virtual std::vector<TransferPolicyEvent> policyAudit() = 0;

    /// Report StorageFull after the first destination node is inserted.
    virtual void failCopyAfterFirstInsert() = 0;

    /// Commit durably, then report CommitOutcomeUnknown once on the next commit.
    virtual void loseNextCommitAcknowledgement() = 0;
};

/// 创建隔离的策略和复制契约环境。
std::unique_ptr<TestTransferPolicyBackend> makeTestTransferPolicyBackend();
}  // namespace anof::testing
