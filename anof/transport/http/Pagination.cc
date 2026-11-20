#include <anof/transport/http/Pagination.h>

#include <ctime>
namespace anof::http {
Result<UtcTime> parseUtcTimestamp(std::string_view text) {
    if (text.size() != 27 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' || text[16] != ':' || text[19] != '.' || text[26] != 'Z') return ErrorCode::InvalidArgument;
    auto number = [&](std::size_t offset, std::size_t count) {
        int result = 0;
        for (std::size_t i = offset; i < offset + count; ++i) {
            if (text[i] < '0' || text[i] > '9') return -1;
            result = result * 10 + (text[i] - '0');
        }
        return result;
    };
    const int year = number(0, 4), month = number(5, 2), day = number(8, 2);
    const int hour = number(11, 2), minute = number(14, 2), second = number(17, 2), micros = number(20, 6);
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59 || micros < 0) return ErrorCode::InvalidArgument;
    std::tm utc{};
    utc.tm_year = year - 1900;
    utc.tm_mon = month - 1;
    utc.tm_mday = day;
    utc.tm_hour = hour;
    utc.tm_min = minute;
    utc.tm_sec = second;
    const auto seconds = ::timegm(&utc);
    // 年份已限定为四位；归一化后严格回比以拒绝 2 月 30 日等日期。
    const auto value = UtcTime(std::chrono::microseconds(static_cast<std::int64_t>(seconds) * 1000000 + micros));
    const auto canonical = formatUtcTimestamp(value);
    if (!canonical || canonical.value() != text) return ErrorCode::InvalidArgument;
    return value;
}
}  // namespace anof::http
