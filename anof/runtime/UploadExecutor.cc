#include <anof/application/identity/AccountDeletionCleanup.h>
#include <anof/application/identity/AdminResourceService.h>
#include <anof/application/transfer/ContentTransfer.h>
#include <anof/application/transfer/DownloadService.h>
#include <anof/application/transfer/PolicyService.h>
#include <anof/application/transfer/TransferRecovery.h>
#include <anof/application/transfer/UploadService.h>
#include <anof/domain/transfer/PreviewProbe.h>
#include <anof/runtime/TransferRateBucket.h>
#include <anof/runtime/UploadExecutor.h>
#include <muduox/net/EventLoop.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <set>
#include <utility>

namespace anof::runtime {
namespace {
bool sameEvidence(const FileEvidence& a, const FileEvidence& b) {
    return a.device == b.device && a.inode == b.inode && a.size == b.size && a.mtimeNs == b.mtimeNs && a.ctimeNs == b.ctimeNs;
}
ErrorCode fileError(TransferFileError error) {
    switch (error) {
    case TransferFileError::NotFound:
        return ErrorCode::NotFound;
    case TransferFileError::AlreadyExists:
        return ErrorCode::IntegrityError;
    case TransferFileError::NoSpace:
        return ErrorCode::StorageFull;
    case TransferFileError::Transient:
        return ErrorCode::Retryable;
    case TransferFileError::Integrity:
        return ErrorCode::IntegrityError;
    case TransferFileError::UnknownEffect:
        return ErrorCode::CommitOutcomeUnknown;
    }
    return ErrorCode::InternalError;
}
template <class T>
Result<T> unwrap(FileResult<T> result) {
    if (auto* error = std::get_if<TransferFileError>(&result)) return fileError(*error);
    return std::move(std::get<T>(result));
}
Result<void> status(FileStatus result) {
    if (auto* error = std::get_if<TransferFileError>(&result)) return fileError(*error);
    return {};
}
Result<void> outcome(TaskCompletion<void> completion) {
    if (auto* result = std::get_if<Result<void>>(&completion.outcome)) return *result;
    return ErrorCode::Retryable;
}
enum class Phase { Queued,
                   Cancelled,
                   Running,
                   Terminal };
struct Control {
    Phase phase = Phase::Queued;
    std::uint64_t id;
    explicit Control(std::uint64_t n) : id(n) {}
};
class Handle final : public TaskHandle {
    std::shared_ptr<Control> c_;

public:
    explicit Handle(std::shared_ptr<Control> c) : c_(std::move(c)) {}
    std::uint64_t id() const noexcept override { return c_->id; }
    CancelBeforeStartResult cancelBeforeStart() noexcept override {
        if (c_->phase == Phase::Queued) {
            c_->phase = Phase::Cancelled;
            return CancelBeforeStartResult::Cancelled;
        }
        return c_->phase == Phase::Running ? CancelBeforeStartResult::AlreadyRunning
                                           : CancelBeforeStartResult::AlreadyTerminal;
    }
};
template <class State>
void watchProgress(muduox::net::EventLoop& loop, std::weak_ptr<State> weak, std::function<void()> cancel,
                   std::function<bool(const State&)> waiting = {}) {
    loop.runAfter(1, [&loop, weak, cancel, waiting] {
        auto state = weak.lock();
        if (!state || state->retired) return;
        if ((!waiting || !waiting(*state)) && std::chrono::steady_clock::now() - state->progress >= std::chrono::seconds(120))
            cancel();
        else
            watchProgress<State>(loop, weak, cancel, waiting);
    });
}
// 已退出账户的文件恢复由持久注销任务负责，保留原分页位置以便继续遍历其他用户。

/// 注销中的上传由注销任务接管，只允许跳过已请求取消或正在清理的记录。
Result<void> selectRegularRecovery(TransferReadSnapshot& read, std::vector<Upload>& rows) {
    auto* view = dynamic_cast<AccountDeletionReadSnapshot*>(&read);
    if (!view) return {};
    std::vector<Upload> regular;
    for (auto& row : rows) {
        auto owner = view->deletions().lifecycle(row.userId);
        if (!owner) return owner.error();
        if (!owner.value()) return ErrorCode::IntegrityError;
        if (*owner.value() == AccountLifecycle::Registered)
            regular.push_back(std::move(row));
        else if (*owner.value() != AccountLifecycle::Deleting || (!row.cancelRequested && !row.cleanupPending))
            return ErrorCode::IntegrityError;
    }
    rows = std::move(regular);
    return {};
}
Result<UploadService> service(MetadataWorkerResources& r, TransferPolicySettings cfg = {}, UploadSettings uploads = {}) {
    auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
    if (!store || !r.transferIds || !r.contentIds) return ErrorCode::InternalError;
    return UploadService(*store, *r.clock, *r.transferIds, *r.nodeIds, *r.contentIds, cfg, uploads);
}
}  // namespace
/// 由所属事件循环管理传输名额和活动任务，工作回调持有状态直到最后一次清理结束。
struct UploadExecutor::Impl : std::enable_shared_from_this<Impl> {
    muduox::net::EventLoop& loop;
    MetadataExecutor& metadata;
    DiskExecutor& disk;
    DiskSafetyPolicy safety;
    TransferPolicySettings settings;
    UploadSettings uploads;
    std::shared_ptr<TransferRateBucket> uploadBudget, downloadBudget;
    BlobAccessRegistry access;
    bool stopping = false, finished = false, verification = false, recovered = false, recovering = false,
         sweeping = false;
    static constexpr std::size_t cleanupWindow = 8;
    static constexpr std::size_t sweepWindow = 16;
    std::size_t commands = 0, backgrounds = 0, cleaning = 0;
    std::uint64_t nextId = 1;
    std::function<void()> onStopped;
    struct Read;
    std::map<std::uint64_t, std::shared_ptr<Read>> reads;
    std::uint64_t nextRead = 1;
    std::size_t readSlots = 0;

    using Authorize = std::function<Result<DownloadGrant>(MetadataWorkerResources&)>;
    /// 持有 Blob 读资格后再次调用同一授权函数，之后才向磁盘投递打开操作。
    TaskSubmission open(bool metadataOnly, ContentPurpose purpose, Authorize, Completion<OpenedDownload>);
    RuntimeUsage usage() const {
        loop.assertInLoopThread();
        return { patches.size(), readSlots, userReads({}), std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now()) };
    }
    /// 统计该账户仍持有的下载名额。
    std::size_t userReads(std::optional<UserId>) const;

    /// 同账户同方向复用预算，单条连接不能通过重连重新获得一份额度。
    std::shared_ptr<RateStream> streamBudget(std::optional<UserId>, TransferRate, bool upload);
    /// 把已确认的速率变更应用到活动桶，未指定用户时更新所有账户的默认速率。
    void updateRates(std::optional<UserId>, TransferRates, TransferRateOverrides);
    /// 策略提交结果不明时取消受影响的读写流，避免按过期速率继续传输。
    void invalidateRates(std::optional<UserId>);
    /// 确认禁用后取消下载，结果不明时先复查受影响的读取资格。
    void disableReads(UserId, bool);
    struct Patch;
    std::map<UploadId, std::shared_ptr<Patch>> patches;
    std::map<UploadId, bool> busy;
    // 无法确认数据库与文件是否一致时停止自动推进，保留证据供恢复使用。
    std::set<UploadId> frozen;

    /// 将本页处理进度与下一页游标一起保存，清理名额用尽时可从中间继续。
    struct SweepPage {
        std::optional<UploadPosition> activeAfter, cleanupAfter;
        std::vector<Upload> rows;
        UtcTime now;
        std::size_t index = 0;
    };
    std::optional<UploadPosition> activeAfter, cleanupAfter;
    /// 按可用清理容量推进当前页，不能一次把整页塞进磁盘队列。
    void drainSweep(std::shared_ptr<SweepPage>);
    PruneOrder pruneOrder = PruneOrder::EvidenceFirst;
    Impl(muduox::net::EventLoop& l, MetadataExecutor& m, DiskExecutor& d, DiskSafetyPolicy s, TransferPolicySettings cfg, UploadSettings options)
        : loop(l), metadata(m), disk(d), safety(s), settings(cfg), uploads(options), access(l) {
        if (cfg.totalRates.upload.value()) uploadBudget = std::make_shared<TransferRateBucket>(l, cfg.totalRates.upload);
        if (cfg.totalRates.download.value()) downloadBudget = std::make_shared<TransferRateBucket>(l, cfg.totalRates.download);
    }

    /// 只有前台命令、后台任务和两类流都退出后才能报告停止。
    void finish() {
        if (!stopping || finished || commands || backgrounds || !patches.empty() || !reads.empty()) return;
        finished = true;
        auto cb = std::move(onStopped);
        if (cb) cb();
    }
    // 每个链至多一个重试计时器；链总数受命令/活动上传/流上限约束。
    void meta(MetadataExecutor::Operation operation, std::function<void(Result<void>)> cb) {
        auto self = shared_from_this();
        auto submitted = metadata.submitOperation(operation, [cb](auto done) { cb(outcome(std::move(done))); });
        if (auto* error = std::get_if<SubmitError>(&submitted)) {
            if (*error == SubmitError::QueueFull)
                loop.runAfter(
                    .01, [self, operation = std::move(operation), cb = std::move(cb)] { self->meta(operation, cb); });
            else
                loop.queueInLoop([cb = std::move(cb)] { cb(ErrorCode::Retryable); });
        }
    }

    /// 队列满时延后重试，始终保留原来的工作线程选择和清理优先级。
    void io(DiskExecutor::Operation operation, std::function<void(Result<void>)> cb, bool cleanup = false,
            std::size_t lane = 0) {
        auto self = shared_from_this();
        auto submitted = disk.submit(operation, [cb](auto done) { cb(outcome(std::move(done))); }, cleanup, lane);
        if (auto* error = std::get_if<SubmitError>(&submitted)) {
            if (*error == SubmitError::QueueFull)
                loop.runAfter(.01, [self, operation = std::move(operation), cb = std::move(cb), cleanup, lane] {
                    self->io(operation, cb, cleanup, lane);
                });
            else
                loop.queueInLoop([cb = std::move(cb)] { cb(ErrorCode::Retryable); });
        }
    }

    /// 在元数据线程借用服务，将类型化结果带回所属循环。
    template <class T, class F>
    void use(F work, std::function<void(Result<T>)> cb) {
        auto result = std::make_shared<Result<T>>(ErrorCode::InternalError);
        meta(
            [result, work, cfg = settings, options = uploads](auto& r) -> Result<void> {
                auto s = service(r, cfg, options);
                if (!s) return s.error();
                *result = work(s.value());
                if (!*result && result->error().code == ErrorCode::CommitOutcomeUnknown)
                    r.needsFreshConnection = true;
                return {};
            },
            [result, cb = std::move(cb)](auto done) mutable {
                cb(done ? std::move(*result) : Result<T>{ done.error() });
            });
    }

    /// 策略写入在元数据线程执行，确认结果后回到所属循环调整正在传输的流。
    template <class T, class C>
    TaskSubmission policy(RequestContext ctx, C cmd, Completion<T> callback) {
        auto self = shared_from_this();
        return command<T>(std::move(callback), [self, ctx, cmd](auto done) {
            auto result = std::make_shared<Result<T>>(ErrorCode::InternalError);
            self->meta([ctx, cmd, cfg = self->settings, options = self->uploads, result](auto& r) -> Result<void> {
                auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
                if (!store) return ErrorCode::InternalError;
                constexpr bool writes = std::is_same_v<C, SetUploadConcurrency> || std::is_same_v<C, SetDownloadConcurrency> ||
                                        std::is_same_v<C, SetRateDefaults> || std::is_same_v<C, SetUserRates>;
                if constexpr (writes) r.needsFreshConnection = true;
                *result = PolicyService(*store, *r.clock, cfg, options).execute(ctx, cmd);
                if constexpr (writes)
                    r.needsFreshConnection = !*result && result->error().code == ErrorCode::CommitOutcomeUnknown;
                return {}; }, [self, cmd, result, done](auto status) {
                if (!status) *result = status.error();
                if constexpr (std::is_same_v<C, SetUserRates>) {
                    if (*result) self->updateRates(cmd.target, result->value().defaults, result->value().overrides);
                    else if (result->error().code == ErrorCode::CommitOutcomeUnknown) self->invalidateRates(cmd.target);
                }
                if constexpr (std::is_same_v<C, SetRateDefaults>) {
                    if (*result) self->updateRates({}, result->value().effective, {});
                    else if (result->error().code == ErrorCode::CommitOutcomeUnknown) self->invalidateRates({});
                }
                done(std::move(*result)); });
        });
    }

