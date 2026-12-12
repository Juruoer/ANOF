#pragma once

#include <anof/application/ports/UploadRepository.h>

namespace anof {
struct UserUploadCounts {
    std::uint64_t active;
    std::uint64_t records;
};

// Capabilities of the UploadReader / UploadRepository borrowed from the current transaction.
// Active and CleanupPending use UploadReader::scan with independent UploadPosition cursors.
class UploadCapacityReader {
public:
    virtual ~UploadCapacityReader() = default;
    virtual Result<UserUploadCounts> userCounts(UserId) = 0;
};
class UploadCapacityRepository : public UploadCapacityReader {
public:
    // New registration only. On failure caller rolls back reservations in the same transaction.
    // Skip disabled thresholds; full thresholds report the four domain error codes in priority order.
    virtual Result<void> insertWithLimits(const Upload&, const UploadCapacityLimits&) = 0;
    // Remove at most limit eligible rows in (forgetAfter, id) order, optionally restricted to user.
    // Caller owns the short transaction and commits it before retrying registration.
    virtual Result<std::size_t> pruneExpiredHistory(UtcTime now, PageSize limit, std::optional<UserId>) = 0;
    // Same transaction as account disable; mark all active rows without materializing a list of IDs.
    virtual Result<void> markUserCancellation(UserId) = 0;
};
}  // namespace anof
