// 按空间或所属账户查找空间，列举主体可访问的范围并登记新空间。

#pragma once

#include <anof/core/Result.h>
#include <anof/domain/drive/Space.h>

#include <vector>

namespace anof {
/// 定位空间及其归属，供访问控制和目录操作共用。
class SpaceReader {
public:
    virtual ~SpaceReader() = default;

    /// 按空间标识查找，结果不代表请求者拥有访问权限。
    virtual Result<std::optional<Space>> find(SpaceId) = 0;

    /// 仅查给定用户的私有空间，无匹配返回 nullopt；本方法不执行授权。
    /// 应用确认用户存在后，必需私有空间缺失应报告 IntegrityError。
    virtual Result<std::optional<Space>> findPrivate(UserId) = 0;

    /// 最多本人私有及公共两项；缺失必需空间为 IntegrityError。
    virtual Result<std::vector<Space>> listAccessible(UserId) = 0;
};

/// 在账户或实例引导事务中登记空间。
class SpaceRepository : public SpaceReader {
public:
    /// 登记空间，根目录和初始额度由调用方在同一事务内建立。
    virtual Result<void> insert(const Space&) = 0;
};
}  // namespace anof
