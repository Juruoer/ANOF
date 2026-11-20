#include <anof/application/browse/BrowseCommands.h>

namespace anof {
namespace {
bool validShape(const ListingBinding& b) {
    switch (b.scope) {
        case ListingScope::Children: return b.space && b.parent && !b.root && !b.search && !b.inviteAsOf;
        case ListingScope::Search: return b.space && !b.parent && !b.root && b.search && !b.inviteAsOf;
        case ListingScope::Trash: return b.space && !b.parent && !b.search && !b.inviteAsOf;
        case ListingScope::Users: case ListingScope::Uploads:
            return !b.space && !b.parent && !b.root && !b.search && !b.inviteAsOf;
        case ListingScope::Invites: return !b.space && !b.parent && !b.root && !b.search && b.inviteAsOf;
    }
    return false;
}
}  // namespace
Result<void> validateListingBinding(const ListingBinding& supplied, const ListingBinding& expected) {
    if (!validShape(supplied) || !validShape(expected) || supplied.instance != expected.instance ||
        supplied.user != expected.user || supplied.scope != expected.scope || supplied.space != expected.space ||
        supplied.parent != expected.parent || supplied.root != expected.root || supplied.inviteAsOf != expected.inviteAsOf ||
        supplied.search.has_value() != expected.search.has_value() ||
        (supplied.search && supplied.search->value() != expected.search->value())) return ErrorCode::InvalidArgument;
    return {};
}
}  // namespace anof
