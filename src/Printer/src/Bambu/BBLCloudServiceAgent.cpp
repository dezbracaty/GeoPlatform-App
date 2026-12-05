// SPDX-License-Identifier: AGPL-3.0-only
// Adapted from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
// src/slic3r/Utils/BBLCloudServiceAgent.cpp
#include "BBLCloudServiceAgent.hpp"
#include "BBLNetworkPlugin.hpp"

#include <boost/algorithm/string/replace.hpp>
#include <nlohmann/json.hpp>
#include <utility>

namespace Slic3r {
namespace {

std::string normalize_homepage_auth_command(std::string payload)
{
    if (payload.empty()) {
        return payload;
    }

    try {
        auto json = nlohmann::json::parse(payload);
        if (json.contains("command") && json["command"].is_string()) {
            std::string command = json["command"].get<std::string>();
            if (command == "studio_userlogin") {
                json["command"] = "studio_bambu_userlogin";
            } else if (command == "studio_useroffline") {
                json["command"] = "studio_bambu_useroffline";
            }
            return json.dump();
        }
    } catch (...) {
        boost::replace_first(payload, "\"command\":\"studio_userlogin\"", "\"command\":\"studio_bambu_userlogin\"");
        boost::replace_first(payload, "\"command\":\"studio_useroffline\"", "\"command\":\"studio_bambu_useroffline\"");
    }

    return payload;
}

} // namespace

BBLCloudServiceAgent::BBLCloudServiceAgent(BBLNetworkPlugin& plugin, std::map<std::string, std::string> extra_headers)
    : m_plugin(plugin), m_extra_headers(std::move(extra_headers)) {}

int BBLCloudServiceAgent::init_log()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_init_log();
    if (func && agent) {
        return func(agent);
    }
    return -1;
}

int BBLCloudServiceAgent::set_config_dir(std::string config_dir)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_config_dir();
    if (func && agent) {
        return func(agent, config_dir);
    }
    return -1;
}

int BBLCloudServiceAgent::set_cert_file(std::string folder, std::string filename)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_cert_file();
    if (func && agent) {
        return func(agent, folder, filename);
    }
    return -1;
}

int BBLCloudServiceAgent::set_country_code(std::string country_code)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_country_code();
    if (func && agent) {
        return func(agent, country_code);
    }
    return -1;
}

int BBLCloudServiceAgent::start()
{
    if (set_extra_http_header() != 0)
        return -1;

    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_start();
    if (func && agent) {
        return func(agent);
    }
    return -1;
}

int BBLCloudServiceAgent::connect_server()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_connect_server();
    if (func && agent) {
        return func(agent);
    }
    return -1;
}

int BBLCloudServiceAgent::change_user(std::string user_info)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_change_user();
    if (func && agent) {
        return func(agent, user_info);
    }
    return -1;
}

bool BBLCloudServiceAgent::is_user_login()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_is_user_login();
    if (func && agent) {
        return func(agent);
    }
    return false;
}

int BBLCloudServiceAgent::user_logout(bool request)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_user_logout();
    if (func && agent) {
        return func(agent, request);
    }
    return -1;
}

std::string BBLCloudServiceAgent::get_user_id()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_user_id();
    if (func && agent) {
        return func(agent);
    }
    return "";
}

std::string BBLCloudServiceAgent::get_user_name()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_user_name();
    if (func && agent) {
        return func(agent);
    }
    return "";
}

std::string BBLCloudServiceAgent::build_login_cmd()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_build_login_cmd();
    if (func && agent) {
        return normalize_homepage_auth_command(func(agent));
    }
    return "";
}

std::string BBLCloudServiceAgent::get_cloud_service_host()
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_bambulab_host();
    if (func && agent) {
        return func(agent);
    }
    return "";
}

std::string BBLCloudServiceAgent::get_cloud_login_url(const std::string& language)
{
    std::string host_url = get_cloud_service_host();
    if (host_url.empty()) {
        return "";
    }

    if (language.empty()) {
        return host_url + "/sign-in";
    }
    return host_url + "/" + language + "/sign-in";
}

int BBLCloudServiceAgent::get_user_print_info(unsigned int* http_code, std::string* http_body)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_user_print_info();
    if (func && agent) {
        return func(agent, http_code, http_body);
    }
    return -1;
}

int BBLCloudServiceAgent::get_my_profile(std::string token, unsigned int* http_code, std::string* http_body)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_my_profile();
    if (func && agent) {
        return func(agent, token, http_code, http_body);
    }
    return -1;
}

int BBLCloudServiceAgent::get_my_token(std::string ticket, unsigned int* http_code, std::string* http_body)
{
    auto& plugin = m_plugin;
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_my_token();
    if (func && agent) {
        return func(agent, ticket, http_code, http_body);
    }
    return -1;
}

int BBLCloudServiceAgent::set_extra_http_header()
{
    // Orca: not sure if this required to login into bbl cloud
    // Slic3r::Http::set_extra_headers(extra_headers);

    auto& plugin = m_plugin;
    auto  agent  = plugin.get_agent();

    auto func = plugin.get_set_extra_http_header();
    if (func && agent) {
        return func(agent, m_extra_headers);
    }
    return -1;
}

} // namespace Slic3r
