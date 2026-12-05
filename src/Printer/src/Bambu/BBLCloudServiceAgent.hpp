// SPDX-License-Identifier: AGPL-3.0-only
// Adapted from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
// src/slic3r/Utils/BBLCloudServiceAgent.hpp
#pragma once

#include <map>
#include <string>

namespace Slic3r {

class BBLNetworkPlugin;

class BBLCloudServiceAgent {
public:
    BBLCloudServiceAgent(BBLNetworkPlugin& plugin, std::map<std::string, std::string> extra_headers);
    int init_log();
    int set_config_dir(std::string config_dir);
    int set_cert_file(std::string folder, std::string filename);
    int set_country_code(std::string country_code);
    int start();
    int connect_server();
    int change_user(std::string user_info);
    bool is_user_login();
    int user_logout(bool request);
    std::string get_user_id();
    std::string get_user_name();
    std::string build_login_cmd();
    std::string get_cloud_service_host();
    std::string get_cloud_login_url(const std::string& language);
    int get_user_print_info(unsigned int* http_code, std::string* http_body);
    int get_my_profile(std::string token, unsigned int* http_code, std::string* http_body);
    int get_my_token(std::string ticket, unsigned int* http_code, std::string* http_body);

private:
    int set_extra_http_header();
    BBLNetworkPlugin& m_plugin;
    // The authorized host supplies its own client headers.
    const std::map<std::string, std::string> m_extra_headers;
};

} // namespace Slic3r
