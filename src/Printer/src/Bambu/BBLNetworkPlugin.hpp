// SPDX-License-Identifier: AGPL-3.0-only
// Adapted from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
// src/slic3r/Utils/BBLNetworkPlugin.hpp
#pragma once

#include "bambu_networking.hpp"

#include <map>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <Windows.h>
#endif

namespace Slic3r {

typedef bool (*func_check_debug_consistent)(bool is_debug);
typedef std::string (*func_get_version)(void);
typedef void* (*func_create_agent)(std::string log_dir);
typedef int (*func_destroy_agent)(void *agent);
typedef int (*func_init_log)(void *agent);
typedef int (*func_set_config_dir)(void *agent, std::string config_dir);
typedef int (*func_set_cert_file)(void *agent, std::string folder, std::string filename);
typedef int (*func_set_country_code)(void *agent, std::string country_code);
typedef int (*func_start)(void *agent);
typedef int (*func_connect_server)(void *agent);
typedef bool (*func_start_discovery)(void *agent, bool start, bool sending);
typedef int (*func_set_on_ssdp_msg_fn)(void *agent, OnMsgArrivedFn fn);
typedef int (*func_set_on_printer_connected_fn)(void *agent, OnPrinterConnectedFn fn);
typedef int (*func_set_on_local_connect_fn)(void *agent, OnLocalConnectedFn fn);
typedef int (*func_set_on_local_message_fn)(void *agent, OnMessageFn fn);
typedef int (*func_connect_printer)(void *agent, std::string dev_id, std::string dev_ip, std::string username, std::string password, bool use_ssl);
typedef int (*func_disconnect_printer)(void *agent);
typedef int (*func_send_message_to_printer)(void *agent, std::string dev_id, std::string json_str, int qos, int flag);
typedef void (*func_install_device_cert)(void* agent, std::string dev_id, bool lan_only);
typedef int (*func_send_message_to_printer_legacy)(void* agent, std::string dev_id, std::string json_str, int qos);
typedef int (*func_change_user)(void *agent, std::string user_info);
typedef bool (*func_is_user_login)(void *agent);
typedef int (*func_user_logout)(void *agent, bool request);
typedef std::string (*func_get_user_id)(void *agent);
typedef std::string (*func_get_user_name)(void *agent);
typedef std::string (*func_build_login_cmd)(void *agent);
typedef std::string (*func_get_bambulab_host)(void *agent);
typedef int (*func_get_user_print_info)(void *agent, unsigned int* http_code, std::string* http_body);
typedef int (*func_get_my_profile)(void *agent, std::string token, unsigned int *http_code, std::string *http_body);
typedef int (*func_get_my_token)(void *agent, std::string ticket, unsigned int *http_code, std::string *http_body);
typedef int (*func_set_extra_http_header)(void *agent, std::map<std::string, std::string> extra_headers);

class BBLNetworkPlugin {
public:
    explicit BBLNetworkPlugin(std::string data_dir);
    ~BBLNetworkPlugin();
    BBLNetworkPlugin(const BBLNetworkPlugin&) = delete;
    BBLNetworkPlugin& operator=(const BBLNetworkPlugin&) = delete;

    int initialize(const std::string& version);
    int unload();
    bool is_loaded() const;
    std::string get_version() const;
    void* create_agent(const std::string& log_dir);
    void* get_agent() const { return m_agent; }

