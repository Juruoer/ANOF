#pragma once

#include <anof/application/ports/TreeRepository.h>

namespace anof {
struct CopyNodeMapping {
    NodeId source;
    NodeId destination;
};
struct DirectoryCopyPlan {
    TreeSnapshot source;
    NodeCondition expected;
    SpaceId destinationSpace;
    NodeCondition destinationParent;
    std::string name;
    UserId creator;
    UtcTime observedAt;
    std::vector<CopyNodeMapping> mapping;  // Parent first, exactly one fresh destination per source.
};
Result<TreeSummary> validateDirectoryCopyPlan(const DirectoryCopyPlan&);

// Additional capability of a DriveTransaction. Caller charges quota/global nodes,
// rechecks the session and commits. Adapter verifies the complete bounded plan,
// writes nodes and Blob links, advances the parent once and records one copy audit.
class DirectoryCopyRepository {
public:
    virtual ~DirectoryCopyRepository() = default;
    virtual Result<NodeDetails> copyDirectory(const DirectoryCopyPlan&, RequestId) = 0;
};
}  // namespace anof
