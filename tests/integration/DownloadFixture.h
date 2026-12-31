// 为下载测试准备真实对象和访问凭证。

#pragma once
#include <tests/integration/HttpInstanceFixture.h>
namespace {
/// 将测试令牌按生产方式摘要，供直接调用下载端口时使用。
inline RequestContext context(const std::string& token) {
    auto codec = crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(token);
    BOOST_REQUIRE(digest);
    return { { digest.value(), CredentialMode::Bearer }, RequestId::parse("10000000-0000-4000-8000-000000000001").value() };
}

/// 在当前账户的私有根目录发布指定的原始字节，返回上传结果。
inline Json publishBytes(Fixture& f, const std::string& token, const std::string& bytes) {
    const auto spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, token);
    Json space;
    for (const auto& item : spaces["items"])
        if (item["kind"] == "private") space = item;
    auto upload = f.call("POST", "/api/v1/uploads", 201,
                         { { "client_upload_id", "10000000-0000-4000-8000-000000000001" },
                           { "space_id", space["id"] },
                           { "parent_id", space["root_node_id"] },
                           { "name", "payload" },
                           { "length", std::to_string(bytes.size()) } },
                         token);
    const auto url = "/api/v1/uploads/" + upload["id"].get<std::string>();
    if (!bytes.empty()) {
        const auto result = f.exchange("PATCH " + url + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nAuthorization: Bearer " + token +
                                       "\r\nContent-Type: application/offset+octet-stream\r\nContent-Length: " + std::to_string(bytes.size()) + "\r\nUpload-Offset: 0\r\n\r\n" + bytes);
        BOOST_REQUIRE(result.find("HTTP/1.1 204 ") == 0);
    }
    f.call("POST", url + "/complete", 202, Json::object(), token);
    for (unsigned i = 0; i < 200; ++i) {
        upload = f.call("GET", url, 200, nullptr, token);
        if (upload["state"] == "COMPLETED") return upload;
    }
    throw std::runtime_error("publish incomplete");
}
Json publish(Fixture& f, const std::string& token, bool empty = false) {
    return publishBytes(f, token, empty ? "" : "abc");
}
NodeId node(const Json& upload) { return NodeId::parse(upload["result_node_id"].get<std::string>()).value(); }
}  // namespace