    /// 接纳时占用控制名额，取消请求也须等待完成回调返回才释放名额。
    template <class T, class F>
    TaskSubmission command(Completion<T> callback, F work, std::function<void()> onCancel = {}) {
        loop.assertInLoopThread();
        if (stopping || !recovered) return SubmitError::Stopping;
        if (commands >= 128) return SubmitError::QueueFull;
        if (!callback || nextId == UINT64_MAX) return SubmitError::InternalError;
        try {
            auto self = shared_from_this();
            auto control = std::make_shared<Control>(nextId++);
            auto handle = std::make_unique<Handle>(control);
            loop.queueInLoop([self, control, callback = std::move(callback), work = std::move(work),
                              onCancel = std::move(onCancel)]() mutable {
                if (control->phase == Phase::Cancelled) {
                    control->phase = Phase::Terminal;
                    if (onCancel) onCancel();
                    try {
                        callback({ control->id, CancelledBeforeStart{} });
                    } catch (...) {
                    }
                    --self->commands;
                    self->finish();
                    return;
                }
                control->phase = Phase::Running;
                auto done = [self, control, callback = std::move(callback)](Result<T> result) {
                    if (control->phase == Phase::Terminal) return;
                    control->phase = Phase::Terminal;
                    try {
                        callback({ control->id, std::move(result) });
                    } catch (...) {
                    }
                    --self->commands;
                    self->finish();
                };
                try {
                    work(done);
                } catch (...) {
                    if (control->phase != Phase::Terminal) done(ErrorCode::InternalError);
                }
            });
            ++commands;
            return AcceptedTask{ std::move(handle) };
        } catch (...) {
            return SubmitError::InternalError;
        }
    }
    void release(UploadId id) {
        busy.erase(id);
        --backgrounds;
        finish();
    }

