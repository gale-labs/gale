#pragma once

namespace gale::proxy_detail {

using json = nlohmann::json;
namespace h = httplib;

std::string errorText(h::Error error);
void applyAdminTransport(h::Client &client, std::string_view root);

ProviderStat providerStatFromJson(const json &item);
ModelStat modelStatFromJson(const json &item);
TrafficBucket trafficBucketFromJson(const json &item);
LogEntry logEntryFromJson(const json &item);

} // namespace gale::proxy_detail
