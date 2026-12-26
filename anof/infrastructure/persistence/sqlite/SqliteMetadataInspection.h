#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MetadataInspection.h>
#include <anof/domain/drive/TreePolicy.h>
namespace anof::infrastructure::sqlite {
Result<std::unique_ptr<MetadataInspection>> makeSqliteMetadataInspection(const ContentProtection&);
Result<std::unique_ptr<MetadataInspection>> makeSqliteMetadataInspection(std::optional<QueryBudget> repairDigestBudget = std::nullopt);
}
