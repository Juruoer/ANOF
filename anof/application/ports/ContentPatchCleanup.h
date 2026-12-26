#pragma once
#include <anof/application/ports/ContentStore.h>

namespace anof {
// 仅由明确提交成功的元数据任务交付。generation 是 replace 后的新代次。
// changed 是事务确认的增量，不从文件重建，也不包含此前的完整块。
struct CommittedContentPatch {
    UploadId upload;
    UploadGeneration generation;
    ContentCheckpoint point;
    VersionWindow changed;
};

// ContentAccess::Append 必须返回此接口。syncPatch 后只允许一次提交成功清理或直接关闭。
// 原线程、原句柄、同一上传独占期内使用。关闭和析构本身绝不删除旧槽。
class ContentAppendFile : public ContentFile {
public:
    virtual ContentStatus finishCommittedPatch(const CommittedContentPatch&) = 0;
};

// Append 句柄在 syncPatch 成功后原地持有，不能复制、移交或跨重开复用。
class SyncedContentPatch {
public:
    SyncedContentPatch(UploadId upload, const ContentCheckpoint& before, const ContentPatch& candidate,
                       const ContentObservation& synced)
        : upload_(upload), before_(before), candidate_(candidate), synced_(synced) {}
    SyncedContentPatch(const SyncedContentPatch&) = delete;
    SyncedContentPatch& operator=(const SyncedContentPatch&) = delete;

    // 仅核对提交回执和文件事实。返回 None 表示没有旧槽。错误也消耗本次机会。
    // 适配器仍须复核持有的描述符、路径和目录身份，并在删旧槽后同步目录。
    ContentResult<TailSlot> consume(const CommittedContentPatch&, const ContentObservation& current);

private:
    UploadId upload_;
    ContentCheckpoint before_;
    ContentPatch candidate_;
    ContentObservation synced_;
    bool consumed_ = false;
};
}  // namespace anof
