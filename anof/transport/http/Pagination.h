#pragma once
#include <anof/transport/http/JsonResponse.h>
namespace anof::http {
Result<UtcTime> parseUtcTimestamp(std::string_view);
}
