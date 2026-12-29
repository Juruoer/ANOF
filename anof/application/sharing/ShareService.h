// 在元数据线程处理本人分享。密码摘要由调用者在两次事务之间计算。
#pragma once
#include <anof/application/ports/MetadataStore.h>
#include <anof/application/ports/ShareProtection.h>
#include <anof/application/sharing/ShareCommands.h>

namespace anof {
class VisitSessions;
/// 借用当前工作线程的存储、时钟和实例密钥。每个写操作独立提交，审计由仓储随业务写入。
/// 准备阶段只传递操作者身份，不能把这次的节点或名额检查当作最终授权。
class ShareService {
public:
    ShareService(MetadataStore& store, Clock& clock, const ShareProtection& keys, const SharingSettings& settings, VisitSessions* visits = nullptr)
        : store_(store), clock_(clock), keys_(keys), settings_(settings), visits_(visits) {}
    /// 在计算密码前拒绝无权、冲突或已满的请求。
    Result<Principal> prepare(const RequestContext&, const CreateShare&);
    /// 生成独立凭据，重验身份、节点、期限和名额，仅在提交成功后移交原码。
    Result<ShareLink> create(const RequestContext&, const CreateShare&, const Principal&, std::optional<EncodedPasswordHash>);
    /// 读取本人保留的记录，按创建键查询最多返回一条。
    Result<Page<ShareInfo, SharePosition>> execute(const RequestContext&, ListShares);
    /// 非本人和记录不存在返回相同错误。
    Result<ShareInfo> execute(const RequestContext&, GetShare);
    /// 回看原件并记录审计，不恢复已失效的授权。
    Result<ShareLink> execute(const RequestContext&, RevealShare);
    /// 固定批次操作者，后续每项都要复核该身份。
    Result<Principal> actor(const RequestContext&);
    /// 撤销保留历史，重复撤销不改变失效时刻。
    Result<void> execute(const RequestContext&, RevokeShare, const Principal* expected = nullptr);
    /// 删除本人记录及凭据，不操作源节点。
    Result<void> execute(const RequestContext&, DeleteShareHistory, const Principal* expected = nullptr);
    /// 启动和周期清理共用一次最多 100 条的写事务。
    Result<void> maintain();

private:
    Result<void> change(const RequestContext&, ShareId, ShareBatch::Action, const Principal*);
    MetadataStore& store_;
    Clock& clock_;
    const ShareProtection& keys_;
    SharingSettings settings_;
    VisitSessions* visits_;
};
}  // namespace anof
