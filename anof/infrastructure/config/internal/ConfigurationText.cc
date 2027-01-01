#include <anof/application/maintenance/PrepareInstance.h>
#include <anof/infrastructure/config/internal/ConfigurationText.h>

#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <new>
#include <sstream>
#include <toml++/toml.hpp>

namespace anof::infrastructure::config::detail {
namespace {
/// 只接收非负整数，目标类型必须能表示原值才写回。
template <typename T>
bool integer(const toml::node& node, T& destination) {
    const auto value = node.value_exact<std::int64_t>();
    if (!value || *value < 0 || static_cast<std::uint64_t>(*value) > std::numeric_limits<T>::max()) return false;
    destination = static_cast<T>(*value);
    return true;
}

/// 用领域类型的 from 检查单位对应的有效范围，失败保留原值。
template <typename Quantity>
bool quantity(const toml::node& node, Quantity& destination) {
    auto value = node.value_exact<std::int64_t>();
    if (!value) return false;
    auto parsed = Quantity::from(*value);
    if (!parsed) return false;
    destination = parsed.value();
    return true;
}

enum class Source { Instance,
                    RestoreInput,
                    Serialized };

/// 手写恢复配置保留全部既有必填项，封存和初始化续作还必须证明分享和会话设置已经完整写出。
Result<InstanceConfiguration> parse(std::string_view text, Source source, bool content) {
    try {
        if (text.size() > 65536) return ErrorCode::InvalidArgument;
        const auto table = toml::parse(text);
        if (content && !table.contains("content")) return ErrorCode::InvalidArgument;
        if (source != Source::Instance) {
            constexpr std::size_t requiredFields = 31;
            const bool sharing = table.contains("sharing");
            const bool sessions = table.contains("sessions");
            if (table.size() != requiredFields + sharing + sessions || (source == Source::Serialized && (!sharing || !sessions)))
                return ErrorCode::InvalidArgument;
        }
        InstanceConfiguration configuration;
        for (const auto& [key, node] : table) {
            const auto name = key.str();
            if (name == "sessions") {
                auto* section = node.as_table();
                if (!section || (source == Source::Serialized && section->size() != 2U)) return ErrorCode::InvalidArgument;
                for (const auto& [field, value] : *section) {
                    if (field.str() == "lifetime_days") {
                        if (!quantity(value, configuration.sessions.lifetimeDays)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "max_active_per_user") {
                        if (!quantity(value, configuration.sessions.maxActivePerUser)) return ErrorCode::InvalidArgument;
                    } else
                        return ErrorCode::InvalidArgument;
                }
            } else if (name == "sharing") {
                auto* section = node.as_table();
                if (!section || (source == Source::Serialized && section->size() != 8U)) return ErrorCode::InvalidArgument;
                for (const auto& [field, value] : *section) {
                    auto& settings = configuration.sharing;
                    if (field.str() == "default_expiration_days") {
                        if (!quantity(value, settings.defaultExpirationDays)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "max_expiration_days") {
                        if (!quantity(value, settings.maxExpirationDays)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "max_active_shares_per_user") {
                        if (!quantity(value, settings.maxActiveSharesPerUser)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "max_active_shares_total") {
                        if (!quantity(value, settings.maxActiveSharesTotal)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "share_history_retention_days") {
                        if (!quantity(value, settings.shareHistoryRetentionDays)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "access_session_lifetime_minutes") {
                        if (!quantity(value, settings.accessSessionLifetimeMinutes)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "max_concurrent_anonymous_downloads") {
                        if (!quantity(value, settings.maxConcurrentAnonymousDownloads)) return ErrorCode::InvalidArgument;
                    } else if (field.str() == "max_anonymous_download_rate_kib_s") {
                        if (!quantity(value, settings.maxAnonymousDownloadRateKibS)) return ErrorCode::InvalidArgument;
                    } else
                        return ErrorCode::InvalidArgument;
                }
            } else if (name == "content") {
                auto* section = node.as_table();
                if (!section) return ErrorCode::InvalidArgument;
                auto mode = (*section)["mode"].value_exact<std::string>();
                if (mode == "plain" && section->size() == 1) continue;
                auto path = (*section)["key_file"].value_exact<std::string>();
                if (mode != "xchacha20poly1305-v1" || !path || section->size() != 2) return ErrorCode::InvalidArgument;
                configuration.content = { ContentFormat::XChaCha20Poly1305V1, *path };
            } else if (name == "listen_address") {
                const auto value = node.value_exact<std::string>();
                if (!value) return ErrorCode::InvalidArgument;
                configuration.listenAddress = *value;
            } else if (name == "development_http") {
                const auto value = node.value_exact<bool>();
                if (!value) return ErrorCode::InvalidArgument;
                configuration.developmentHttp = *value;
            } else if (name == "web_enabled") {
                const auto value = node.value_exact<bool>();
                if (!value) return ErrorCode::InvalidArgument;
                configuration.webEnabled = *value;
            } else if (name == "public_origin") {
                const auto value = node.value_exact<std::string>();
                if (!value) return ErrorCode::InvalidArgument;
                configuration.publicOrigin = *value;
            } else if (name == "trusted_proxies") {
                const auto* values = node.as_array();
                if (!values || values->size() > 2) return ErrorCode::InvalidArgument;
                for (const auto& item : *values) {
                    const auto value = item.value_exact<std::string>();
                    if (!value) return ErrorCode::InvalidArgument;
                    configuration.trustedProxies.push_back(*value);
                }
            } else if (name == "audit_retention_days") {
                const auto value = node.value_exact<std::int64_t>();
                if (!value) return ErrorCode::InvalidArgument;
                auto parsed = AuditRetentionDays::from(*value);
                if (!parsed) return parsed.error();
                configuration.auditRetentionDays = parsed.value();
            } else if (name == "audit_batch_size") {
                const auto value = node.value_exact<std::int64_t>();
                if (!value) return ErrorCode::InvalidArgument;
                auto parsed = AuditBatchSize::from(*value);
                if (!parsed) return parsed.error();
                configuration.auditBatchSize = parsed.value();
            } else if (name == "max_concurrent_uploads_total") {
                if (!quantity(node, configuration.transferPolicy.instanceMax)) return ErrorCode::InvalidArgument;
            } else if (name == "default_concurrent_uploads") {
                if (!quantity(node, configuration.transferPolicy.defaultUploads)) return ErrorCode::InvalidArgument;
            } else if (name == "default_concurrent_downloads") {
                if (!quantity(node, configuration.transferPolicy.downloadsPerUser)) return ErrorCode::InvalidArgument;
            } else if (name == "default_upload_rate_kib_s") {
                if (!quantity(node, configuration.transferPolicy.defaultRates.upload)) return ErrorCode::InvalidArgument;
            } else if (name == "default_download_rate_kib_s") {
                if (!quantity(node, configuration.transferPolicy.defaultRates.download)) return ErrorCode::InvalidArgument;
            } else if (name == "max_active_uploads_per_user") {
                if (!quantity(node, configuration.uploads.capacity.activeUser)) return ErrorCode::InvalidArgument;
            } else if (name == "max_active_uploads_total") {
                if (!quantity(node, configuration.uploads.capacity.activeInstance)) return ErrorCode::InvalidArgument;
            } else if (name == "max_upload_records_per_user") {
                if (!quantity(node, configuration.uploads.capacity.recordsUser)) return ErrorCode::InvalidArgument;
            } else if (name == "max_upload_records_total") {
                if (!quantity(node, configuration.uploads.capacity.recordsInstance)) return ErrorCode::InvalidArgument;
            } else if (name == "upload_idle_timeout_days") {
                if (!quantity(node, configuration.uploads.time.idle)) return ErrorCode::InvalidArgument;
            } else if (name == "upload_max_lifetime_days") {
                if (!quantity(node, configuration.uploads.time.lifetime)) return ErrorCode::InvalidArgument;
            } else if (name == "upload_history_retention_days") {
                if (!quantity(node, configuration.uploads.time.retention)) return ErrorCode::InvalidArgument;
            } else if (name == "upload_scan_batch_size") {
                if (!quantity(node, configuration.uploads.scanBatch)) return ErrorCode::InvalidArgument;
            } else if (name == "upload_history_prune_batch_size") {
                if (!quantity(node, configuration.uploads.pruneBatch)) return ErrorCode::InvalidArgument;
            } else if (name == "max_concurrent_downloads_total") {
                if (!quantity(node, configuration.transferPolicy.instanceDownloads)) return ErrorCode::InvalidArgument;
            } else if (name == "max_upload_rate_kib_s_total") {
                if (!quantity(node, configuration.transferPolicy.totalRates.upload)) return ErrorCode::InvalidArgument;
            } else if (name == "max_download_rate_kib_s_total") {
                if (!quantity(node, configuration.transferPolicy.totalRates.download)) return ErrorCode::InvalidArgument;
            } else if (name == "port") {
                if (!integer(node, configuration.port)) return ErrorCode::InvalidArgument;
            } else if (name == "metadata_queue") {
                if (!integer(node, configuration.metadataQueue)) return ErrorCode::InvalidArgument;
            } else if (name == "http_in_flight") {
                if (!integer(node, configuration.httpInFlight)) return ErrorCode::InvalidArgument;
            } else if (name == "disk_safety_min_bytes") {
                const auto value = node.value_exact<std::int64_t>();
                if (!value) return ErrorCode::InvalidArgument;
                auto parsed = ByteCount::from(*value);
                if (!parsed) return parsed.error();
                configuration.diskSafety.minimum = parsed.value();
            } else if (name == "disk_safety_percent") {
                const auto value = node.value_exact<std::int64_t>();
                if (!value) return ErrorCode::InvalidArgument;
                auto parsed = SafetyPercent::from(*value);
                if (!parsed) return parsed.error();
                configuration.diskSafety.percent = parsed.value();
            } else if (name == "shutdown_grace_seconds") {
                if (const auto value = node.value_exact<double>())
                    configuration.shutdownGraceSeconds = *value;
                else if (const auto whole = node.value_exact<std::int64_t>())
                    configuration.shutdownGraceSeconds = static_cast<double>(*whole);
                else
                    return ErrorCode::InvalidArgument;
                if (!std::isfinite(configuration.shutdownGraceSeconds)) return ErrorCode::InvalidArgument;
            } else {
                return ErrorCode::InvalidArgument;
            }
        }
        // 字段各自合法仍可能违反组合约束，例如代理配置与访问模式不匹配。
        auto valid = validateInstanceConfiguration(configuration);
        if (!valid) return valid.error();
        return configuration;
    } catch (const toml::parse_error&) {
        return ErrorCode::InvalidArgument;
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}

}  // namespace

Result<InstanceConfiguration> parseConfiguration(std::string_view text, bool requireComplete, bool content) {
    return parse(text, requireComplete ? Source::Serialized : Source::Instance, content);
}

Result<InstanceConfiguration> parseRestoreConfiguration(std::string_view text, bool content) {
    return parse(text, Source::RestoreInput, content);
}

Result<std::string> serializeConfiguration(const InstanceConfiguration& configuration) {
    auto valid = validateInstanceConfiguration(configuration);
    if (!valid) return valid.error();
    try {
        std::ostringstream text;
        // 序列化的数值必须能跨进程读回，不能受本地小数分隔符影响。
        text.imbue(std::locale::classic());
        text << "listen_address = " << std::quoted(configuration.listenAddress) << '\n';
        text << "port = " << configuration.port << '\n';
        text << "development_http = " << (configuration.developmentHttp ? "true" : "false") << '\n';
        text << "web_enabled = " << (configuration.webEnabled ? "true" : "false") << '\n';
        text << "public_origin = " << std::quoted(configuration.publicOrigin) << '\n';
        text << "trusted_proxies = [";
        for (std::size_t i = 0; i < configuration.trustedProxies.size(); ++i) {
            if (i) text << ", ";
            text << std::quoted(configuration.trustedProxies[i]);
        }
        text << "]\n";
        text << "audit_retention_days = " << configuration.auditRetentionDays.value() << '\n';
        text << "audit_batch_size = " << configuration.auditBatchSize.value() << '\n';
        text << "metadata_queue = " << configuration.metadataQueue << '\n';
        text << "http_in_flight = " << configuration.httpInFlight << '\n';
        text << "shutdown_grace_seconds = " << std::setprecision(std::numeric_limits<double>::max_digits10)
             << configuration.shutdownGraceSeconds << '\n';
        text << "disk_safety_min_bytes = " << configuration.diskSafety.minimum.value() << '\n';
        text << "disk_safety_percent = " << configuration.diskSafety.percent.value() << '\n';
        text << "max_concurrent_uploads_total = " << configuration.transferPolicy.instanceMax.value() << '\n';
        text << "default_concurrent_uploads = " << configuration.transferPolicy.defaultUploads.value() << '\n';
        text << "default_concurrent_downloads = " << configuration.transferPolicy.downloadsPerUser.value() << '\n';
        text << "default_upload_rate_kib_s = " << configuration.transferPolicy.defaultRates.upload.value() << '\n';
        text << "default_download_rate_kib_s = " << configuration.transferPolicy.defaultRates.download.value() << '\n';
        text << "max_active_uploads_per_user = " << configuration.uploads.capacity.activeUser.value() << '\n';
        text << "max_active_uploads_total = " << configuration.uploads.capacity.activeInstance.value() << '\n';
        text << "max_upload_records_per_user = " << configuration.uploads.capacity.recordsUser.value() << '\n';
        text << "max_upload_records_total = " << configuration.uploads.capacity.recordsInstance.value() << '\n';
        text << "upload_idle_timeout_days = " << configuration.uploads.time.idle.value() << '\n';
        text << "upload_max_lifetime_days = " << configuration.uploads.time.lifetime.value() << '\n';
        text << "upload_history_retention_days = " << configuration.uploads.time.retention.value() << '\n';
        text << "upload_scan_batch_size = " << configuration.uploads.scanBatch.value() << '\n';
        text << "upload_history_prune_batch_size = " << configuration.uploads.pruneBatch.value() << '\n';
        text << "max_concurrent_downloads_total = " << configuration.transferPolicy.instanceDownloads.value() << '\n';
        text << "max_upload_rate_kib_s_total = " << configuration.transferPolicy.totalRates.upload.value() << '\n';
        text << "max_download_rate_kib_s_total = " << configuration.transferPolicy.totalRates.download.value() << '\n';
        {
            text << "[content]\n";
            if (configuration.content.format == ContentFormat::Plain)
                text << "mode = \"plain\"\n";
            else
                text << "mode = \"xchacha20poly1305-v1\"\nkey_file = " << std::quoted(configuration.content.keyFile.native()) << '\n';
        }
        text << "[sessions]\n";
        text << "lifetime_days = " << configuration.sessions.lifetimeDays.value() << '\n';
        text << "max_active_per_user = " << configuration.sessions.maxActivePerUser.value() << '\n';
        text << "[sharing]\n";
        text << "default_expiration_days = " << configuration.sharing.defaultExpirationDays.value() << '\n';
        text << "max_expiration_days = " << configuration.sharing.maxExpirationDays.value() << '\n';
        text << "max_active_shares_per_user = " << configuration.sharing.maxActiveSharesPerUser.value() << '\n';
        text << "max_active_shares_total = " << configuration.sharing.maxActiveSharesTotal.value() << '\n';
        text << "share_history_retention_days = " << configuration.sharing.shareHistoryRetentionDays.value() << '\n';
        text << "access_session_lifetime_minutes = " << configuration.sharing.accessSessionLifetimeMinutes.value() << '\n';
        text << "max_concurrent_anonymous_downloads = " << configuration.sharing.maxConcurrentAnonymousDownloads.value() << '\n';
        text << "max_anonymous_download_rate_kib_s = " << configuration.sharing.maxAnonymousDownloadRateKibS.value() << '\n';
        return text.str();
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
bool sameConfiguration(const InstanceConfiguration& a, const InstanceConfiguration& b) {
    return a.content.format == b.content.format && a.content.keyFile == b.content.keyFile &&
           a.listenAddress == b.listenAddress && a.port == b.port && a.developmentHttp == b.developmentHttp &&
           a.metadataQueue == b.metadataQueue && a.httpInFlight == b.httpInFlight &&
           a.shutdownGraceSeconds == b.shutdownGraceSeconds && a.diskSafety.minimum == b.diskSafety.minimum &&
           a.diskSafety.percent == b.diskSafety.percent && a.webEnabled == b.webEnabled &&
           a.publicOrigin == b.publicOrigin && a.trustedProxies == b.trustedProxies &&
           a.auditRetentionDays == b.auditRetentionDays && a.auditBatchSize == b.auditBatchSize &&
           a.uploads.capacity.activeUser == b.uploads.capacity.activeUser &&
           a.uploads.capacity.activeInstance == b.uploads.capacity.activeInstance &&
           a.uploads.capacity.recordsUser == b.uploads.capacity.recordsUser &&
           a.uploads.capacity.recordsInstance == b.uploads.capacity.recordsInstance &&
           a.uploads.time.idle == b.uploads.time.idle && a.uploads.time.lifetime == b.uploads.time.lifetime &&
           a.uploads.time.retention == b.uploads.time.retention && a.uploads.scanBatch == b.uploads.scanBatch &&
           a.uploads.pruneBatch == b.uploads.pruneBatch &&
           a.sessions.lifetimeDays == b.sessions.lifetimeDays &&
           a.sessions.maxActivePerUser == b.sessions.maxActivePerUser &&
           a.sharing.defaultExpirationDays == b.sharing.defaultExpirationDays &&
           a.sharing.maxExpirationDays == b.sharing.maxExpirationDays &&
           a.sharing.maxActiveSharesPerUser == b.sharing.maxActiveSharesPerUser &&
           a.sharing.maxActiveSharesTotal == b.sharing.maxActiveSharesTotal &&
           a.sharing.shareHistoryRetentionDays == b.sharing.shareHistoryRetentionDays &&
           a.sharing.accessSessionLifetimeMinutes == b.sharing.accessSessionLifetimeMinutes &&
           a.sharing.maxConcurrentAnonymousDownloads == b.sharing.maxConcurrentAnonymousDownloads &&
           a.sharing.maxAnonymousDownloadRateKibS == b.sharing.maxAnonymousDownloadRateKibS &&
           a.transferPolicy.instanceDownloads == b.transferPolicy.instanceDownloads &&
           a.transferPolicy.totalRates.upload == b.transferPolicy.totalRates.upload &&
           a.transferPolicy.totalRates.download == b.transferPolicy.totalRates.download &&
           a.transferPolicy.instanceMax == b.transferPolicy.instanceMax &&
           a.transferPolicy.defaultUploads == b.transferPolicy.defaultUploads &&
           a.transferPolicy.downloadsPerUser == b.transferPolicy.downloadsPerUser &&
           a.transferPolicy.defaultRates.upload == b.transferPolicy.defaultRates.upload &&
           a.transferPolicy.defaultRates.download == b.transferPolicy.defaultRates.download;
}
}  // namespace anof::infrastructure::config::detail
