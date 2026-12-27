// 为注销列表契约准备可重复分页的数据。

#pragma once

#include <anof/application/ports/DeletionListingStore.h>

namespace anof::testing {
/// 存在三个任务。processing 与 blocked 受理时间相同且 ID 升序，completed 受理更早。
/// blocked 原因为 IntegrityError；completed 的原登录名已由另一在册成员使用。
struct DeletionListingFixture {
    std::unique_ptr<DeletionListingStore> store;
    Principal administrator;
    Principal ordinaryMember;
    UserId processing;
    UserId blocked;
    UserId completed;
    LoginName processingLogin;
    LoginName blockedLogin;
};

/// 创建包含并列排序项和历史身份的注销列表场景。
DeletionListingFixture makeDeletionListingFixture();
}  // namespace anof::testing
