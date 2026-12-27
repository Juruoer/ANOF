// 定义离线检查报告、修复动作证据和备份清单的共同数据约束。

#pragma once
#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/core/Page.h>
#include <anof/domain/drive/Blob.h>
#include <anof/domain/instance/InstanceFormat.h>
#include <anof/domain/transfer/Content.h>

#include <variant>

namespace anof {
/// 维护报告中用于定位资源的标识，不能作为文件路径。
using MaintenanceResourceId = Id<struct MaintenanceResourceIdTag>;

/// 区分一次计划的执行记录与计划本身。
using MaintenanceRunId = Id<struct MaintenanceRunIdTag>;

/// 关联检查生成的计划和之后提交的修复请求。
using MaintenancePlanId = Id<struct MaintenancePlanIdTag>;

/// 将修复证据绑定到计划中的具体动作。
using MaintenanceActionId = Id<struct MaintenanceActionIdTag>;

/// 追踪被移往隔离区的单个对象。
using QuarantineId = Id<struct QuarantineIdTag>;

/// 将备份产物与本次生成的清单关联。
using BackupId = Id<struct BackupIdTag>;
inline constexpr int kMaintenancePlanFormat = kContentPlanFormat, kMaintenanceReportFormat = kContentReportFormat,
                     kBackupFormat = kContentBackupFormat;
inline constexpr std::size_t kMaintenanceBlockBytes = 65536, kMaintenanceFindingBytes = 4096,
                             kMaintenanceFindingLimit = 10000, kMaintenanceReportBytes = 48 * 1024 * 1024,
                             kMaintenanceActionLimit = 10000, kMaintenancePlanBytes = 16 * 1024 * 1024,
                             kMaintenanceJsonDepth = 16, kBackupManifestBytes = 65536,
                             kBackupObjectLineBytes = 512, kBackupObjectLimit = 100000;

/// 记录动作在计划内的执行顺序，从零开始。
using MaintenanceActionIndex = Quantity<struct MaintenanceActionIndexTag, 0, 9999>;
inline constexpr std::int64_t kCompletedMaintenanceRetentionSeconds = 90 * 86400;

/// 按天指定审计记录保留期。
using AuditRetentionDays = Quantity<struct AuditRetentionDaysTag, 7, 3650>;

/// 限制一次裁剪涉及的审计记录数。
using AuditBatchSize = Quantity<struct AuditBatchSizeTag, 1, 1000>;

/// 定位检查发现的问题类别，供报告与计划生成共用。
enum class FindingCode {
    DatabaseCorrupt,
    ForeignKeyBroken,
    TreeInvalid,
    AccountingMismatch,
    UploadStateInconsistent,
    ObjectMissing,
    ObjectLengthMismatch,
    ObjectHashMismatch,
    OrphanObject,
    UnsafeEntry,
    QuarantinePresent,
    MaintenancePending,
    CheckLimitExceeded
};

/// 用于汇总问题影响程度，能否自动修复另行判断。
enum class FindingSeverity { Info,
                             Warning,
                             Error };

/// 区分完整检查的结论与未检查完的情况。
enum class MaintenanceReportStatus { Healthy,
                                     Findings,
                                     Incomplete };

/// 决定本轮检查要核实的内容范围。
enum class InspectionMode { Quick,
                            Full };

/// 说明问题所属的资源类别，决定如何解释资源标识。
enum class MaintenanceResource { Instance,
                                 Database,
                                 User,
                                 Space,
                                 Node,
                                 Blob,
                                 Upload,
                                 Quarantine,
                                 Run };

/// 不接受路径字符串；即使是孤儿文件，也只能使用合法的受检ID推导键。
using MaintenanceFileKey = std::variant<BlobId, UploadId, QuarantineId>;

/// 将受支持的文件键转换为维护使用的存储位置。
std::string maintenanceStorageKey(const MaintenanceFileKey&);

/// 保存一项检查发现及其定位信息，可修复标记不等于已经执行修复。
struct MaintenanceFinding {
    FindingCode code;
    FindingSeverity severity;
    MaintenanceResource resource;
    std::optional<MaintenanceResourceId> resourceId;  // 不能转用作文件路径。
    std::optional<MaintenanceFileKey> file;
    bool repairable = false;
};

/// 汇总检查结果，明细被截断和检查未完成是两个独立状态。
struct MaintenanceReport {
    ByteCount info, warnings, errors;
    bool complete = true;
    bool detailsTruncated = false;
    ContentBinding content{};

