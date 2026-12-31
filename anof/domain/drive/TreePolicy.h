// 定义有界子树的读取范围、汇总结果和整树操作需要满足的条件。

#pragma once
#include <anof/domain/drive/Space.h>
#include <anof/domain/drive/Trash.h>
#include <anof/domain/identity/Principal.h>
#include <anof/domain/transfer/TransferValues.h>

#include <chrono>
#include <map>
#include <optional>
namespace anof {
inline constexpr std::size_t kTreeOperationLimit = 1000;
// 多读一项才能区分恰好达到上限和结果被截断，后者不能用于整树写操作。
inline constexpr std::size_t kTreeReadLimit = kTreeOperationLimit + 1;
inline constexpr std::size_t kSearchCandidateLimit = 100000;

/// 同时限制查询时长、指令数和候选项数量。
struct QueryBudget {
    std::chrono::milliseconds elapsed{ 100 };
    std::uint64_t instructions = 10000000;
    std::size_t candidates = kSearchCandidateLimit;
    // 仅批量复制收紧活动树的业务上限。与查询资源耗尽分开，不能返回截短的成功结果。
    std::optional<std::size_t> activeTreeLimit{};
};

/// 检查查询预算能否用于有界检索。
Result<void> validateQueryBudget(const QueryBudget&);

/// 已校验的搜索文本，供查询与游标绑定共用。
class SearchText {
public:
    /// 校验搜索输入并保存独立副本。
    static Result<SearchText> parse(std::string_view);
    const std::string& value() const noexcept { return value_; }

private:
    explicit SearchText(std::string value) : value_(std::move(value)) {}
    std::string value_;
};

/// 描述子树中的一个节点及其可能持有的对象引用。
struct TreeMember {
    NodeDetails node;
    std::optional<BlobId> blobId;
};

/// 一次读取的根与成员集合，后续检查须基于同一快照。
struct TreeSnapshot {
    NodeId root;
    std::vector<TreeMember> members;
};

/// 汇总整棵子树的用量、创建人分布、高度与最近变更时间，供复制、移动和清理前检查。
/// 同一份内容被多个节点引用时，每个节点都计逻辑用量。按创建人分组用于结算公共贡献。
struct TreeSummary {
    QuotaDelta total;
    std::map<UserId, QuotaDelta> byCreator;
    std::optional<UserId> soleCreator;
    std::size_t height;
    UtcTime latestEvent;
};

/// 输入完整有界树；重复ID、断链、跨空间、环、文件有孩子均为完整性错误。
Result<TreeSummary> summarizeTree(const TreeSnapshot&);

/// 按当前身份和空间归属检查修改整棵子树的权限。
Result<void> requireTreeMutation(const Principal&, const Space&, const TreeSnapshot&);

/// 核对目标路径与源树的关系，防止循环或超出深度限制。
Result<void> validateTreeDestination(const TreeSnapshot&, const DirectoryPath&);
}  // namespace anof