    /// 只接手已登记的清理责任，删除并同步成功后才能确认容量释放。
    void clean(Upload u) {
        // 超出窗口的清理责任仍在数据库中，由后续巡检重新接纳。
        if (finished || !u.cleanupPending || busy.count(u.id) || frozen.count(u.id) || cleaning >= cleanupWindow) return;
        busy.emplace(u.id, true);
        ++cleaning;
        ++backgrounds;
        auto self = shared_from_this();
        auto key = u.location == StagingLocation::Object ? TransferFileKey{ ObjectFile{ *u.pendingBlobId } }
                                                         : TransferFileKey{ TemporaryFile{ u.id } };
        io([key](auto& fs) { return status(fs.removeAndSync(key)); },
           [self, u](auto removed) {
               auto retire = [self, id = u.id] {
                   --self->cleaning;
                   self->release(id);
               };
               if (!removed) {
                   retire();
                   return;
               }
               self->use<Upload>([u](auto& s) { return s.confirmCleanup(u.id, u.generation); },
                                 [retire](auto) { retire(); });
           },
           true);
    }
    /// 按持久状态选择下一阶段，重入时不重复已确认的步骤。
    void advance(Upload u, RequestId request);
    /// 推进候选文件发布，磁盘移动与元数据确认分开处理。
    void publish(Upload u, RequestId request);
    /// 通过新连接核查不确定结果，无法核实时冻结该上传。
    void resolve(UploadId);
    /// 分段读取已确认内容，校验结束后再推进状态。
    void hash(Upload u, RequestId request);
    /// 停止准入并登记排空回调，仍需等待在途清理。
    void stop(std::function<void()> cb);
    NodeCount quarantineSeen, unavailableSeen;
    /// 以数据库确认的范围为准整理文件，不能用文件长度推断提交结果。
    void reconcile(Upload, std::function<void(Result<void>)>);
    /// 启动时核对持久记录、磁盘清单和容量，完成通知决定是否可监听。
    void recover(std::function<void(Result<void>)>);
    /// 按单条记录的状态恢复未完成工作，证据不足时保留现场。
    void recoverOne(Upload, std::function<void(Result<void>)>);
    /// 检查目标长度并按需比对散列。
    void verifyFile(TransferFileKey, FileLength, std::optional<Sha256>, std::function<void(Result<void>)>);
    /// 按游标核对磁盘清单，不能自动删除来源不明的文件。
    void inventory(InventoryArea, std::optional<InventoryCursor>, std::function<void(Result<void>)>);
    /// 逐页恢复指定类别的任务，现行登记上限不能截断旧记录。
    void recoverPage(UploadScan, std::optional<UploadPosition>, std::function<void(Result<void>)>);
    /// 从上一对象之后继续核对已发布内容。
    void checkBlobs(std::optional<BlobId>, std::function<void(Result<void>)>);
    /// 触发一轮有界巡检，保留后续扫描所需的位置。
    void sweep();
    /// 为容量查询补充磁盘侧观测，不能跨磁盘等待持有事务。
    void sampleStorage(Result<StorageView>, std::function<void(Result<StorageView>)>);
    /// 安排下一轮巡检，停止后不再续约。
    void periodic();
    /// 按批推进账户注销所需的传输清理。
    void runDeletionBatch();
    std::optional<UserId> deletionAfter;
    bool firstDeletionScan = true;
    bool deletionRoundProgress = false;
    std::chrono::steady_clock::time_point nextDeletionWarning{};
    void warnDeletionFailure() {
        const auto now = std::chrono::steady_clock::now();
        if (now < nextDeletionWarning) return;
        nextDeletionWarning = now + std::chrono::minutes(1);
        std::fputs("account_deletion: background operation failed\n", stderr);
    }
};
/// 持有单次分段的文件、确认凭据与租约，断连后仍要等在途操作返回。
struct UploadExecutor::Impl::Patch : std::enable_shared_from_this<Patch> {
    std::shared_ptr<Impl> owner;
    RequestContext context;
    UploadPatch patch;
    std::optional<CommittedContentPatch> receipt;
    OwnedTransferFile file;
    std::shared_ptr<RateStream> rate;
    UploadOffset written;
    bool inFlight = false, cancelled = false, finishing = false, retired = false;
    std::chrono::steady_clock::time_point progress = std::chrono::steady_clock::now();
    Patch(std::shared_ptr<Impl> o, RequestContext c, UploadPatch p)
        : owner(std::move(o)), context(std::move(c)), patch(std::move(p)), written(patch.upload.durableOffset) {}
    void retire(const Upload* current = nullptr) {
        retired = true;
        rate->cancel();
        owner->busy.erase(patch.upload.id);
        owner->patches.erase(patch.upload.id);
        if (current && current->cleanupPending) owner->clean(*current);
        owner->finish();
    }
    /// 关闭结果未确定的分段，重新核实确认点后才允许整理尾部。
    void close(std::function<void(Result<void>)> cb = {}) {
        auto self = shared_from_this();
        inFlight = true;
        // 先权威重读；提交不明必须新连接。仅按数据库确认的前缀截断，失败保留现场。
        auto current = std::make_shared<Result<Upload>>(ErrorCode::InternalError);
        owner->meta(
            [self, current](auto& r) -> Result<void> {
                auto fresh = r.reopenConnection();
                if (!fresh) return fresh;
                auto s = service(r);
                if (!s) return s.error();
                *current = s.value().read(self->patch.upload.id);
                return {};
            },
            [self, current, cb](auto read) {
                self->owner->io(
                    [self, current, read](auto&) -> Result<void> {
                        self->file.reset();
                        if (!read || !*current || current->value().durableOffset.value() > self->written.value())
                            return ErrorCode::CommitOutcomeUnknown;
                        return {};
                    },
                    [self, current, cb](auto result) {
                        auto finish = [self, current, cb](Result<void> closed) {
                            if (!closed) self->owner->frozen.insert(self->patch.upload.id);
                            self->inFlight = false;
                            self->retire(*current ? &current->value() : nullptr);
                            if (cb) cb(closed);
                        };
                        if (result && !current->value().cleanupPending)
                            self->owner->reconcile(current->value(), finish);
                        else
                            finish(result);
                    },
                    true);
            });
    }
    /// 仅在提交已确认时按回执清理尾槽，清理失败须冻结上传而不能回退偏移。
    void committed(std::function<void(Result<void>)> cb) {
        auto self = shared_from_this();
        owner->io(
            [self](auto& fs) -> Result<void> {
                auto held = std::move(self->file);
                if (!self->receipt) return ErrorCode::IntegrityError;
                auto* content = dynamic_cast<ContentTransfer*>(&fs);
                if (!content) return ErrorCode::IntegrityError;
                return status(content->finishPatch(*held, *self->receipt));
            },
            [self, cb](auto result) {
                if (!result) self->owner->frozen.insert(self->patch.upload.id);
                self->inFlight = false;
                self->retire();
                cb(result);
            },
            true);
    }
    void cancel() {
        cancelled = true;
        rate->cancel();
        if (!inFlight && !retired) close();
    }
    void watch() {
        auto weak = weak_from_this();
        owner->loop.runAfter(1, [weak] {
            if (auto self = weak.lock()) {
                if (self->retired) return;
                if (!self->rate->waiting() && std::chrono::steady_clock::now() - self->progress >= std::chrono::seconds(120))
                    self->cancel();
                else
                    self->watch();
            }
        });
    }
};
namespace {
// stream 包装器销毁只请求取消；实际租约由协调器持有到文件/事务阶段退休。
template <class State>
class Stream final : public PatchStream {
    std::shared_ptr<State> s_;

public:
    explicit Stream(std::shared_ptr<State> s) : s_(std::move(s)) {}
    ~Stream() override { s_->cancel(); }
    UploadGeneration generation() const noexcept override { return s_->patch.upload.generation; }
    void cancel() noexcept override { s_->cancel(); }
    /// 接纳后由异步任务保管数据块，完成时通过回调归还。
    TaskSubmission feed(OwnedTransferBlock& block, Completion<OwnedTransferBlock> cb) override {
        auto s = s_;
        if (s->cancelled || s->finishing || s->retired) return SubmitError::Stopping;
        if (s->inFlight) return SubmitError::QueueFull;
        if (!cb || !block || block->size == 0 || block->size > block->bytes.size() ||
            block->size > static_cast<std::uint64_t>(s->patch.end.value() - s->written.value()))
            return SubmitError::InternalError;
        auto held = std::make_shared<OwnedTransferBlock>();
        auto submitted = s->owner->template command<OwnedTransferBlock>(
            std::move(cb),
            [s, held](auto done) {
                if (s->cancelled) {
                    s->inFlight = false;
                    s->close();
                    done(ErrorCode::Retryable);
                    return;
                }
                s->owner->io([s, held](auto& fs) { return status(fs.write(*s->file, s->written, **held)); },
                             [s, held, done](auto result) mutable {
                                 s->inFlight = false;
                                 if (result) {
                                     s->written = s->written.add(static_cast<std::int64_t>((*held)->size)).value();
                                     s->progress = std::chrono::steady_clock::now();
                                 } else
                                     s->cancelled = true;
                                 if (s->cancelled) s->close();
                                 if (result)
                                     done(std::move(*held));
                                 else
                                     done(result.error());
                             });
            },
            [s] {
                s->inFlight = false;
                s->cancel();
            });
        if (std::holds_alternative<AcceptedTask>(submitted)) {
            *held = std::move(block);
            s->inFlight = true;
        }
        return submitted;
    }
    /// 先同步内容再确认进度，返回的偏移反映持久化结果。
    TaskSubmission finish(Completion<UploadOffset> cb) override {
        auto s = s_;
        if (s->cancelled || s->finishing || s->retired) return SubmitError::Stopping;
        if (s->inFlight) return SubmitError::QueueFull;
        if (s->written != s->patch.end || !cb) return SubmitError::InternalError;
        auto submitted = s->owner->template command<UploadOffset>(
            std::move(cb),
            [s](auto done) {
                s->owner->io([s](auto& fs) -> Result<void> {
                                 if (auto* content = dynamic_cast<ContentTransfer*>(&fs)) {
                                     auto change = unwrap(content->syncPatch(*s->file, s->patch.upload.generation));
                                     if (!change) return change.error();
                                     s->patch.synced = std::move(change).value();
                                     return {};
                                 }
                                 return ErrorCode::IntegrityError; },
                             [s, done](auto synced) {
                                 if (!synced || s->cancelled) {
                                     s->close([done, synced](auto) {
                                         done(synced ? Error{ ErrorCode::Retryable } : synced.error());
                                     });
                                     return;
                                 }
                                 s->owner->template use<Upload>(
                                     [s](auto& service) { return service.commitPatch(s->context, s->patch, s->receipt); },
                                     [s, done](auto committed) {
                                         if (!committed) {
                                             s->close([done, committed](auto) { done(committed.error()); });
                                             return;
                                         }
                                         s->committed([s, done](auto closed) {
                                             if (!closed)
                                                 done(closed.error());
                                             else
                                                 done(s->patch.end);
                                         });
                                     });
                             });
            },
            [s] {
                s->inFlight = false;
                s->cancel();
            });
        if (std::holds_alternative<AcceptedTask>(submitted)) {
            s->finishing = true;
            s->inFlight = true;
        }
        return submitted;
    }
};
}  // namespace
void UploadExecutor::Impl::advance(Upload u, RequestId request) {
    if (stopping || busy.count(u.id) || frozen.count(u.id)) return;
    if (u.cleanupPending) {
        clean(u);
        return;
    }
    if (u.state == UploadState::Verifying) {
        if (!verification) hash(u, request);
    } else if (u.state == UploadState::Ready)
        publish(u, request);
}
void UploadExecutor::Impl::hash(Upload u, RequestId request) {
    verification = true;
    busy.emplace(u.id, true);
    ++backgrounds;

    /// 跨分块读取保存校验进度，不要求整个文件同时驻留内存。
    struct HashJob {
        OwnedTransferFile file;
        OwnedTransferHash hash;
        TransferBlock block;
        UploadOffset offset;
        bool retired = false;
        std::chrono::steady_clock::time_point progress = std::chrono::steady_clock::now();
    };
    auto job = std::make_shared<HashJob>();
    auto self = shared_from_this();
    watchProgress(loop, std::weak_ptr<HashJob>(job), [weak = weak_from_this(), id = u.id] {
        if (auto owner = weak.lock()) {
            auto it = owner->busy.find(id);
            if (it != owner->busy.end()) it->second = false;
        }
    });
    auto finishHash = [self, job, u, request](Result<Sha256> digest) {
        job->retired = true;
        self->io(
            [job](auto&) -> Result<void> {
                job->file.reset();
                job->hash.reset();
                return {};
            },
            [self, u, request, digest](auto) {
                self->verification = false;
                if (!digest) {
                    // 无法认证的文件留待核查。封口效果未知时按持久确认点恢复。
                    if (digest.error().code == ErrorCode::IntegrityError) {
                        self->frozen.insert(u.id);
                        self->release(u.id);
                        return;
                    }
                    if (digest.error().code == ErrorCode::CommitOutcomeUnknown) {
                        self->resolve(u.id);
                        return;
                    }
                    self->use<Upload>(
                        [u](auto& s) { return s.read(u.id); },
                        [self, u, request](auto current) {
                            if (!current || self->stopping) {
                                self->release(u.id);
                                return;
                            }
                            auto row = current.value();
                            if (row.cleanupPending) {
                                self->release(u.id);
                                self->clean(row);
                                return;
                            }
                            self->use<Upload>(
                                [row, request](auto& service) {
                                    return service.terminate(
                                        row.id, row.generation,
                                        row.cancelRequested ? UploadState::Cancelled : UploadState::Failed,
                                        row.cancelRequested ? TransferFailure::UserDisabled
                                                            : TransferFailure::TemporarilyUnavailable,
                                        request);
                                },
                                [self, u](auto terminal) {
                                    self->release(u.id);
                                    if (terminal) self->clean(terminal.value());
                                });
                        });
                    return;
                }
                self->use<Upload>(
                    [u, request, digest](auto& s) {
                        return s.recordVerification(u.id, u.generation, digest.value(), request);
                    },
                    [self, u, request](auto updated) {
                        if (!updated) {
                            self->resolve(u.id);
                            return;
                        }
                        self->release(u.id);
                        if (updated) self->advance(updated.value(), request);
                        self->sweep();
                    });
            },
            true, 1);
    };
    auto next = std::make_shared<std::function<void()>>();
    *next = [self, job, u, next, finishHash] {
        if (self->stopping || !self->busy.at(u.id)) {
            *next = {};
            finishHash(ErrorCode::Retryable);
            return;
        }
        auto digest = std::make_shared<Result<Sha256>>(ErrorCode::InternalError);
        self->io(
            [job, u, digest](auto& fs) -> Result<void> {
                if (!job->file) {
                    auto* content = dynamic_cast<ContentTransfer*>(&fs);
                    if (!content) return ErrorCode::IntegrityError;
                    auto opened = unwrap(content->openFor(TemporaryFile{ u.id }, ContentAccess::Verify));
                    if (!opened) return opened.error();
                    job->file = std::move(opened).value();
                    auto size = unwrap(fs.stat(*job->file));
                    if (!size) return size.error();
                    if (size.value().size.value() != u.original.length.value()) return ErrorCode::IntegrityError;
                    auto hash = unwrap(fs.beginHash());
                    if (!hash) return hash.error();
                    job->hash = std::move(hash).value();
                }
                auto count = static_cast<std::size_t>(
                    std::min<std::int64_t>(kTransferBlockBytes, u.original.length.value() - job->offset.value()));
                if (count) {
                    auto read = status(fs.read(*job->file, job->offset, count, job->block));
                    if (!read) return read;
                    auto hashed = status(fs.updateHash(*job->hash, job->block));
                    if (!hashed) return hashed;
                    job->offset = job->offset.add(static_cast<std::int64_t>(count)).value();
                }
                if (job->offset.value() == u.original.length.value()) {
                    *digest = unwrap(fs.finishHash(std::move(job->hash)));
                    auto* content = dynamic_cast<ContentTransfer*>(&fs);
                    if (content && *digest && (!u.original.expectedSha256 || *u.original.expectedSha256 == digest->value()))
                        return status(content->seal(*job->file, digest->value()));
                }
                return {};
            },
            [job, u, next, finishHash, digest](auto read) {
                if (read) job->progress = std::chrono::steady_clock::now();
                if (!read || job->offset.value() == u.original.length.value()) {
                    auto cb = finishHash;
                    *next = {};
                    cb(read ? *digest : Result<Sha256>{ read.error() });
                } else {
                    auto invoke = *next;
                    invoke();
                }
            },
            false, 1);
    };
    auto invoke = *next;
    invoke();
}
void UploadExecutor::Impl::resolve(UploadId id) {
    auto self = shared_from_this();
    auto row = std::make_shared<Result<Upload>>(ErrorCode::InternalError);
    meta(
        [id, row](auto& r) -> Result<void> {
            auto fresh = r.reopenConnection();
            if (!fresh) return fresh;
            auto s = service(r);
            if (!s) return s.error();
            *row = s.value().read(id);
            return {};
        },
        [self, id, row](auto read) {
            if (!read || !*row) {
                self->frozen.insert(id);
                self->release(id);
                return;
            }
            // 完成记录已经证明发布成功，不能再次移动文件或重复计费。
            if (row->value().state == UploadState::Completed) {
                self->release(id);
                return;
            }
            self->recoverOne(row->value(), [self, id](auto checked) {
                if (!checked) self->frozen.insert(id);
                self->release(id);
            });
        });
}
void UploadExecutor::Impl::publish(Upload u, RequestId request) {
    busy.emplace(u.id, true);
    ++backgrounds;
    auto self = shared_from_this();
    use<Upload>([u](auto& s) { return s.preparePublish(u.id, u.generation); },
                [self, u, request](auto intent) {
                    if (!intent) {
                        self->release(u.id);
                        return;
                    }
                    auto row = intent.value();
                    self->io(
                        [row](auto& fs) {
                            return status(row.location == StagingLocation::Object
                                              ? fs.syncPublication(row.id, *row.pendingBlobId)
                                              : fs.publish(row.id, *row.pendingBlobId));
                        },
                        [self, row, request](auto moved) {
                            if (!moved) {
                                self->resolve(row.id);
                                return;
                            }
                            self->use<Upload>(
                                [row, request](auto& s) { return s.commitPublish(row.id, row.generation, request); },
                                [self, row](auto committed) {
                                    if (!committed && (committed.error().code == ErrorCode::NameConflict ||
                                                       committed.error().code == ErrorCode::NotFound ||
                                                       committed.error().code == ErrorCode::ParentNotDirectory ||
                                                       committed.error().code == ErrorCode::DepthLimitExceeded)) {
                                        auto reason = committed.error().code == ErrorCode::NameConflict
                                                          ? TransferFailure::NameConflict
                                                      : committed.error().code == ErrorCode::ParentNotDirectory
                                                          ? TransferFailure::ParentNotDirectory
                                                      : committed.error().code == ErrorCode::DepthLimitExceeded
                                                          ? TransferFailure::DepthLimitExceeded
                                                          : TransferFailure::NotFound;
                                        self->use<Upload>(
                                            [row, reason](auto& s) {
                                                return s.publicationConflict(row.id, row.generation, reason);
                                            },
                                            [self, row](auto) { self->release(row.id); });
                                    } else if (!committed)
                                        self->resolve(row.id);
                                    else
                                        self->release(row.id);
                                });
                        });
                });
}
// 只在恢复或未确认的 PATCH 上扫描。每次退回调度器后再读取下一窗口。
void UploadExecutor::Impl::reconcile(Upload u, std::function<void(Result<void>)> cb) {
    struct Scan {
        OwnedTransferFile file;
        UploadOffset at;
        TransferBlock block;
    };
    auto scan = std::make_shared<Scan>();
    auto self = shared_from_this();
    auto next = std::make_shared<std::function<void()>>();
    *next = [self, scan, next, u, cb] {
        // 停机仍排空最后一个窗口。更长的认证扫描留到下次启动，绝不提前截断。
        const bool stop = self->stopping &&
                          u.durableOffset.value() - scan->at.value() > static_cast<std::int64_t>(kTransferBlockBytes);
        self->io([scan, u, stop, quick = !self->recovered && u.state == UploadState::Open](auto& fs) -> Result<void> {
            if (stop) return ErrorCode::Retryable;
            auto* content = dynamic_cast<ContentTransfer*>(&fs);
            if (!content) return ErrorCode::InternalError;
            if (!scan->file) {
                auto opened = unwrap(content->openFor(TemporaryFile{ u.id }, ContentAccess::Recover));
                if (!opened && opened.error().code == ErrorCode::NotFound && u.state == UploadState::Creating) {
                    auto created = unwrap(fs.create(u.id));
                    if (!created) return created.error();
                    return {};
                }
                if (!opened) return opened.error();
                scan->file = std::move(opened).value();
                auto size = unwrap(fs.stat(*scan->file));
                if (!size || size.value().size.value() != u.durableOffset.value()) return ErrorCode::IntegrityError;
                if (quick) {
                    auto clean = unwrap(content->checkOpenLayout(*scan->file, scan->block));
                    if (!clean) return clean.error();
                    if (clean.value()) {
                        scan->at = u.durableOffset;
                        return {};
                    }
                }
            }
            auto n = std::min<std::int64_t>(kTransferBlockBytes, u.durableOffset.value() - scan->at.value());
            if (n) {
                auto read = status(fs.read(*scan->file, scan->at, static_cast<std::size_t>(n), scan->block));
                if (!read) return read;
                scan->at = scan->at.add(n).value();
            }
            if (scan->at == u.durableOffset) return status(fs.truncateAndSync(*scan->file, scan->at));
            return {}; }, [self, scan, next, u, cb](auto result) {
            if (result && scan->at != u.durableOffset) {
                auto invoke = *next;
                invoke();
                return;
            }
            *next = {};
            self->io([scan](auto&) -> Result<void> {
                scan->file.reset();
                return {};
            }, [cb, result](auto closed) { cb(result ? closed : result); }, true); }, true);
    };
    auto invoke = *next;
    invoke();
}

