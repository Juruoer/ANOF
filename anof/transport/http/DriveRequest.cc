#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/transport/http/DriveRequest.h>
#include <anof/transport/http/internal/FlatJson.h>
namespace anof::http {
Parsed<DriveCondition> parseDriveCondition(const muduox::net::HttpHeaders& headers) {
    using Status = muduox::net::HttpHeaders::SingleStatus;
    auto field = headers.getSingle("If-Match");
    if (field.status == Status::Missing) return ProtocolError::PreconditionRequired;
    if (field.status != Status::Unique) return ProtocolError::InvalidArgument;
    auto tag = field.value;
    while (!tag.empty() && (tag.front() == ' ' || tag.front() == '\t')) tag.remove_prefix(1);
    while (!tag.empty() && (tag.back() == ' ' || tag.back() == '\t')) tag.remove_suffix(1);
    return parseDriveTag(tag);
}
Parsed<DriveCondition> parseDriveTag(std::string_view tag) {
    if (tag.size() < 2 || tag.front() != '"' || tag.back() != '"') return ProtocolError::InvalidArgument;
    tag.remove_prefix(1);
    tag.remove_suffix(1);
    const bool node = tag.substr(0, 5) == "node-";
    if (!node && tag.substr(0, 6) != "trash-") return ProtocolError::InvalidArgument;
    tag.remove_prefix(node ? 5 : 6);
    if (tag.size() < 38 || tag[36] != '-') return ProtocolError::InvalidArgument;
    auto revision = parseTransferDecimal(tag.substr(37));
    if (!revision || revision.value().value() == 0) return ProtocolError::InvalidArgument;
    const auto version = Revision::from(revision.value().value()).value();
    const auto raw = tag.substr(0, 36);
    // 按标签自身种类构造，不比较路由、ID或版本；权限与业务条件必须在同一任务中判断。
    if (node) {
        auto id = NodeId::parse(raw);
        if (!id || id.value().toString() != raw) return ProtocolError::InvalidArgument;
        return DriveCondition{ NodeCondition{ id.value(), version } };
    }
    auto id = TrashId::parse(raw);
    if (!id || id.value().toString() != raw) return ProtocolError::InvalidArgument;
    return DriveCondition{ TrashCondition{ id.value(), version } };
}
Parsed<UpdateNodeCommand> parseUpdateNode(std::string_view body, NodeId id, DriveCondition condition) {
    internal::FlatJson json{ { "parent_id", internal::FieldType::Text, false }, { "name", internal::FieldType::Text, false } };
    if (auto error = json.parse(body)) return *error;
    if (!json[0].seen && !json[1].seen) return ProtocolError::InvalidArgument;
    UpdateNodeCommand command{ id, std::move(condition), {}, {} };
    if (json[0].seen) {
        auto parent = NodeId::parse(json[0].text);
        if (!parent) return ProtocolError::InvalidArgument;
        command.parent = parent.value();
    }
    if (json[1].seen) {
        if (!validateDirectoryName(json[1].text)) return ProtocolError::InvalidName;
        command.name = json[1].text;
    }
    return command;
}
Parsed<CopyFileCommand> parseCopyFile(std::string_view body, NodeId id, DriveCondition condition) {
    internal::FlatJson json{ { "space_id" }, { "parent_id" }, { "name" } };
    if (auto error = json.parse(body)) return *error;
    auto space = SpaceId::parse(json[0].text);
    auto parent = NodeId::parse(json[1].text);
    if (!space || !parent) return ProtocolError::InvalidArgument;
    if (!validateDirectoryName(json[2].text)) return ProtocolError::InvalidName;
    return CopyFileCommand{ id, std::move(condition), space.value(), parent.value(), json[2].text };
}
}  // namespace anof::http
