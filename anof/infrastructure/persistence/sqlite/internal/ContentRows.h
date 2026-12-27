// 为上传与对象提供共用的内容归属、确认点和版本页操作。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
namespace detail {
/// 在租约和内容绑定一致时打开指定模式的连接。
Result<std::unique_ptr<SqliteConnection>> openContentConnection(const InstanceLease&, const ContentProtection&, SqliteOptions, SqliteOpenMode);
/// 比较持锁实例文件和保护对象声明的内容身份。
bool matchesContent(const InstanceLease&, const ContentProtection&);
/// 仅在引导事务中初始化实例绑定。
Result<void> insertBinding(SqliteTransactionContext&, ContentBinding);
/// 核对内容归属与上传和对象状态，不访问文件正文。
Result<void> verifyContentRows(SqliteTransactionContext&);
/// 在借用的事务内维护内容归属、确认点和块版本页。
/// 内容先归上传持有，逐次确认已同步的增量，封口后才能移交对象。
/// 调用方须把上传进度或对象变更与对应的内容记录一起提交。
class ContentRows {
public:
    explicit ContentRows(SqliteTransactionContext& context) : ctx_(context) {}
    /// 读取单例内容格式和可选密钥标识。
    Result<ContentBinding> contentBinding();
    /// 按上传身份读取尚未移交对象的确认点。
    Result<ContentCheckpoint> checkpoint(UploadId);
    /// 按对象身份读取已发布的内容与封口。
    Result<ContentCheckpoint> checkpoint(BlobId);
    /// 按块范围复制版本，拒绝越界或不完整的版本页。
    Result<VersionWindow> versions(ContentId, VersionRange);
    /// 按上传持有的全额预留估计物理写入需求，不用逻辑进度抵扣。
    Result<ByteCount> unwrittenPhysicalBytes();
    /// 为新上传建立初始内容记录，确认偏移从零开始。
    Result<void> registerContent(UploadId, const ContentDescriptor&);
    /// 核对上传代次和原偏移后更新版本增量与尾槽。
    Result<void> confirmPatch(UploadId, const ContentPatch&);
    /// 仅在完整确认且摘要满足预期时登记封口。
    Result<void> confirmSeal(UploadId, UploadGeneration, const Sha256&);
    /// 按提交中的上传和目标对象证据转移内容归属。
    Result<void> publishContent(UploadId, UploadGeneration, BlobId);
    /// 按代次删除仍待清理的上传所持内容记录。
    Result<void> releaseContent(UploadId, UploadGeneration);
    /// 只解除已进入删除阶段的对象对内容的占用。
    Result<void> releaseContent(BlobId);

private:
    SqliteTransactionContext& ctx_;
};
}  // namespace detail
}  // namespace anof::infrastructure::sqlite