void UploadExecutor::Impl::verifyFile(TransferFileKey key, FileLength length, std::optional<Sha256> expected,
                                      std::function<void(Result<void>)> cb) {
    struct State {
        OwnedTransferFile file;
        OwnedTransferHash hash;
        TransferBlock block;
        UploadOffset offset;
    };
    auto state = std::make_shared<State>();
    auto self = shared_from_this();
    auto next = std::make_shared<std::function<void()>>();
    *next = [self, state, key, length, expected, cb, next] {
        if (self->stopping) {
            *next = {};
            self->io(
                [state](auto&) -> Result<void> {
                    state->file.reset();
                    state->hash.reset();
                    return {};
                },
                [cb](auto) { cb(ErrorCode::Retryable); }, true, 1);
            return;
        }
        self->io(
            [state, key, length, expected](auto& fs) -> Result<void> {
                if (!state->file) {
                    auto opened = unwrap(fs.open(key, false));
                    if (!opened) return opened.error();
                    state->file = std::move(opened).value();
                    auto size = unwrap(fs.stat(*state->file));
                    if (!size) return size.error();
                    if (size.value().size.value() != length.value()) return ErrorCode::IntegrityError;
                    if (expected) {
                        auto hash = unwrap(fs.beginHash());
                        if (!hash) return hash.error();
                        state->hash = std::move(hash).value();
                    }
                }
                if (!expected) return {};
                auto count = static_cast<std::size_t>(
                    std::min<std::int64_t>(kTransferBlockBytes, length.value() - state->offset.value()));
                if (count) {
                    auto r = status(fs.read(*state->file, state->offset, count, state->block));
                    if (!r) return r;
                    r = status(fs.updateHash(*state->hash, state->block));
                    if (!r) return r;
                    state->offset = state->offset.add(static_cast<std::int64_t>(count)).value();
                }
                if (state->offset.value() == length.value()) {
                    auto hash = unwrap(fs.finishHash(std::move(state->hash)));
                    if (!hash) return hash.error();
                    if (hash.value() != *expected) return ErrorCode::IntegrityError;
                }
                return {};
            },
            [self, state, length, expected, cb, next](auto r) {
                if (!r || !expected || state->offset.value() == length.value()) {
                    *next = {};
                    self->io(
                        [state](auto&) -> Result<void> {
                            state->file.reset();
                            state->hash.reset();
                            return {};
                        },
                        [cb, r](auto) { cb(r); }, true, 1);
                } else {
                    auto invoke = *next;
                    invoke();
                }
            },
            false, 1);
    };
    auto invoke = *next;
    invoke();
}
void UploadExecutor::Impl::inventory(InventoryArea area, std::optional<InventoryCursor> after,
                                     std::function<void(Result<void>)> cb) {
    if (stopping) {
        cb(ErrorCode::Retryable);
        return;
    }
    auto self = shared_from_this();
    auto page = std::make_shared<Result<Page<InventoryEntry, InventoryCursor>>>(ErrorCode::InternalError);
    io(
        [page, area, after](auto& fs) -> Result<void> {
            *page = unwrap(fs.inventory(area, PageSize::from(64).value(), after));
            return {};
        },
        [self, area, page, cb](auto read) {
            if (!read || !*page) {
                cb(!read ? read.error() : page->error());
                return;
            }
            auto unavailable = std::make_shared<std::int64_t>(0);
            self->meta(
                [page, area, unavailable](auto& r) -> Result<void> {
                    auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
                    if (!store) return ErrorCode::InternalError;
                    auto opened = store->beginTransferRead();
                    if (!opened) return opened.error();
                    auto& view = *opened.value();
                    for (const auto& entry : page->value().items) {
                        auto* drive = dynamic_cast<DriveReadSnapshot*>(&view);
                        if (!drive) return ErrorCode::InternalError;
                        if (area == InventoryArea::Quarantine) {
                            auto id = QuarantineId::parse(entry.relativeName);
                            if (!id || id.value().toString() != entry.relativeName) return ErrorCode::IntegrityError;
                            auto held = drive->maintenanceState().findQuarantine(id.value());
                            if (!held) return held.error();
                            if (!held.value() || held.value()->state != QuarantineState::Held ||
                                !sameEvidence(held.value()->evidence, entry.evidence)) return ErrorCode::IntegrityError;
                            continue;
                        }
                        if (!entry.knownKey) return ErrorCode::IntegrityError;
                        if (auto* temp = std::get_if<TemporaryFile>(&*entry.knownKey)) {
                            auto u = view.uploads().find(temp->id);
                            if (!u) return u.error();
                            if (!u.value() || u.value()->state == UploadState::Completed ||
                                (isTerminal(u.value()->state) && !u.value()->cleanupPending) ||
                                u.value()->location == StagingLocation::Object)
                                return ErrorCode::IntegrityError;
                        } else {
                            auto id = std::get<ObjectFile>(*entry.knownKey).id;
                            auto blob = view.blobs().find(id);
                            if (!blob) return blob.error();
                            if (blob.value()) {
                                auto record = drive->blobLifecycle().record(id);
                                if (!record) return record.error();
                                if (!record.value()) return ErrorCode::IntegrityError;
                                if (record.value()->state == BlobState::Unavailable) {
                                    const auto& evidence = record.value()->unavailable;
                                    if (!evidence || !evidence->file || !sameEvidence(*evidence->file, entry.evidence)) return ErrorCode::IntegrityError;
                                    ++*unavailable;
                                } else {
                                    auto cost = contentCharge(blob.value()->format, blob.value()->size);
                                    if (!cost || entry.size != cost.value().file) return ErrorCode::IntegrityError;
                                }
                            }
                            if (!blob.value()) {
                                bool owned = false;
                                for (auto scan : { UploadScan::Active, UploadScan::CleanupPending }) {
                                    std::optional<UploadPosition> cursor;
                                    do {
                                        auto owners = view.uploads().scan(scan, r.clock->now(),
                                                                          PageSize::from(64).value(), cursor);
                                        if (!owners) return owners.error();
                                        for (const auto& u : owners.value().items)
                                            if (u.pendingBlobId && *u.pendingBlobId == id) {
                                                if (owned) return ErrorCode::IntegrityError;
                                                if (u.state != UploadState::Committing &&
                                                    u.location != StagingLocation::Object)
                                                    return ErrorCode::IntegrityError;
                                                owned = true;
                                            }
                                        cursor = owners.value().next;
                                    } while (cursor);
                                }
                                if (!owned) return ErrorCode::IntegrityError;
                            }
                        }
                    }
                    return {};
                },
                [self, area, page, cb, unavailable](auto valid) {
                    if (!valid) {
                        cb(valid);
                        return;
                    }
                    auto damaged = self->unavailableSeen.add(*unavailable);
                    if (!damaged) return cb(ErrorCode::IntegrityError);
                    self->unavailableSeen = damaged.value();
                    if (area == InventoryArea::Quarantine) {
                        auto count = self->quarantineSeen.add(static_cast<std::int64_t>(page->value().items.size()));
                        if (!count) {
                            cb(ErrorCode::IntegrityError);
                            return;
                        }
                        self->quarantineSeen = count.value();
                    }
                    if (page->value().next)
                        self->inventory(area, page->value().next, cb);
                    else if (area == InventoryArea::Uploads)
                        self->inventory(InventoryArea::Objects, {}, cb);
                    else if (area == InventoryArea::Objects)
                        self->inventory(InventoryArea::Quarantine, {}, cb);
                    else {
                        const auto seen = self->quarantineSeen;
                        self->meta([seen](auto& resources) -> Result<void> {
                            auto* store = dynamic_cast<DriveMetadataStore*>(resources.metadata.get());
                            if (!store) return ErrorCode::InternalError;
                            auto snapshot = store->beginDriveRead();
                            if (!snapshot) return snapshot.error();
                            auto stats = snapshot.value()->blobLifecycle().gcStatistics();
                            if (!stats) return stats.error();
                            return stats.value().quarantinedObjects == seen ? Result<void>{} : Result<void>{ ErrorCode::IntegrityError };
                        },
                                   cb);
                    }
                });
        });
}
void UploadExecutor::Impl::checkBlobs(std::optional<BlobId> after, std::function<void(Result<void>)> cb) {
    if (stopping) {
        cb(ErrorCode::Retryable);
        return;
    }
    auto self = shared_from_this();
    auto page = std::make_shared<Result<Page<BlobRecord, BlobId>>>(ErrorCode::InternalError);
    auto remaining = std::make_shared<std::int64_t>(unavailableSeen.value());
    meta(
        [page, after, remaining](auto& r) -> Result<void> {
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store) return ErrorCode::InternalError;
            auto read = store->beginTransferRead();
            if (!read) return read.error();
            auto listed = read.value()->blobs().list(PageSize::from(64).value(), after);
            if (!listed) return listed.error();
            auto* drive = dynamic_cast<DriveReadSnapshot*>(read.value().get());
            if (!drive) return ErrorCode::InternalError;
            std::vector<BlobRecord> available;
            for (const auto& blob : listed.value().items) {
                auto row = drive->blobLifecycle().record(blob.id);
                if (!row) return row.error();
                if (!row.value()) return ErrorCode::IntegrityError;
                // 已标损的对象不能按正常内容打开。盘点时已逐 ID 比对物证，此处反查缺失，
                // 不在内存中保存完整 ID 集合。标为 Missing 的对象若重现，盘点已拒绝。
                if (row.value()->state == BlobState::Unavailable) {
                    if (!validateBlobRecord(*row.value()) || !row.value()->unavailable) return ErrorCode::IntegrityError;
                    if (row.value()->unavailable->file && --*remaining < 0) return ErrorCode::IntegrityError;
                } else if (row.value()->state != BlobState::Deleting)
                    available.push_back(*row.value());
            }
            if (!listed.value().next && *remaining != 0) return ErrorCode::IntegrityError;
            *page = Page<BlobRecord, BlobId>{ std::move(available), listed.value().next };
            return {};
        },
        [self, page, cb, remaining](auto read) {
            if (!read || !*page) {
                cb(!read ? read.error() : page->error());
                return;
            }
            self->unavailableSeen = NodeCount::from(*remaining).value();
            auto index = std::make_shared<std::size_t>(0);
            auto next = std::make_shared<std::function<void(Result<void>)>>();
            *next = [self, page, cb, index, next](auto valid) {
                if (!valid || *index == page->value().items.size()) {
                    *next = {};
                    if (!valid)
                        cb(valid);
                    else if (page->value().next)
                        self->checkBlobs(page->value().next, cb);
                    else
                        cb({});
                    return;
                }
                const auto b = page->value().items[(*index)++];
                self->verifyFile(ObjectFile{ b.content.id }, b.content.size, {}, [next](auto r) {
                    auto invoke = *next;
                    // AVAILABLE包含无引用宽限对象；缺文件是损坏，不能由GC补成功。
                    invoke(!r && r.error().code == ErrorCode::NotFound ? Result<void>{ ErrorCode::IntegrityError } : r);
                });
            };
            auto invoke = *next;
            invoke({});
        });
}
void UploadExecutor::Impl::recoverOne(Upload u, std::function<void(Result<void>)> cb) {
    auto self = shared_from_this();
    const auto request = RequestId::parse(u.id.toString()).value();
    // COMMITTING 先确定 rename 的实际位置，再处理取消，避免删除错误 key。
    if (u.state == UploadState::Committing) {
        auto moved = std::make_shared<bool>(false);
        io(
            [u, moved](auto& fs) -> Result<void> {
                auto temp = fs.open(TemporaryFile{ u.id }, false);
                auto object = fs.open(ObjectFile{ *u.pendingBlobId }, false);
                const bool t = std::holds_alternative<OwnedTransferFile>(temp),
                           o = std::holds_alternative<OwnedTransferFile>(object);
                if (!t && std::get<TransferFileError>(temp) != TransferFileError::NotFound)
                    return fileError(std::get<TransferFileError>(temp));
                if (!o && std::get<TransferFileError>(object) != TransferFileError::NotFound)
                    return fileError(std::get<TransferFileError>(object));
                if (t == o) return ErrorCode::IntegrityError;
                *moved = o;
                return {};
            },
            [self, u, request, moved, cb](auto probed) {
                if (!probed) {
                    cb(probed);
                    return;
                }
                if (u.cancelRequested && !*moved) {
                    self->use<Upload>(
                        [u, request](auto& service) {
                            return service.terminate(u.id, u.generation, UploadState::Cancelled,
                                                     TransferFailure::UserDisabled, request);
                        },
                        [self, cb](auto terminal) {
                            if (!terminal)
                                cb(terminal.error());
                            else
                                self->recoverOne(terminal.value(), cb);
                        });
                    return;
                }
                auto key = *moved ? TransferFileKey{ ObjectFile{ *u.pendingBlobId } }
                                  : TransferFileKey{ TemporaryFile{ u.id } };
                self->verifyFile(key, u.original.length, u.actualSha256, [self, u, request, moved, cb](auto valid) {
                    if (!valid) {
                        cb(valid);
                        return;
                    }
                    self->io(
                        [u, moved](auto& fs) {
                            return status(*moved ? fs.syncPublication(u.id, *u.pendingBlobId)
                                                 : fs.publish(u.id, *u.pendingBlobId));
                        },
                        [self, u, request, cb](auto synced) {
                            if (!synced) {
                                cb(synced);
                                return;
                            }
                            self->use<Upload>(
                                [u](auto& s) { return s.markObject(u.id, u.generation); },
                                [self, u, request, cb](auto marked) {
                                    if (!marked) {
                                        cb(marked.error());
                                        return;
                                    }
                                    auto row = marked.value();
                                    if (row.cancelRequested) {
                                        self->use<Upload>(
                                            [row, request](auto& s) {
                                                return s.terminate(row.id, row.generation, UploadState::Cancelled,
                                                                   TransferFailure::UserDisabled, request);
                                            },
                                            [self, cb](auto terminal) {
                                                if (!terminal)
                                                    cb(terminal.error());
                                                else
                                                    self->recoverOne(terminal.value(), cb);
                                            });
                                        return;
                                    }
                                    self->use<Upload>(
                                        [row, request](auto& s) {
                                            return s.commitPublish(row.id, row.generation, request);
                                        },
                                        [self, row, cb](auto committed) {
                                            if (committed) {
                                                cb({});
                                                return;
                                            }
                                            auto code = committed.error().code;
                                            if (code == ErrorCode::NameConflict || code == ErrorCode::NotFound ||
                                                code == ErrorCode::ParentNotDirectory ||
                                                code == ErrorCode::DepthLimitExceeded) {
                                                auto reason = code == ErrorCode::NameConflict
                                                                  ? TransferFailure::NameConflict
                                                              : code == ErrorCode::NotFound ? TransferFailure::NotFound
                                                              : code == ErrorCode::ParentNotDirectory
                                                                  ? TransferFailure::ParentNotDirectory
                                                                  : TransferFailure::DepthLimitExceeded;
                                                self->use<Upload>(
                                                    [row, reason](auto& s) {
                                                        return s.publicationConflict(row.id, row.generation, reason);
                                                    },
                                                    [cb](auto changed) {
                                                        cb(changed ? Result<void>{} : Result<void>{ changed.error() });
                                                    });
                                            } else
                                                cb(committed.error());
                                        });
                                });
                        });
                });
            });
        return;
    }
    if (u.cleanupPending) {
        auto key = u.location == StagingLocation::Object ? TransferFileKey{ ObjectFile{ *u.pendingBlobId } }
                                                         : TransferFileKey{ TemporaryFile{ u.id } };
        io([key](auto& fs) { return status(fs.removeAndSync(key)); },
           [self, u, cb](auto removed) {
               if (!removed) {
                   cb(removed);
                   return;
               }
               self->use<Upload>(
                   [u](auto& s) { return s.confirmCleanup(u.id, u.generation); },
                   [cb](auto cleaned) { cb(cleaned ? Result<void>{} : Result<void>{ cleaned.error() }); });
           },
           true);
        return;
    }
    auto expired = std::make_shared<bool>(false);
    meta(
        [u, expired](auto& r) -> Result<void> {
            *expired = u.expiresAt <= r.clock->now();
            return {};
        },
        [self, u, request, expired, cb](auto read) {
            if (!read) {
                cb(read);
                return;
            }
            if (u.cancelRequested || *expired) {
                self->use<Upload>(
                    [u, request, expired](auto& s) {
                        return s.terminate(
                            u.id, u.generation, u.cancelRequested ? UploadState::Cancelled : UploadState::Expired,
                            u.cancelRequested ? TransferFailure::UserDisabled : TransferFailure::UploadExpired,
                            request);
                    },
                    [self, cb](auto terminal) {
                        if (!terminal)
                            cb(terminal.error());
                        else
                            self->recoverOne(terminal.value(), cb);
                    });
                return;
            }
            if (u.state == UploadState::Ready) {
                auto key = u.location == StagingLocation::Object ? TransferFileKey{ ObjectFile{ *u.pendingBlobId } }
                                                                 : TransferFileKey{ TemporaryFile{ u.id } };
                self->verifyFile(key, u.original.length, u.actualSha256, cb);
                return;
            }
            self->reconcile(u, [self, u, cb](auto valid) {
                if (!valid || u.state != UploadState::Creating) return cb(valid);
                self->use<Upload>(
                    [u](auto& s) { return s.opened(u.id, u.generation); },
                    [cb](auto opened) { cb(opened ? Result<void>{} : Result<void>{ opened.error() }); });
            });
        });
}
void UploadExecutor::Impl::recoverPage(UploadScan scan, std::optional<UploadPosition> after,
                                       std::function<void(Result<void>)> cb) {
    auto self = shared_from_this();
    auto page = std::make_shared<Result<Page<Upload, UploadPosition>>>(ErrorCode::InternalError);
    meta(
        [page, scan, after, limit = uploads.scanBatch](auto& r) -> Result<void> {
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store) return ErrorCode::InternalError;
            auto read = store->beginTransferRead();
            if (!read) return read.error();
            *page = read.value()->uploads().scan(scan, r.clock->now(), limit, after);
            if (!*page) return page->error();
            return selectRegularRecovery(*read.value(), page->value().items);
        },
        [self, page, scan, cb](auto read) {
            if (!read || !*page) {
                cb(!read ? read.error() : page->error());
                return;
            }
            auto index = std::make_shared<std::size_t>(0);
            auto next = std::make_shared<std::function<void(Result<void>)>>();
            *next = [self, page, scan, cb, index, next](auto valid) {
                if (!valid || self->stopping || *index == page->value().items.size()) {
                    *next = {};
                    if (!valid)
                        cb(valid);
                    else if (self->stopping)
                        cb(ErrorCode::Retryable);
                    else if (page->value().next)
                        self->recoverPage(scan, page->value().next, cb);
                    else if (scan == UploadScan::Active)
                        self->recoverPage(UploadScan::CleanupPending, {}, cb);
                    else
                        cb({});
                    return;
                }
                self->recoverOne(page->value().items[(*index)++], [next](auto r) {
                    auto invoke = *next;
                    invoke(r);
                });
            };
            auto invoke = *next;
            invoke({});
        });
}
void UploadExecutor::Impl::recover(std::function<void(Result<void>)> cb) {
    if (recovering || recovered || stopping) {
        loop.queueInLoop([cb] { cb(ErrorCode::InvalidArgument); });
        return;
    }
    recovering = true;
    quarantineSeen = {};
    unavailableSeen = {};
    ++backgrounds;
    auto self = shared_from_this();
    auto done = [self, cb](Result<void> result) {
        self->recovering = false;
        self->recovered = bool(result) && !self->stopping;
        --self->backgrounds;
        cb(self->stopping ? Result<void>{ ErrorCode::Retryable } : result);
        if (self->recovered) {
            self->sweep();
            self->periodic();
            self->runDeletionBatch();
        }
        self->finish();
    };
    meta(
        [](auto& r) -> Result<void> {
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store || !r.contentIds) return ErrorCode::InternalError;
            return auditTransferMetadata(*store, r.clock->now());
        },
        [self, done](auto valid) {
            if (!valid) {
                done(valid);
                return;
            }
            self->inventory(InventoryArea::Uploads, {}, [self, done](auto inventory) {
                if (!inventory) {
                    done(inventory);
                    return;
                }
                self->checkBlobs({}, [self, done](auto objects) {
                    if (!objects) {
                        done(objects);
                        return;
                    }
                    self->recoverPage(UploadScan::Active, {}, done);
                });
            });
        });
}
void UploadExecutor::Impl::sampleStorage(Result<StorageView> view, std::function<void(Result<StorageView>)> cb) {
    if (!view) {
        cb(view.error());
        return;
    }
    auto value = std::make_shared<StorageView>(view.value());
    auto sample = std::make_shared<Result<DiskCapacity>>(ErrorCode::InternalError);
    auto self = shared_from_this();
    io(
        [sample](auto& fs) -> Result<void> {
            *sample = unwrap(fs.capacity());
            return {};
        },
        [self, sample, value, cb](auto measured) {
            if (!measured || !*sample) {
                cb(*value);
                return;
            }
            auto margin = diskSafetyMargin(sample->value().volume, self->safety);
            if (!margin) {
                cb(*value);
                return;
            }
            self->meta(
                [sample, value, margin](auto& r) -> Result<void> {
                    value->disk = DiskSample{ sample->value().free, margin.value(), r.clock->now() };
                    return {};
                },
                [value, cb](auto read) {
                    if (!read) value->disk.reset();
                    cb(*value);
                });
        });
}
// 每次只选一个用户、一个文件责任或一个元数据批次，跨轮按用户 ID 轮转。
void UploadExecutor::Impl::runDeletionBatch() {
    if (stopping) return;
    ++backgrounds;
    auto self = shared_from_this();
    auto task = std::make_shared<std::optional<AccountDeletionTask>>();
    auto upload = std::make_shared<std::optional<Upload>>();
    auto after = deletionAfter;
    auto retryIntegrity = firstDeletionScan;
    auto next = [self](double delay) {
        --self->backgrounds;
        if (!self->stopping) {
            auto weak = self->weak_from_this();
            self->loop.runAfter(delay, [weak] { if (auto owner = weak.lock()) owner->runDeletionBatch(); });
        }
        self->finish();
    };
    meta([task, upload, after](auto& r) -> Result<void> {
        auto* store = dynamic_cast<AccountDeletionStore*>(r.metadata.get());
        if (!store) return ErrorCode::InternalError;
        auto read = store->beginDeletionRead();
        if (!read) return read.error();
        auto page = read.value()->deletions().unfinished(PageSize{}, after);
        if (!page) return page.error();
        if (page.value().items.empty()) return {};
        *task = page.value().items.front();
        auto owned = read.value()->deletions().transferResponsibilities((*task)->status.userId, PageSize{}, {});
        if (!owned) return owned.error();
        if (!owned.value().items.empty()) *upload = std::move(owned.value().items.front());
        return {}; }, [self, task, upload, retryIntegrity, next](auto selected) {
        if (self->stopping) { next(0); return; }
        if (!selected && !*task) { self->warnDeletionFailure(); next(5); return; }
        if (!*task) {
            self->deletionAfter.reset();
            self->firstDeletionScan = false;
            const bool worked = self->deletionRoundProgress;
            self->deletionRoundProgress = false;
            next(worked ? .05 : 1);
            return;
        }
        const auto row = **task;
        const auto user = row.status.userId;
        self->deletionAfter = user;
        self->disableReads(user, true);
        const auto* blocked = std::get_if<BlockedDeletion>(&row.status.progress);
        if (blocked && blocked->reason == DeletionBlockReason::IntegrityError && !retryIntegrity) { next(.05); return; }

        auto advance = [self, row, next](Result<void> file) {
            if (self->stopping) { next(0); return; }
            self->meta([row, file, options = self->uploads](auto& r) -> Result<void> {
                auto* store = dynamic_cast<AccountDeletionStore*>(r.metadata.get());
                if (!store) return ErrorCode::InternalError;
                r.needsFreshConnection = true;
                auto result = advanceAccountDeletionBatch(*store, row, r.clock->now(), file,
                                                          options.pruneBatch);
                r.needsFreshConnection = !result && result.error().code == ErrorCode::CommitOutcomeUnknown;
                return result; }, [self, next, file](auto result) {
                if (!result && result.error().code != ErrorCode::UploadBusy &&
                    result.error().code != ErrorCode::PreconditionFailed) self->warnDeletionFailure();
                const bool progressed = file && (result || result.error().code == ErrorCode::UploadBusy);
                if (progressed) self->deletionRoundProgress = true;
                next(progressed ? .05 : 2); });
        };
        if (!selected) { advance(selected.error()); return; }
        if (!*upload) { advance({}); return; }
        const auto phase = blocked ? blocked->phase : std::get<ProcessingDeletion>(row.status.progress).phase;
        if (phase != DeletionPhase::Transfers) { advance(ErrorCode::IntegrityError); return; }
        const auto id = (*upload)->id;
        if (self->busy.count(id) || self->patches.count(id)) {
            if (auto lease = self->busy.find(id); lease != self->busy.end()) lease->second = false;
            auto patch = self->patches.find(id);
            if (patch != self->patches.end()) patch->second->cancel();
            next(.1);
            return;
        }
        // 持有上传资格后重读，不能凭先前分页的 generation 删除路径。
        self->busy.emplace(id, true);
        ++self->backgrounds;
        self->use<Upload>([id](auto& service) { return service.read(id); },
            [self, id, advance](auto current) {
                auto done = [self, id, advance](Result<void> result) {
                    self->release(id);
                    advance(result);
                };
                if (!current) { done(current.error()); return; }
                if (isTerminal(current.value().state) && !current.value().cleanupPending) { done({}); return; }
                if (!current.value().cleanupPending && !current.value().cancelRequested) { done(ErrorCode::IntegrityError); return; }
                self->recoverOne(current.value(), done);
            }); });
}
void UploadExecutor::Impl::periodic() {
    auto weak = weak_from_this();
    loop.runAfter(60, [weak] {
        if (auto self = weak.lock()) {
            if (self->stopping) return;
            self->sweep();
            self->periodic();
        }
    });
}
void UploadExecutor::Impl::sweep() {
    if (stopping || !recovered || sweeping) return;
    sweeping = true;
    ++backgrounds;
    auto self = shared_from_this();
    auto batch = std::make_shared<SweepPage>();
    batch->activeAfter = activeAfter;
    batch->cleanupAfter = cleanupAfter;
    meta(
        [batch, options = uploads, order = pruneOrder](auto& r) -> Result<void> {
            batch->now = r.clock->now();
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store) return ErrorCode::InternalError;
            {
                auto read = store->beginTransferRead();
                if (!read) return read.error();
                for (auto scan : { UploadScan::Active, UploadScan::CleanupPending }) {
                    auto& cursor = scan == UploadScan::Active ? batch->activeAfter : batch->cleanupAfter;
                    auto page = read.value()->uploads().scan(scan, batch->now, options.scanBatch, cursor);
                    if (!page) return page.error();
                    cursor = page.value().next;
                    auto filtered = selectRegularRecovery(*read.value(), page.value().items);
                    if (!filtered) return filtered;
                    for (auto& u : page.value().items) batch->rows.push_back(std::move(u));
                }
            }
            r.needsFreshConnection = true;
            auto result = forgetTerminalUploads(*store, batch->now, options.pruneBatch, {},
                                                order);
            r.needsFreshConnection = !result && result.error().code == ErrorCode::CommitOutcomeUnknown;
            return result;
        },
        [self, batch](auto read) {
            if (read) {
                self->pruneOrder = self->pruneOrder == PruneOrder::EvidenceFirst
                                       ? PruneOrder::RecordsFirst
                                       : PruneOrder::EvidenceFirst;
                self->activeAfter = batch->activeAfter;
                self->cleanupAfter = batch->cleanupAfter;
                self->drainSweep(batch);
            } else {
                self->sweeping = false;
                --self->backgrounds;
                self->finish();
            }
        });
}
void UploadExecutor::Impl::drainSweep(std::shared_ptr<SweepPage> batch) {
    auto self = shared_from_this();
    // 两页共享一个投递窗口。后续扫描不能越过尚未处理的页尾。
    while (!stopping && batch->index < batch->rows.size()) {
        if (backgrounds >= sweepWindow || (batch->rows[batch->index].cleanupPending && cleaning >= cleanupWindow)) {
            loop.runAfter(.01, [self, batch] { self->drainSweep(batch); });
            return;
        }
        const auto& u = batch->rows[batch->index++];
        if (frozen.count(u.id)) continue;
        if (busy.count(u.id)) {
            if (u.cleanupPending) continue;
            if (u.cancelRequested || (u.state != UploadState::Committing && u.expiresAt <= batch->now)) {
                self->busy[u.id] = false;
                auto patch = self->patches.find(u.id);
                if (patch != self->patches.end()) patch->second->cancel();
                if (u.state != UploadState::Committing) {
                    ++self->backgrounds;
                    self->use<Upload>(
                        [u](auto& service) {
                            return service.terminate(
                                u.id, u.generation,
                                u.cancelRequested ? UploadState::Cancelled : UploadState::Expired,
                                u.cancelRequested ? TransferFailure::UserDisabled
                                                  : TransferFailure::UploadExpired,
                                RequestId::parse(u.id.toString()).value());
                        },
                        [self](auto terminal) {
                            if (terminal) self->clean(terminal.value());
                            --self->backgrounds;
                            self->finish();
                        });
                }
            }
            continue;
        }
        if (u.cleanupPending) {
            self->clean(u);
            continue;
        }
        if (u.state == UploadState::Verifying && !u.cancelRequested && u.expiresAt > batch->now) {
            self->advance(u, RequestId::parse(u.id.toString()).value());
            continue;
        }
        // 过期检查及取消先以短事务确认，再清理；READY 不自动重试发布。
        if (!u.cancelRequested && (u.expiresAt > batch->now || u.state == UploadState::Committing)) continue;
        self->busy.emplace(u.id, true);
        ++self->backgrounds;
        self->use<Upload>(
            [u](auto& service) { return service.read(u.id); },
            [self, u](auto row) {
                if (!row || row.value().generation != u.generation || row.value().state != u.state) {
                    self->release(u.id);
                    return;
                }
                auto expired = std::make_shared<bool>(false);
                self->meta(
                    [row, expired](auto& r) -> Result<void> {
                        *expired = row.value().expiresAt <= r.clock->now();
                        return {};
                    },
                    [self, u, row, expired](auto checked) {
                        if (!checked || (!row.value().cancelRequested &&
                                         (!*expired || row.value().state == UploadState::Committing))) {
                            self->release(u.id);
                            return;
                        }
                        self->recoverOne(row.value(), [self, u](auto) { self->release(u.id); });
                    });
            });
    }
    sweeping = false;
    --backgrounds;
    finish();
}
/// 下载读资格覆盖文件操作和清理，不能因请求端提前离开就允许回收对象。
struct UploadExecutor::Impl::Read : std::enable_shared_from_this<Read> {
    std::shared_ptr<Impl> owner;
    std::shared_ptr<RateStream> rate;
    DownloadGrant grant;
    ContentPresentation presentation{ Attachment{} };
    std::uint64_t id;
    bool slot, inFlight = true, cancelled = false, retired = false, closing = false;
    std::size_t pendingBytes = 0;
    OwnedTransferFile file;
    std::unique_ptr<BlobAccessRegistry::Lease> lease;
    std::function<void()> onCancelled;
    std::chrono::steady_clock::time_point progress = std::chrono::steady_clock::now();
    Read(std::shared_ptr<Impl> o, DownloadGrant g, std::uint64_t n, bool stream)
        : owner(std::move(o)), grant(std::move(g)), id(n), slot(stream) {}
    /// 仅在磁盘线程执行。定位读取不会改变后续 Range 的起点，探测字节不交给写端。
    Result<void> probe(TransferFileStore& fs) {
        static_assert(kPreviewProbeBytes <= kTransferBlockBytes);
        // 句柄和缓冲只在本次同步磁盘任务内使用，关闭仍由读租约的统一清理路径负责。
        struct Input final : PreviewInput {
            TransferFileStore& store;
            TransferFileHandle& handle;
            FileLength length;
            TransferBlock sample;
            Input(TransferFileStore& source, TransferFileHandle& file, FileLength size)
                : store(source), handle(file), length(size) {}
            FileLength size() const noexcept override { return length; }
            std::chrono::steady_clock::time_point now() const noexcept override { return std::chrono::steady_clock::now(); }
            Result<std::string_view> read(PreviewRead part) override {
                auto result = status(store.read(handle, part.offset(), part.count(), sample));
                if (!result) return result.error().code == ErrorCode::NotFound ? Error{ ErrorCode::IntegrityError } : result.error();
                if (sample.size != part.count()) return ErrorCode::IntegrityError;
                return std::string_view(reinterpret_cast<const char*>(sample.bytes.data()), sample.size);
            }
        } input(fs, *file, grant.descriptor.blob.size);
        auto result = PreviewProbe::identify(input);
        if (!result) return result.error();
        presentation = result.value();
        return {};
    }
    void close(std::function<void()> cb = {}) {
        if (closing || retired || inFlight) return;
        closing = true;
        auto self = shared_from_this();
        owner->io(
            [self](auto&) -> Result<void> {
                self->file.reset();
                return {};
            },
            [self, cb](auto result) {
                // 清理队列在协调器停止前仍可用；失败不能在loop销毁worker句柄。
                if (!result) std::terminate();
                self->retired = true;
                if (self->rate) self->rate->cancel();
                self->lease.reset();
                if (self->slot) --self->owner->readSlots;
                self->owner->reads.erase(self->id);
                if (cb) cb();
                self->owner->finish();
            },
            true);
    }
    void cancel() {
        auto self = shared_from_this();
        if (rate) rate->cancel();
        const bool first = !cancelled;
        cancelled = true;
        if (!inFlight) close();
        if (first) {
            auto notify = std::move(onCancelled);
            try {
                if (notify) notify();
            } catch (...) {
            }
        }
    }
};
std::shared_ptr<RateStream> UploadExecutor::Impl::streamBudget(std::optional<UserId> user, TransferRate rate, bool upload) {
    std::shared_ptr<TransferRateBucket> bucket;
    if (upload) {
        for (const auto& [id, p] : patches)
            if (p->patch.upload.userId == user && p->rate && (bucket = p->rate->bucket())) break;
    } else {
        for (const auto& [id, r] : reads)
            if (r->grant.user == user && r->rate && (bucket = r->rate->bucket())) break;
    }
    if (!bucket)
        bucket = std::make_shared<TransferRateBucket>(loop, rate, TransferByteAllowance::Clock::now,
                                                      upload ? uploadBudget : downloadBudget);
    return std::make_shared<RateStream>(std::move(bucket));
}
void UploadExecutor::Impl::updateRates(std::optional<UserId> target, TransferRates defaults, TransferRateOverrides overrides) {
    auto update = [&](UserId user, auto& policy, const auto& rate, bool upload) {
        if ((target && user != *target) || !rate || !rate->bucket()) return;
        if (target) policy.userRates = overrides;
        policy.rates = resolveRates(defaults, policy.userRates);
        rate->bucket()->configure(upload ? policy.rates.upload : policy.rates.download);
    };
    for (auto& [id, p] : patches) update(p->patch.upload.userId, p->patch.policy, p->rate, true);
    for (auto& [id, r] : reads)
        if (r->grant.user) update(*r->grant.user, r->grant.policy, r->rate, false);
}
void UploadExecutor::Impl::invalidateRates(std::optional<UserId> target) {
    for (auto& [id, p] : patches)
        if (!target || p->patch.upload.userId == *target) p->cancel();
    std::vector<std::shared_ptr<Read>> affected;
    for (auto& [id, r] : reads)
        if (r->grant.user && (!target || r->grant.user == *target)) affected.push_back(r);
    for (auto& r : affected) r->cancel();
}
std::size_t UploadExecutor::Impl::userReads(std::optional<UserId> user) const {
    std::size_t count = 0;
    for (const auto& entry : reads)
        if (entry.second->slot && entry.second->grant.user == user) ++count;
    return count;
}
void UploadExecutor::Impl::disableReads(UserId user, bool confirmed) {
    // 已退休读取无需新metadata任务，尤其不能在停止屏障完成后重新生产工作。
    if (reads.empty()) return;
    auto affected = std::make_shared<std::vector<std::shared_ptr<Read>>>();
    for (const auto& entry : reads)
        if (entry.second->grant.user == user) affected->push_back(entry.second);
    if (confirmed) {
        for (auto& read : *affected) read->cancel();
        return;
    }
    // 未知提交不当作禁用成功；新快照复核。只处理通知时已有的读取资格。
    auto disabled = std::make_shared<bool>(false);
    auto self = shared_from_this();
    ++backgrounds;
    meta(
        [user, disabled](auto& r) -> Result<void> {
            auto opened = r.metadata->beginRead();
            if (!opened) return opened.error();
            auto found = opened.value()->users().find(user);
            if (!found) return found.error();
            *disabled = !found.value() || !found.value()->enabled;
            return {};
        },
        [self, affected, disabled](auto result) {
            if (result && *disabled)
                for (auto& read : *affected) read->cancel();
            --self->backgrounds;
            self->finish();
        });
}
namespace {
/// 请求端只持有读取入口，取消后的关闭工作仍由共享状态跟踪。
template <class State>
class ReadStream final : public DownloadStream {
    std::shared_ptr<State> state_;

public:
    explicit ReadStream(std::shared_ptr<State> s) : state_(std::move(s)) {}
    ~ReadStream() override { state_->cancel(); }
    void cancel() noexcept override { state_->cancel(); }
    void setCancellationCallback(std::function<void()> cb) override {
        state_->owner->loop.assertInLoopThread();
        if (state_->cancelled) {
            if (cb) cb();
            return;
        }
        state_->onCancelled = std::move(cb);
    }
    /// 按写端实际接纳的字节推进消费状态，部分写入不能算作整块完成。
    void consumed(std::size_t bytes) noexcept override {
        auto& s = *state_;
        s.owner->loop.assertInLoopThread();
        if (bytes > s.pendingBytes) {
            s.cancel();
            return;
        }
        s.pendingBytes -= bytes;
        if (bytes) s.progress = std::chrono::steady_clock::now();
    }
    /// 在指定范围内异步填充一个数据块，读取结果交回所属循环。
    TaskSubmission pull(UploadOffset offset, std::size_t count, OwnedTransferBlock& block,
                        Completion<OwnedTransferBlock> cb) override {
        auto s = state_;
        s->owner->loop.assertInLoopThread();
        if (s->cancelled || s->retired || s->closing) return SubmitError::Stopping;
        if (s->inFlight || s->pendingBytes) return SubmitError::QueueFull;
        const auto length = s->grant.descriptor.blob.size.value();
        if (!cb || !block || !count || count > kTransferBlockBytes || offset.value() > length ||
            count > static_cast<std::uint64_t>(length - offset.value()))
            return SubmitError::InternalError;
        auto held = std::make_shared<OwnedTransferBlock>();
        auto submitted = s->owner->template command<OwnedTransferBlock>(
            std::move(cb),
            [s, held, offset, count](auto done) {
                if (s->cancelled) {
                    s->inFlight = false;
                    s->close();
                    done(ErrorCode::Retryable);
                    return;
                }
                s->owner->io(
                    [s, held, offset, count](auto& fs) { return status(fs.read(*s->file, offset, count, **held)); },
                    [s, held, count, done](auto result) mutable {
                        s->inFlight = false;
                        if (!result || s->cancelled) {
                            s->cancel();
                            done(result ? Error{ ErrorCode::Retryable } : result.error());
                            return;
                        }
                        if ((*held)->size != count) {
                            s->cancel();
                            done(ErrorCode::IntegrityError);
                            return;
                        }
                        s->pendingBytes = count;
                        s->progress = std::chrono::steady_clock::now();
                        done(std::move(*held));
                    });
            },
            [s] {
                s->inFlight = false;
                s->cancel();
            });
        if (std::holds_alternative<AcceptedTask>(submitted)) {
            s->inFlight = true;
            *held = std::move(block);
        }
        return submitted;
    }
};
}  // namespace
bool UploadExecutor::blobPinned(BlobId id) const {
    impl_->loop.assertInLoopThread();
    return impl_->access.pinned(id);
}
BlobAccessRegistry& UploadExecutor::blobAccess() {
    impl_->loop.assertInLoopThread();
    return impl_->access;
}
TaskSubmission UploadExecutor::submit(RequestContext context, OpenDownloadCommand command,
                                      Completion<OpenedDownload> cb) {
    impl_->loop.assertInLoopThread();
    try {
        auto authorize = [context, command, cfg = impl_->settings](MetadataWorkerResources& r) -> Result<DownloadGrant> {
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store) return ErrorCode::InternalError;
            return prepareDownload(*store, *r.clock, context, command.id, cfg);
        };
        return impl_->open(command.metadataOnly, command.purpose, std::move(authorize), std::move(cb));
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}
TaskSubmission UploadExecutor::submit(VisitorContext ctx, OpenSharedDownload cmd, Completion<OpenedDownload> cb) {
    impl_->loop.assertInLoopThread();
    try {
        auto request = std::make_shared<OpenSharedDownload>(std::move(cmd));
        auto authorize = [ctx, request, cfg = impl_->settings](MetadataWorkerResources& r) -> Result<DownloadGrant> {
            auto* store = dynamic_cast<TransferMetadataStore*>(r.metadata.get());
            if (!store || !r.identity || !r.identity->shares) return ErrorCode::InternalError;
            VisitorService visitors(*store, *r.clock, *r.identity->shares, r.identity->visits, r.identity->sharing);
            return prepareSharedDownload(*store, *r.clock, visitors, ctx, *request, cfg, r.identity->sharing);
        };
        return impl_->open(request->metadataOnly, request->purpose, std::move(authorize), std::move(cb));
    } catch (const std::bad_alloc&) {
        return SubmitError::InternalError;
    }
}
TaskSubmission UploadExecutor::Impl::open(bool metadataOnly, ContentPurpose purpose, Authorize authorize, Completion<OpenedDownload> cb) {
    auto s = shared_from_this();
    return s->command<OpenedDownload>(std::move(cb), [s, authorize, metadataOnly, purpose](auto done) {
        auto grant = std::make_shared<Result<DownloadGrant>>(ErrorCode::InternalError);
        s->meta(
            [grant, authorize](auto& r) -> Result<void> {
                *grant = authorize(r);
                return {};
            },
            [s, grant, authorize, metadataOnly, purpose, done](auto result) {
                if (!result) {
                    done(result.error());
                    return;
                }
                if (!*grant) {
                    done(grant->error());
                    return;
                }
                if (s->stopping || s->nextRead == UINT64_MAX) {
                    done(ErrorCode::Retryable);
                    return;
                }
                if (!metadataOnly && s->readSlots >= static_cast<std::size_t>(s->settings.instanceDownloads.value())) {
                    done(ErrorCode::Retryable);
                    return;
                }
                std::size_t user = s->userReads(grant->value().user);
                if (!metadataOnly && user >= static_cast<std::size_t>(grant->value().policy.downloads.value())) {
                    done(ErrorCode::DownloadConcurrencyLimitReached);
                    return;
                }
                auto lease = s->access.tryAcquireRead(grant->value().descriptor.blob.id);
                if (!lease) {
                    done(ErrorCode::Retryable);
                    return;
                }
                auto read = std::make_shared<Impl::Read>(s, grant->value(), s->nextRead++, !metadataOnly);
                if (read->slot) read->rate = s->streamBudget(read->grant.user, read->grant.policy.rates.download, false);
                read->lease = std::move(lease);
                s->reads.emplace(read->id, read);  // pin在磁盘open前取得，close退休后释放。
                if (read->slot) ++s->readSlots;
                // 取得读资格后再复核同一访问者和对象。此后撤销只阻止新的请求。
                auto revalidate = [read, authorize](auto& r) -> Result<void> {
                    auto current = authorize(r);
                    if (!current) return current.error();
                    if (current.value().user != read->grant.user) return ErrorCode::Unauthenticated;
                    if (current.value().descriptor.blob.id != read->grant.descriptor.blob.id) return ErrorCode::Conflict;
                    read->grant.descriptor = std::move(current.value().descriptor);
                    return {};
                };
                s->meta(std::move(revalidate),
                        [s, read, metadataOnly, purpose, done](auto checked) {
                            if (!checked || read->cancelled || s->stopping) {
                                read->inFlight = false;
                                read->close([done, checked] { done(checked ? Error{ ErrorCode::Retryable } : checked.error()); });
                                return;
                            }
                            s->io(
                                [read, purpose](auto& fs) -> Result<void> {
                                    auto opened = unwrap(fs.open(ObjectFile{ read->grant.descriptor.blob.id }, false));
                                    if (!opened)
                                        return opened.error().code == ErrorCode::NotFound ? Error{ ErrorCode::IntegrityError }
                                                                                          : opened.error();
                                    read->file = std::move(opened).value();
                                    auto stat = unwrap(fs.stat(*read->file));
                                    if (!stat) return stat.error();
                                    if (stat.value().size.value() != read->grant.descriptor.blob.size.value())
                                        return ErrorCode::IntegrityError;
                                    if (purpose == ContentPurpose::Preview) return read->probe(fs);
                                    return {};
                                },
                                [read, metadataOnly, done](auto opened) {
                                    read->inFlight = false;
                                    if (!opened || read->cancelled || read->owner->stopping) {
                                        read->cancelled = true;
                                        read->close(
                                            [done, opened] { done(opened ? Error{ ErrorCode::Retryable } : opened.error()); });
                                        return;
                                    }
                                    if (metadataOnly || std::holds_alternative<PreviewUnsupported>(read->presentation)) {
                                        read->close([read, done] {
                                            done(OpenedDownload{ read->grant.descriptor, {}, {}, read->presentation });
                                        });
                                        return;
                                    }
                                    auto weak = std::weak_ptr<Impl::Read>(read);
                                    watchProgress<Impl::Read>(read->owner->loop, weak, [weak] {
                            if (auto r = weak.lock()) r->cancel(); }, [](const auto& r) { return r.rate->waiting(); });
                                    done(OpenedDownload{ read->grant.descriptor, std::make_unique<ReadStream<Impl::Read>>(read), std::make_unique<RateAllowance>(read->rate), read->presentation });
                                });
                        });
            });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetUploadConcurrency cmd, Completion<UploadConcurrencyView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, SetUploadConcurrency cmd, Completion<UploadConcurrencyView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetUserRates cmd, Completion<UserRatesView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, SetUserRates cmd, Completion<UserRatesView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetRateDefaults cmd, Completion<RateDefaultsView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, SetRateDefaults cmd, Completion<RateDefaultsView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetMyUploadCapacity cmd, Completion<UploadCapacityView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetDownloadConcurrency cmd, Completion<DownloadConcurrencyView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, SetDownloadConcurrency cmd, Completion<DownloadConcurrencyView> cb) {
    return impl_->policy(std::move(ctx), std::move(cmd), std::move(cb));
}
void UploadExecutor::recover(std::function<void(Result<void>)> cb) {
    impl_->loop.assertInLoopThread();
    impl_->recover(std::move(cb));
}
void UploadExecutor::notifyUserDisabled(UserId user, bool confirmed) {
    impl_->loop.assertInLoopThread();
    if (confirmed) {
        for (auto& [id, patch] : impl_->patches)
            if (patch->patch.upload.userId == user) patch->cancel();
    }
    impl_->disableReads(user, confirmed);
    impl_->sweep();
}
void UploadExecutor::Impl::stop(std::function<void()> cb) {
    stopping = true;
    onStopped = std::move(cb);
    auto activeReads = reads;
    for (auto& entry : activeReads) entry.second->cancel();
    auto active = patches;
    for (auto& entry : active) entry.second->cancel();
    finish();
}
UploadExecutor::UploadExecutor(muduox::net::EventLoop& l, MetadataExecutor& m, DiskExecutor& d, DiskSafetyPolicy s, TransferPolicySettings cfg, UploadSettings options)
    : impl_(std::make_shared<Impl>(l, m, d, s, cfg, options)) {}
UploadExecutor::~UploadExecutor() {
    if (impl_->commands || impl_->backgrounds || !impl_->patches.empty() || !impl_->reads.empty()) std::terminate();
}
void UploadExecutor::requestStop(std::function<void()> cb) {
    impl_->loop.assertInLoopThread();
    impl_->stop(std::move(cb));
}
bool UploadExecutor::stopped() const { return impl_->finished; }
TaskSubmission UploadExecutor::submit(RequestContext ctx, CreateUploadCommand cmd, Completion<UploadCreated> cb) {
    auto s = impl_;
    return s->command<UploadCreated>(std::move(cb), [s, ctx, cmd](auto done) {
        s->use<std::optional<Upload>>(
            [ctx, cmd](auto& service) { return service.findReplay(ctx, cmd); },
            [s, ctx, cmd, done](auto replay) {
                if (!replay) {
                    done(replay.error());
                    return;
                }
                if (replay.value()) {
                    const auto row = *replay.value();
                    s->clean(row);
                    // 已确认存在的操作不能因展示读取失败而宣称可安全重试。
                    s->use<UploadView>(
                        [ctx, row](auto& service) { return service.view(ctx, row.id); },
                        [done](auto view) {
                            if (!view)
                                done(ErrorCode::CommitOutcomeUnknown);
                            else
                                done(UploadCreated{ view.value(), view.value().state == UploadState::Creating
                                                                      ? UploadCreateDisposition::Creating
                                                                      : UploadCreateDisposition::Existing });
                        });
                    return;
                }
                auto capacity = std::make_shared<Result<DiskCapacity>>(ErrorCode::InternalError);
                s->io(
                    [capacity](auto& fs) -> Result<void> {
                        *capacity = unwrap(fs.capacity());
                        return {};
                    },
                    [s, ctx, cmd, done, capacity](auto sampled) {
                        if (!sampled || !*capacity) {
                            done(!sampled ? sampled.error() : capacity->error());
                            return;
                        }
                        auto margin = diskSafetyMargin(capacity->value().volume, s->safety);
                        if (!margin) {
                            done(margin.error());
                            return;
                        }
                        s->use<UploadCreation>(
                            [ctx, cmd, capacity, margin](auto& service) {
                                return service.create(ctx, cmd, capacity->value().free, margin.value());
                            },
                            [s, ctx, done](auto created) {
                                if (!created) {
                                    done(created.error());
                                    return;
                                }
                                auto u = created.value().upload;
                                auto respond = [s, ctx, done](Upload row, UploadCreateDisposition disposition) {
                                    s->use<UploadView>([ctx, row](auto& service) { return service.view(ctx, row.id); },
                                                       [done, disposition](auto view) {
                                                           if (!view)
                                                               done(ErrorCode::CommitOutcomeUnknown);
                                                           else
                                                               done(UploadCreated{ view.value(), disposition });
                                                       });
                                };
                                if (!created.value().inserted) {
                                    respond(u, u.state == UploadState::Creating ? UploadCreateDisposition::Creating
                                                                                : UploadCreateDisposition::Existing);
                                    return;
                                }
                                s->busy.emplace(u.id, true);
                                ++s->backgrounds;
                                s->io(
                                    [u](auto& fs) -> Result<void> {
                                        auto file = unwrap(fs.create(u.id));
                                        if (!file) return file.error();
                                        return {};
                                    },
                                    [s, u, respond, done](auto file) {
                                        if (!file) {
                                            if (file.error().code == ErrorCode::StorageFull ||
                                                file.error().code == ErrorCode::Retryable) {
                                                s->use<Upload>(
                                                    [u, file](auto& service) {
                                                        return service.terminate(
                                                            u.id, u.generation, UploadState::Failed,
                                                            file.error().code == ErrorCode::StorageFull
                                                                ? TransferFailure::StorageFull
                                                                : TransferFailure::TemporarilyUnavailable,
                                                            RequestId::parse(u.id.toString()).value());
                                                    },
                                                    [s, u, file, done](auto terminal) {
                                                        s->release(u.id);
                                                        if (terminal) s->clean(terminal.value());
                                                        done(file.error());
                                                    });
                                            } else {
                                                s->frozen.insert(u.id);
                                                s->release(u.id);
                                                done(file.error());
                                            }
                                            return;
                                        }
                                        s->use<Upload>(
                                            [u](auto& service) { return service.opened(u.id, u.generation); },
                                            [s, u, respond, done](auto opened) {
                                                s->release(u.id);
                                                if (!opened)
                                                    done(opened.error());
                                                else
                                                    respond(opened.value(), UploadCreateDisposition::Created);
                                            });
                                    });
                            });
                    });
            });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetUploadCommand cmd, Completion<UploadView> cb) {
    auto s = impl_;
    return s->command<UploadView>(std::move(cb), [s, ctx, cmd](auto done) {
        s->use<UploadView>([ctx, cmd](auto& service) { return service.get(ctx, cmd.id); },
                           [s, done](auto value) {
                               const bool terminal = value && isTerminal(value.value().state);
                               done(std::move(value));
                               if (terminal) s->sweep();
                           });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, CancelUploadCommand cmd, Completion<void> cb) {
    auto s = impl_;
    return s->command<void>(std::move(cb), [s, ctx, cmd](auto done) {
        s->use<Upload>([ctx, cmd](auto& service) { return service.cancel(ctx, cmd.id); },
                       [s, done](auto cancelled) {
                           if (!cancelled) {
                               done(cancelled.error());
                               return;
                           }
                           auto patch = s->patches.find(cancelled.value().id);
                           if (patch != s->patches.end()) patch->second->cancel();
                           s->clean(cancelled.value());
                           done({});
                       });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, CompleteUploadCommand cmd,
                                      Completion<UploadCompletionAccepted> cb) {
    auto s = impl_;
    return s->command<UploadCompletionAccepted>(std::move(cb), [s, ctx, cmd](auto done) {
        // 授权先于 busy 响应，避免暴露其他用户的上传。
        s->use<UploadView>(
            [ctx, cmd](auto& service) { return service.get(ctx, cmd.id); },
            [s, ctx, cmd, done](auto visible) {
                if (!visible) {
                    done(visible.error());
                    return;
                }
                const bool exclusive =
                    visible.value().state == UploadState::Open || visible.value().state == UploadState::Ready;
                if (s->frozen.count(cmd.id)) {
                    done(ErrorCode::Retryable);
                    return;
                }
                if (s->patches.count(cmd.id) || (exclusive && s->busy.count(cmd.id))) {
                    done(ErrorCode::UploadBusy);
                    return;
                }
                if (exclusive) {
                    s->busy.emplace(cmd.id, true);
                    ++s->backgrounds;
                }
                s->use<Upload>([ctx, cmd](auto& service) { return service.acceptComplete(ctx, cmd); },
                               [s, ctx, cmd, done, exclusive](auto accepted) {
                                   if (exclusive) s->release(cmd.id);
                                   if (!accepted) {
                                       done(accepted.error());
                                       return;
                                   }
                                   auto row = accepted.value();
                                   s->advance(row, ctx.requestId);
                                   s->use<UploadView>(
                                       [ctx, row](auto& service) { return service.view(ctx, row.id); },
                                       [done](auto view) {
                                           if (!view)
                                               done(ErrorCode::CommitOutcomeUnknown);
                                           else
                                               done(UploadCompletionAccepted{
                                                   view.value(), view.value().state == UploadState::Completed
                                                                     ? UploadCompleteDisposition::Completed
                                                                     : UploadCompleteDisposition::Accepted });
                                       });
                               });
            });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, PreparePatchCommand cmd, Completion<PatchPreparation> cb) {
    auto s = impl_;
    return s->command<PatchPreparation>(std::move(cb), [s, ctx, cmd](auto done) {
        s->use<UploadPatch>(
            [ctx, cmd](auto& service) { return service.preparePatch(ctx, cmd); },
            [s, ctx, cmd, done](auto prepared) {
                if (!prepared) {
                    if (prepared.error().code == ErrorCode::UploadOffsetMismatch)
                        s->use<UploadView>([ctx, cmd](auto& service) { return service.get(ctx, cmd.id); },
                                           [done](auto view) {
                                               if (!view)
                                                   done(view.error());
                                               else
                                                   done(PatchPreparation{ PatchOffsetConflict{ view.value().offset } });
                                           });
                    else
                        done(prepared.error());
                    return;
                }
                if (s->stopping) {
                    done(ErrorCode::Retryable);
                    return;
                }
                if (s->frozen.count(cmd.id)) {
                    done(ErrorCode::Retryable);
                    return;
                }
                if (s->busy.count(cmd.id)) {
                    done(ErrorCode::UploadBusy);
                    return;
                }
                std::size_t user = 0;
                for (const auto& p : s->patches)
                    if (p.second->patch.upload.userId == prepared.value().upload.userId) ++user;
                if (user >= static_cast<std::size_t>(prepared.value().policy.uploads.value())) {
                    done(ErrorCode::UploadConcurrencyLimitReached);
                    return;
                }
                if (s->patches.size() >= static_cast<std::size_t>(s->settings.instanceMax.value())) {
                    done(ErrorCode::Retryable);
                    return;
                }
                auto patch = std::make_shared<Impl::Patch>(s, ctx, prepared.value());
                patch->rate = s->streamBudget(prepared.value().upload.userId, prepared.value().policy.rates.upload, true);
                s->patches.emplace(cmd.id, patch);
                s->busy.emplace(cmd.id, true);
                patch->inFlight = true;
                s->io(
                    [patch](auto& fs) -> Result<void> {
                        auto opened = unwrap(fs.open(TemporaryFile{ patch->patch.upload.id }, true));
                        if (!opened) return opened.error();
                        patch->file = std::move(opened).value();
                        auto size = unwrap(fs.stat(*patch->file));
                        if (!size) return size.error();
                        if (size.value().size.value() != patch->written.value()) return ErrorCode::IntegrityError;
                        return {};
                    },
                    [patch, done](auto opened) {
                        patch->inFlight = false;
                        if (!opened || patch->cancelled) {
                            patch->owner->io(
                                [patch](auto&) -> Result<void> {
                                    patch->file.reset();
                                    return {};
                                },
                                [patch, done, opened](auto) {
                                    patch->retire();
                                    done(opened ? Error{ ErrorCode::Retryable } : opened.error());
                                },
                                true);
                            return;
                        }
                        patch->watch();
                        done(PatchPreparation{ PreparedPatch{ patch->written, patch->patch.upload.generation,
                                                              std::make_unique<Stream<Impl::Patch>>(patch), std::make_unique<RateAllowance>(patch->rate) } });
                    });
            });
    });
}
RuntimeUsage UploadExecutor::usage() const { return impl_->usage(); }

TaskSubmission UploadExecutor::overview(RequestContext ctx, InstanceTransferLimits limits, Completion<AdminOverview> cb) {
    auto s = impl_;
    return s->command<AdminOverview>(std::move(cb), [s, ctx, limits](auto done) {
        auto value = std::make_shared<Result<AdminOverview>>(ErrorCode::InternalError);
        auto query = [ctx, limits, value, cfg = s->settings](auto& r) -> Result<void> {
            if (!r.identity) return ErrorCode::InternalError;
            AdminResourceService service(*r.metadata, *r.clock, limits);
            *value = service.overview(ctx, cfg, r.identity->sharing);
            return {};
        };
        s->meta(std::move(query),
                [s, value, done](auto status) {
                    if (!status) return done(status.error());
                    if (!*value) return done(value->error());
                    // 快照已释放，每次采样只接收值，不把数据库资源交给磁盘线程。
                    value->value().runtime = s->usage();
                    s->sampleStorage(value->value().storage, [value, done](Result<StorageView> storage) {
                        if (!storage) return done(storage.error());
                        value->value().storage = storage.value();
                        done(std::move(*value));
                    });
                });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, GetStorageCommand, Completion<StorageView> cb) {
    auto s = impl_;
    return s->command<StorageView>(std::move(cb), [s, ctx](auto done) {
        s->use<StorageView>([ctx](auto& service) { return service.storage(ctx); },
                            [s, done](auto value) { s->sampleStorage(std::move(value), done); });
    });
}
TaskSubmission UploadExecutor::submit(RequestContext ctx, SetStorageBudgetCommand cmd, Completion<StorageView> cb) {
    auto s = impl_;
    return s->command<StorageView>(std::move(cb), [s, ctx, cmd](auto done) {
        s->use<StorageView>([ctx, cmd](auto& service) { return service.setBudget(ctx, cmd); },
                            [s, done](auto value) { s->sampleStorage(std::move(value), done); });
    });
}
}  // namespace anof::runtime
