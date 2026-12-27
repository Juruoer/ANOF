// 定义下载与回收共享的对象访问凭证。

#pragma once
#include <anof/core/Id.h>

#include <map>
#include <memory>
namespace muduox::net {
class EventLoop;
}
namespace anof::runtime {
/// 协调同一内容对象的下载和回收，允许多个读者共存，删除必须取得独占资格。
/// 只在所属事件循环登记活动资格。进程内的登记不能代替元数据线程对持久化删除状态的复核。
class BlobAccessRegistry {
public:
    /// 代表一次对象读取或独占删除的资格。在所属事件循环析构时归还，登记表必须比它存活更久。
    class Lease {
    public:
        ~Lease();
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

    private:
        friend class BlobAccessRegistry;
        Lease(BlobAccessRegistry& owner, BlobId id, bool write) : owner_(owner), id_(id), write_(write) {}
        BlobAccessRegistry& owner_;
        BlobId id_;
        bool write_;
        bool active_ = false;
    };
    explicit BlobAccessRegistry(muduox::net::EventLoop& loop) : loop_(loop) {}
    ~BlobAccessRegistry();
    BlobAccessRegistry(const BlobAccessRegistry&) = delete;
    BlobAccessRegistry& operator=(const BlobAccessRegistry&) = delete;

    /// 尝试共享读取，已有独占删除者时不能取得资格。
    std::unique_ptr<Lease> tryAcquireRead(BlobId);

    /// 仅在没有读者或其他删除者时授予独占资格。
    std::unique_ptr<Lease> tryAcquireDelete(BlobId);

    /// 检查是否还有活动读者，不能代替数据库引用检查。
    bool pinned(BlobId) const;

private:
    /// 同一对象允许多个读者，删除期间不允许新读者进入。
    struct Entry {
        std::size_t readers = 0;
        bool deleting = false;
    };
    muduox::net::EventLoop& loop_;
    std::map<BlobId, Entry> entries_;
};
}  // namespace anof::runtime