    /// 根据检查完成情况和已发现问题推导报告结论。
    MaintenanceReportStatus status() const noexcept;
};

/// 原始数据库/sidecar/config/format摘要与有序文件证据摘要分别绑定；绝非SQL文本。
struct MaintenanceFingerprint {
    Sha256 metadata;
    Sha256 inventory;
};

/// 依据重新核实的事实修正账目。
struct RecomputeAccounting {
    Sha256 provenLedger;
};

/// 仅移除权威确认点以外的数据，必须核对计划所依据的文件事实。
struct TruncateUnconfirmedTail {
    UploadId id;
    UploadGeneration generation;
    UploadOffset confirmed;
    FileEvidence before;
    std::optional<ContentCheckpoint> checkpoint{};
    std::optional<Sha256> versionDigest{};
    std::optional<FileEvidence> slotA{}, slotB{};
};

/// 从持久阶段继续处理未完成的上传。
struct ResumeUpload {
    UploadId id;
    UploadGeneration generation;
    Sha256 responsibility;
};

/// 继续已经进入删除状态的对象回收。
struct ResumeDeletingBlob {
    BlobId id;
    Revision revision;
    Sha256 responsibility;
};

/// 将无法对应到有效记录的文件保留在隔离区。
struct QuarantineOrphan {
    std::variant<BlobId, UploadId> source;
    QuarantineId destination;
    FileEvidence before;
    Sha256 sha256;
};

/// 保存异常证据并阻止继续提供该对象。
struct MarkBlobUnavailable {
    BlobId id;
    Revision revision;
    UnavailableEvidence evidence;
};

/// 重新检查已补回的数据，验证成功后才可恢复可用状态。
struct VerifyRestoredBlob {
    BlobId id;
    Revision revision;
    FileEvidence observed;
    Sha256 sha256;
};

/// 限定可执行的修复种类，每种动作只携带自身需要的参数。
using MaintenanceActionPayload = std::variant<RecomputeAccounting, TruncateUnconfirmedTail, ResumeUpload,
                                              ResumeDeletingBlob, QuarantineOrphan, MarkBlobUnavailable, VerifyRestoredBlob>;

/// 将稳定标识绑定到一个具体修复操作，供中断后核对。
struct MaintenanceAction {
    MaintenanceActionId id;
    MaintenanceActionPayload payload;
    Sha256 expectedPostcondition;  // 确定性编码的typed后置事实摘要，由执行器重新生成验证。
};

/// 绑定检查现场与有序动作，执行前须重新确认来源仍然匹配。
struct MaintenancePlan {
    MaintenancePlanId id;
    InstanceId instance;
    std::int64_t schemaVersion = kInstanceSchemaVersion, formatVersion = kInstanceFormatVersion;
    int planFormat = kMaintenancePlanFormat;
    MaintenanceFingerprint source;
    InspectionMode mode;
    MaintenanceReport inspection;
    std::vector<MaintenanceAction> actions;
    // 排除计划允许变化的行/文件后的现场摘要，用于重入检测无关修改。
    std::optional<MaintenanceFingerprint> continuation = {};
};

/// 核对计划中的内容绑定和动作证据是否与存储格式相符。
Result<void> validateContentPlan(const MaintenancePlan&);

/// 执行前校验计划自身的一致性，仍须另行核对当前实例。
Result<void> validateMaintenancePlan(const MaintenancePlan&);

/// 指出动作已经持久化到哪个阶段，决定恢复时需复核哪些证据。
enum class MaintenanceActionState { Prepared,
                                    Applied,
                                    Verified };

/// 进程内可信适配器返回的事实，不是用户plan/JSON输入，也不是密码学能力令牌。
struct MaintenanceEvidenceBinding {
    InstanceId instance;
    MaintenanceRunId run;
    MaintenancePlanId plan;
    Sha256 planDigest;
    MaintenanceActionId action;
    Revision actionRevision;
};

/// 保存指定文件在观察时的身份和可选摘要，确认缺失与读取失败不同。
struct MaintenanceFileFact {
    MaintenanceFileKey key;
    std::optional<FileEvidence> file;  // null表示安全父目录下确认缺失，不代表读取失败。
    std::optional<Sha256> sha256;
};

/// 说明动作结果的证据来源，供恢复时判断可依赖的事实。
enum class MaintenanceEvidenceQuality { Observed,
                                        Durable,
                                        Unknown };

/// 将执行结果绑定到运行、计划和动作，不能跨动作复用。
struct MaintenanceActionEvidence {
    MaintenanceEvidenceBinding binding;
    MaintenanceEvidenceQuality quality;
    std::vector<MaintenanceFileFact> files;  // <=2，所有动作的局部文件事实；不是完整实例清单。
    Sha256 postcondition;
};

/// 仅检查绑定与结构；具体动作的预期文件/长度/hash/元数据事实由适配器复验。
Result<void> validateMaintenanceEvidence(const MaintenanceEvidenceBinding&, const MaintenanceAction&,
                                         const MaintenanceActionEvidence&);

/// 保留动作顺序、当前阶段与结果证据，供恢复时逐项复核。
struct MaintenanceActionRecord {
    MaintenanceActionIndex index;
    MaintenanceAction action;
    MaintenanceActionState state;
    std::optional<MaintenanceActionEvidence> resultEvidence;
    UtcTime createdAt, updatedAt;
    Revision revision;
};

/// 记录一次计划执行的归属与整体完成情况。
struct MaintenanceRun {
    MaintenanceRunId id;
    MaintenancePlanId plan;
    InstanceId instance;
    Sha256 planDigest;
    UtcTime createdAt, updatedAt;
    bool completed = false;
    Revision revision;
};

/// 区分已登记的隔离意图和之后确认的文件状态。
enum class QuarantineState { Prepared,
                             Held };

/// 关联隔离对象与触发隔离的修复计划和动作。
struct QuarantineEntry {
    QuarantineId id;
    std::variant<BlobId, UploadId> source;
    FileEvidence evidence;
    Sha256 sha256;
    ByteCount chargedBytes;
    QuarantineState state;
    MaintenancePlanId plan;
    MaintenanceActionId action;
    UtcTime createdAt, updatedAt;
    Revision revision;
};

/// 核对隔离状态与已记录的文件事实。
Result<void> validateQuarantineEntry(const QuarantineEntry&);

/// 按动作阶段检查是否具备相应的结果证据。
Result<void> validateMaintenanceActionRecord(const MaintenanceActionRecord&);

/// 校验备份文件时同时比较长度和摘要。
struct BackupFileDigest {
    ByteCount size;
    Sha256 sha256;
};

/// 汇总对象索引文件自身的摘要及索引中的对象数量和字节数。
struct BackupObjectIndex {
    BackupFileDigest file;
    NodeCount count;
    ByteCount totalBytes;
};

/// 明确本次没有进入备份的项目，避免把主动排除当成备份缺失。
struct BackupExclusions {
    NodeCount quarantineObjects;
    ByteCount quarantineBytes;
    NodeCount unreferencedObjects;
    ByteCount unreferencedBytes;
    NodeCount uploads;
};

/// 记录备份来源、格式、各产物摘要及排除项，恢复前须与实际文件核对。
struct BackupManifest {
    int backupFormat = kBackupFormat;
    std::string backend = "sqlite";
    std::string applicationVersion;
    std::int64_t schemaVersion = kInstanceSchemaVersion, formatVersion = kInstanceFormatVersion;
    BackupId id;
    InstanceId instance;
    UtcTime createdAt;
    BackupFileDigest database, configuration;
    BackupObjectIndex objects;
    BackupExclusions exclusions;
    ContentBinding content{};
    ByteCount physicalBytes{}, versionBytes{};
};

/// 核对内容格式与清单内物理用量和版本数据。
Result<void> validateContentManifest(const BackupManifest&);

/// 检查清单的格式和计量约束，不代替逐文件验证。
Result<void> validateBackupManifest(const BackupManifest&);

/// 分页索引验证持有常量内存；调用方还必须校验编码、字节摘要及最终文件集合。
class BackupIndexValidator {
public:
    /// 按对象标识递增顺序累加数量和字节，拒绝重复或逆序项。
    Result<void> append(const Blob&);

    /// 将已遍历的索引总数和字节数与清单核对。
    Result<void> finish(const BackupObjectIndex&) const;

private:
    std::optional<BlobId> last_;
    NodeCount count_;
    ByteCount bytes_;
};
}  // namespace anof