    func_init_log get_init_log() const { return m_init_log; }
    func_set_config_dir get_set_config_dir() const { return m_set_config_dir; }
    func_set_cert_file get_set_cert_file() const { return m_set_cert_file; }
    func_set_country_code get_set_country_code() const { return m_set_country_code; }
    func_start get_start() const { return m_start; }
    func_connect_server get_connect_server() const { return m_connect_server; }
    NetworkAbi network_abi() const { return m_network_abi; }
    func_start_discovery get_start_discovery() const { return m_start_discovery; }
    func_set_on_ssdp_msg_fn get_set_on_ssdp_msg_fn() const { return m_set_on_ssdp_msg_fn; }
    func_set_on_printer_connected_fn get_set_on_printer_connected_fn() const { return m_set_on_printer_connected_fn; }
    func_set_on_local_connect_fn get_set_on_local_connect_fn() const { return m_set_on_local_connect_fn; }
    func_set_on_local_message_fn get_set_on_local_message_fn() const { return m_set_on_local_message_fn; }
    func_connect_printer get_connect_printer() const { return m_connect_printer; }
    func_disconnect_printer get_disconnect_printer() const { return m_disconnect_printer; }
    func_send_message_to_printer get_send_message_to_printer() const { return m_send_message_to_printer; }
    func_install_device_cert get_install_device_cert() const { return m_install_device_cert; }
    func_change_user get_change_user() const { return m_change_user; }
    func_is_user_login get_is_user_login() const { return m_is_user_login; }
    func_user_logout get_user_logout() const { return m_user_logout; }
    func_get_user_id get_get_user_id() const { return m_get_user_id; }
    func_get_user_name get_get_user_name() const { return m_get_user_name; }
    func_build_login_cmd get_build_login_cmd() const { return m_build_login_cmd; }
    func_get_bambulab_host get_get_bambulab_host() const { return m_get_bambulab_host; }
    func_get_user_print_info get_get_user_print_info() const { return m_get_user_print_info; }
    func_get_my_profile get_get_my_profile() const { return m_get_my_profile; }
    func_get_my_token get_get_my_token() const { return m_get_my_token; }
    func_set_extra_http_header get_set_extra_http_header() const { return m_set_extra_http_header; }

private:
    static bool is_legacy_version(const std::string& version) { return version == BAMBU_NETWORK_AGENT_VERSION_LEGACY; }
    std::string get_versioned_library_path(const std::string& version);
    std::string resolve_library_path(const std::string& version);
    std::vector<std::string> scan_plugin_versions();
    void* get_function(const char* name);
    int destroy_agent();
    void load_all_function_pointers();
    void clear_all_function_pointers();

    const std::string m_data_dir;
#if defined(_WIN32)
    HMODULE m_networking_module{nullptr};
#else
    void* m_networking_module{nullptr};
#endif
    void* m_agent{nullptr};
    NetworkAbi m_network_abi{NetworkAbi::Unsupported};

    func_check_debug_consistent m_check_debug_consistent{nullptr};
    func_get_version m_get_version{nullptr};
    func_create_agent m_create_agent{nullptr};
    func_destroy_agent m_destroy_agent{nullptr};
    func_init_log m_init_log{nullptr};
    func_set_config_dir m_set_config_dir{nullptr};
    func_set_cert_file m_set_cert_file{nullptr};
    func_set_country_code m_set_country_code{nullptr};
    func_start m_start{nullptr};
    func_connect_server m_connect_server{nullptr};
    func_start_discovery m_start_discovery{nullptr};
    func_set_on_ssdp_msg_fn m_set_on_ssdp_msg_fn{nullptr};
    func_set_on_printer_connected_fn m_set_on_printer_connected_fn{nullptr};
    func_set_on_local_connect_fn m_set_on_local_connect_fn{nullptr};
    func_set_on_local_message_fn m_set_on_local_message_fn{nullptr};
    func_connect_printer m_connect_printer{nullptr};
    func_disconnect_printer m_disconnect_printer{nullptr};
    func_send_message_to_printer m_send_message_to_printer{nullptr};
    func_install_device_cert m_install_device_cert{nullptr};
    func_change_user m_change_user{nullptr};
    func_is_user_login m_is_user_login{nullptr};
    func_user_logout m_user_logout{nullptr};
    func_get_user_id m_get_user_id{nullptr};
    func_get_user_name m_get_user_name{nullptr};
    func_build_login_cmd m_build_login_cmd{nullptr};
    func_get_bambulab_host m_get_bambulab_host{nullptr};
    func_get_user_print_info m_get_user_print_info{nullptr};
    func_get_my_profile m_get_my_profile{nullptr};
    func_get_my_token m_get_my_token{nullptr};
    func_set_extra_http_header m_set_extra_http_header{nullptr};
};

} // namespace Slic3r
