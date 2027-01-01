// 服务装配时提供的公开能力。处理请求时按值读取，不查询元数据或访问配置文件。
#pragma once

namespace anof {
/// 仅描述已接入的服务功能，不能用来判断访问者权限。API 主版本由 HTTP 接口定义。
struct ServerInfo {
    bool sharing = false;
    bool shareSave = false;
    bool preview = false;
    bool previewUtf16 = false;
    bool previewQuickTime = false;
    bool sessionManagement = false;
    bool cookieLogin = false;
    bool securityEvents = false;
    bool adminAuditEvents = false;
    bool storageStatistics = false;
};
}  // namespace anof
