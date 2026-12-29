// 描述一次浏览器请求的可信来源和响应 Cookie 决策。

#pragma once
#include <anof/application/ports/InstancePreparation.h>
#include <anof/transport/http/IdentityRequest.h>
#include <muduox/net/http/HttpRequest.h>
#include <muduox/net/http/HttpResponsePolicy.h>
namespace anof::http {
/// 用与签发时相同的名字和路径使浏览器会话失效。
inline constexpr std::string_view kClearSessionCookie =
    "__Host-anof_session=; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=0; Expires=Thu, 01 Jan 1970 00:00:00 GMT";
/// 选择器与响应策略共享的单次交换状态，登录模式在正文通过校验后才确定。
struct CookieResponseState {
    bool clear = false;
    CredentialMode loginMode = CredentialMode::Bearer;
};
/// 保存本次请求的限流来源、浏览器预检结果和共享的响应决策。
/// session 表示存在会话 Cookie，validSession 只表示格式正确。sameOrigin 要求写保护生效且来源匹配。
struct BrowserRequest {
    AuthenticationSource source;
    bool session = false;
    bool validSession = false;
    bool sameOrigin = false;
    std::shared_ptr<CookieResponseState> response;
};
/// 按实例配置检查请求来源和浏览器凭据，决定哪些请求可以进入路由处理。
/// 先用 inspect 取得每次交换独立的预检结果。注册和登录还须在解析正文后调用 anonymousMode。
/// responsePolicy 读取同一次交换的 Cookie 决策。对象保存配置副本，不保存客户端令牌。
class BrowserSecurity {
public:
    /// 检查并复制入口配置，可信代理或公开来源不合要求时抛出 invalid_argument。
    explicit BrowserSecurity(const InstanceConfiguration&);
    /// 同步核验代理、Host、凭据歧义和浏览器写保护。
    /// 成功仍需应用核验会话。
    Parsed<BrowserRequest> inspect(const muduox::net::HttpRequest&, const muduox::net::HttpRequestMetadata&) const;
    /// 注册或登录正文解析后，再按声明的凭据模式复核已有 Cookie 和同源证明。
    std::optional<ProtocolError> anonymousMode(CredentialMode, const BrowserRequest&) const;
    /// 创建响应头策略，提交时按共享状态决定是否设置过期的会话 Cookie。策略持有该状态。
    static muduox::net::HttpResponseHeaderPolicy responsePolicy(std::shared_ptr<CookieResponseState>);

    /// 判断此实例是否允许浏览器通过安全 Cookie 携带分享访问资格。
    bool shareCookiesEnabled() const noexcept { return web_; }

private:
    bool development_, web_;
    std::string origin_, authority_;
    std::vector<std::string> proxies_;
};
}  // namespace anof::http
