#pragma once

#include <string>

namespace anof::infrastructure::sqlite {
// 仅用于没有经过实例引导的仓储夹具。
inline constexpr char plainSettings[] =
    "INSERT INTO instance_settings VALUES(1,'12345678-1234-4234-8234-123456789abc','12345678-1234-4234-8234-123456789ab1',0,10000,0,1,0,1,1);"
    "INSERT INTO content_binding VALUES(1,0,NULL);";

inline constexpr char plainBlobOwners[] =
    "INSERT INTO contents(id,format,length,confirmed,slot,seal,blob_id,reserved) "
    "SELECT content_id,0,size,size,0,sha256,id,size FROM blobs WHERE NOT EXISTS(SELECT 1 FROM contents WHERE blob_id=blobs.id);";
inline constexpr char plainUploadOwners[] =
    "INSERT INTO contents(id,format,length,confirmed,slot,seal,upload_id,reserved) "
    "SELECT id,0,length,durable_offset,0,unhex(nullif(expected_seal,'')),id,length FROM uploads "
    "WHERE content_owner IS NOT NULL AND NOT EXISTS(SELECT 1 FROM contents WHERE upload_id=uploads.id);";

inline std::string plainBlobs(const std::string& rows) {
    return "SAVEPOINT fixture;" + rows + ";" + plainBlobOwners + "RELEASE fixture";
}
}  // namespace anof::infrastructure::sqlite
