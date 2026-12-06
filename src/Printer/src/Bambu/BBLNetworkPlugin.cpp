// SPDX-License-Identifier: AGPL-3.0-only
// Adapted from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
// src/slic3r/Utils/BBLNetworkPlugin.cpp
#include "BBLNetworkPlugin.hpp"

#include <QFile>

#include <boost/filesystem.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <utility>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace Slic3r {
namespace {

// Named in the load log: the bound generation is what ties a crash report to an ABI choice.
// The label is the whitelist row's series, so it can never drift from the dispatch table.
const char* network_abi_name(NetworkAbi abi)
{
    for (size_t i = 0; i < AVAILABLE_NETWORK_VERSIONS_COUNT; ++i)
        if (AVAILABLE_NETWORK_VERSIONS[i].abi == abi)
            return AVAILABLE_NETWORK_VERSIONS[i].version;
    return "unsupported";
}

} // namespace

BBLNetworkPlugin::BBLNetworkPlugin(std::string data_dir) : m_data_dir(std::move(data_dir)) {}

BBLNetworkPlugin::~BBLNetworkPlugin()
{
    unload();
}

int BBLNetworkPlugin::initialize(const std::string& version)
{
    std::string data_dir_str = m_data_dir;
    boost::filesystem::path data_dir_path(data_dir_str);
    const auto plugin_folder = data_dir_path / "plugins";

    if (version.empty() || version.find_first_not_of("0123456789.") != std::string::npos ||
        network_plugin_abi(version) == NetworkAbi::Unsupported) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": no supported version was provided";
        return -1;
    }

    // Auto-migration: If loading legacy version and versioned library doesn't exist,
    // but unversioned legacy library does exist, copy it to versioned format
    if (is_legacy_version(version)) {
        boost::filesystem::path versioned_path;
        boost::filesystem::path legacy_path;
#if defined(_MSC_VER) || defined(_WIN32)
        versioned_path = plugin_folder / (std::string(BAMBU_NETWORK_LIBRARY) + "_" + version + ".dll");
        legacy_path = plugin_folder / (std::string(BAMBU_NETWORK_LIBRARY) + ".dll");
#elif defined(__APPLE__)
        versioned_path = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_" + version + ".dylib");
        legacy_path = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + ".dylib");
#else
        versioned_path = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_" + version + ".so");
        legacy_path = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + ".so");
#endif
        if (!boost::filesystem::exists(versioned_path) && boost::filesystem::exists(legacy_path)) {
            try {
                boost::filesystem::copy(legacy_path, versioned_path);
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": failed to copy legacy library: " << e.what();
            }
        }
    }

    const auto library = resolve_library_path(version);

#if defined(_MSC_VER) || defined(_WIN32)
    const auto wide_path = QFile::decodeName(QByteArray::fromStdString(library)).toStdWString();
    m_networking_module = LoadLibraryW(wide_path.c_str());
    if (!m_networking_module) {
        const auto error = GetLastError();
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": LoadLibraryW failed (" << error << "): " << library;
        return -1;
    }
#else
    m_networking_module = dlopen(library.c_str(), RTLD_LAZY);
    if (!m_networking_module) {
        char* dll_error = dlerror();
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": dlopen failed for " << library
                                 << ": " << (dll_error ? dll_error : "unknown error");
        return -1;
    }
#endif

    // Load all function pointers
    load_all_function_pointers();

    // Key the generation on the library that actually loaded, not the version asked for:
    // resolve_library_path() serves any same-series build. m_get_version is read directly, not
    // via get_version(), which would substitute the "00.00.00.00" sentinel and pick no generation.
    const std::string loaded_version = m_get_version ? m_get_version() : std::string();
    m_network_abi = network_plugin_abi(loaded_version.empty() ? version : loaded_version);

    // A library reporting a series without an implemented ABI cannot create an agent.
    if (m_network_abi == NetworkAbi::Unsupported) {
        BOOST_LOG_TRIVIAL(warning) << "BBLNetworkPlugin::initialize: no ABI for version "
            << (loaded_version.empty() ? version : loaded_version) << ", plug-in calls are disabled";
    }

    BOOST_LOG_TRIVIAL(info) << "BBLNetworkPlugin::initialize: abi=" << network_abi_name(m_network_abi)
        << ", library=" << library
        << ", version=" << (loaded_version.empty() ? "unknown" : loaded_version)
        << ", get_my_token=" << (m_get_my_token ? "loaded" : "null");

    return 0;
}

int BBLNetworkPlugin::unload()
{
    // Orca: destroy the plugin agent while its creating DLL is still loaded, so the void* handle
    // never dangles into freed memory. A stale m_agent surviving the unload makes create_agent()
    // short-circuit on has_agent() after a hot reload, and the next call into the freshly loaded
    // DLL dereferences the old-DLL handle -> access violation.
    destroy_agent();

#if defined(_MSC_VER) || defined(_WIN32)
    if (m_networking_module) {
        FreeLibrary(m_networking_module);
        m_networking_module = NULL;
    }
#else
    if (m_networking_module) {
        dlclose(m_networking_module);
        m_networking_module = NULL;
    }
#endif

    clear_all_function_pointers();

    // Safe to reset only because every pointer was nulled just above and every dispatcher is
    // guarded on a non-null pointer, so no stale generation is reachable.
    m_network_abi = NetworkAbi::Unsupported;

    return 0;
}

bool BBLNetworkPlugin::is_loaded() const
{
    return m_networking_module != nullptr;
}

std::string BBLNetworkPlugin::get_version() const
{
    bool consistent = true;
    // Check the debug consistent first
    if (m_check_debug_consistent) {
#if defined(NDEBUG)
        consistent = m_check_debug_consistent(false);
#else
        consistent = m_check_debug_consistent(true);
#endif
    }
    if (!consistent) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", inconsistent library, return 00.00.00.00!");
        return "00.00.00.00";
    }
    if (m_get_version) {
        return m_get_version();
    }
    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", get_version not supported, return 00.00.00.00!");
    return "00.00.00.00";
}

void* BBLNetworkPlugin::create_agent(const std::string& log_dir)
{
    if (m_network_abi == NetworkAbi::Unsupported || get_version() == "00.00.00.00")
        return nullptr;

    if (m_agent) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": reusing existing agent " << m_agent;
        return m_agent;
    }

    if (m_create_agent) {
        m_agent = m_create_agent(log_dir);
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": created agent " << m_agent;
    return m_agent;
}

int BBLNetworkPlugin::destroy_agent()
{
    int ret = 0;
    if (m_agent && m_destroy_agent) {
        // The agent's SSDP discovery threads keep polling the discovery state the agent owns, and
        // destroying the agent frees that state without joining them; stopping discovery joins them.
        // Nothing else guarantees discovery is stopped here: on exit the printer agent that would
        // forward start_discovery(false) has already been detached.
        if (m_start_discovery)
            m_start_discovery(m_agent, false, false);
        ret = m_destroy_agent(m_agent);
    }
    m_agent = nullptr;
    return ret;
}

void* BBLNetworkPlugin::get_function(const char* name)
{
    void* function = nullptr;

    if (!m_networking_module)
        return function;

#if defined(_MSC_VER) || defined(_WIN32)
    function = reinterpret_cast<void*>(GetProcAddress(m_networking_module, name));
#else
    function = dlsym(m_networking_module, name);
#endif

    return function;
}

std::string BBLNetworkPlugin::get_versioned_library_path(const std::string& version)
{
    std::string data_dir_str = m_data_dir;
    boost::filesystem::path data_dir_path(data_dir_str);
    auto plugin_folder = data_dir_path / "plugins";

#if defined(_MSC_VER) || defined(_WIN32)
    return (plugin_folder / (std::string(BAMBU_NETWORK_LIBRARY) + "_" + version + ".dll")).string();
#elif defined(__APPLE__)
    return (plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_" + version + ".dylib")).string();
#else
    return (plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_" + version + ".so")).string();
#endif
}

std::string BBLNetworkPlugin::resolve_library_path(const std::string& version)
{
    std::string exact = get_versioned_library_path(version);
    if (boost::filesystem::exists(exact))
        return exact;

    // A bare series (02.08.01) is physically present only as a specific build (02.08.01.53) when
    // the startup file-rename was skipped or failed. Resolve to the newest same-series build
    // actually on disk. Custom and legacy names are exact and never resolved.
    if (is_series_managed_version(version)) {
        const std::string series = network_plugin_series(version);
        std::string best;
        for (const auto& v : scan_plugin_versions())
            if (is_series_managed_version(v) && network_plugin_series(v) == series && (best.empty() || v > best))
                best = v;
        if (!best.empty())
            return get_versioned_library_path(best);
    }

    return exact; // nonexistent -> caller downloads
}

std::vector<std::string> BBLNetworkPlugin::scan_plugin_versions()
{
    std::vector<std::string> discovered_versions;
    std::string data_dir_str = m_data_dir;
    boost::filesystem::path plugin_folder = boost::filesystem::path(data_dir_str) / "plugins";

    if (!boost::filesystem::is_directory(plugin_folder)) {
        return discovered_versions;
    }

#if defined(_MSC_VER) || defined(_WIN32)
    std::string prefix = std::string(BAMBU_NETWORK_LIBRARY) + "_";
    std::string extension = ".dll";
#elif defined(__APPLE__)
    std::string prefix = std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_";
    std::string extension = ".dylib";
#else
    std::string prefix = std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_";
    std::string extension = ".so";
#endif

    boost::system::error_code ec;
    for (auto& entry : boost::filesystem::directory_iterator(plugin_folder, ec)) {
        if (ec) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": error iterating directory: " << ec.message();
            break;
        }
        if (!boost::filesystem::is_regular_file(entry.status()))
            continue;

        std::string filename = entry.path().filename().string();

        if (filename.rfind(prefix, 0) != 0)
            continue;
        if (filename.size() <= extension.size() ||
            filename.compare(filename.size() - extension.size(), extension.size(), extension) != 0)
            continue;

        std::string version = filename.substr(prefix.size(),
                                               filename.size() - prefix.size() - extension.size());
        discovered_versions.push_back(version);
    }

    return discovered_versions;
}

void BBLNetworkPlugin::load_all_function_pointers()
{
    m_check_debug_consistent = reinterpret_cast<func_check_debug_consistent>(get_function("bambu_network_check_debug_consistent"));
    m_get_version = reinterpret_cast<func_get_version>(get_function("bambu_network_get_version"));
    m_create_agent = reinterpret_cast<func_create_agent>(get_function("bambu_network_create_agent"));
    m_destroy_agent = reinterpret_cast<func_destroy_agent>(get_function("bambu_network_destroy_agent"));
    m_init_log = reinterpret_cast<func_init_log>(get_function("bambu_network_init_log"));
    m_set_config_dir = reinterpret_cast<func_set_config_dir>(get_function("bambu_network_set_config_dir"));
    m_set_cert_file = reinterpret_cast<func_set_cert_file>(get_function("bambu_network_set_cert_file"));
    m_set_country_code = reinterpret_cast<func_set_country_code>(get_function("bambu_network_set_country_code"));
    m_start = reinterpret_cast<func_start>(get_function("bambu_network_start"));
    m_connect_server = reinterpret_cast<func_connect_server>(get_function("bambu_network_connect_server"));
    m_start_discovery = reinterpret_cast<func_start_discovery>(get_function("bambu_network_start_discovery"));
    m_set_on_ssdp_msg_fn = reinterpret_cast<func_set_on_ssdp_msg_fn>(get_function("bambu_network_set_on_ssdp_msg_fn"));
    m_set_on_printer_connected_fn = reinterpret_cast<func_set_on_printer_connected_fn>(get_function("bambu_network_set_on_printer_connected_fn"));
    m_set_on_local_connect_fn = reinterpret_cast<func_set_on_local_connect_fn>(get_function("bambu_network_set_on_local_connect_fn"));
    m_set_on_local_message_fn = reinterpret_cast<func_set_on_local_message_fn>(get_function("bambu_network_set_on_local_message_fn"));
    m_connect_printer = reinterpret_cast<func_connect_printer>(get_function("bambu_network_connect_printer"));
    m_disconnect_printer = reinterpret_cast<func_disconnect_printer>(get_function("bambu_network_disconnect_printer"));
    m_send_message_to_printer = reinterpret_cast<func_send_message_to_printer>(get_function("bambu_network_send_message_to_printer"));
    m_install_device_cert = reinterpret_cast<func_install_device_cert>(get_function("bambu_network_install_device_cert"));
    m_change_user = reinterpret_cast<func_change_user>(get_function("bambu_network_change_user"));
    m_is_user_login = reinterpret_cast<func_is_user_login>(get_function("bambu_network_is_user_login"));
    m_user_logout = reinterpret_cast<func_user_logout>(get_function("bambu_network_user_logout"));
    m_get_user_id = reinterpret_cast<func_get_user_id>(get_function("bambu_network_get_user_id"));
    m_get_user_name = reinterpret_cast<func_get_user_name>(get_function("bambu_network_get_user_name"));
    m_build_login_cmd = reinterpret_cast<func_build_login_cmd>(get_function("bambu_network_build_login_cmd"));
    m_get_bambulab_host = reinterpret_cast<func_get_bambulab_host>(get_function("bambu_network_get_bambulab_host"));
    m_get_user_print_info = reinterpret_cast<func_get_user_print_info>(get_function("bambu_network_get_user_print_info"));
    m_get_my_profile = reinterpret_cast<func_get_my_profile>(get_function("bambu_network_get_my_profile"));
    m_get_my_token = reinterpret_cast<func_get_my_token>(get_function("bambu_network_get_my_token"));
    m_set_extra_http_header = reinterpret_cast<func_set_extra_http_header>(get_function("bambu_network_set_extra_http_header"));
}

void BBLNetworkPlugin::clear_all_function_pointers()
{
    m_check_debug_consistent = nullptr;
    m_get_version = nullptr;
    m_create_agent = nullptr;
    m_destroy_agent = nullptr;
    m_init_log = nullptr;
    m_set_config_dir = nullptr;
    m_set_cert_file = nullptr;
    m_set_country_code = nullptr;
    m_start = nullptr;
    m_connect_server = nullptr;
    m_start_discovery = nullptr;
    m_set_on_ssdp_msg_fn = nullptr;
    m_set_on_printer_connected_fn = nullptr;
    m_set_on_local_connect_fn = nullptr;
    m_set_on_local_message_fn = nullptr;
    m_connect_printer = nullptr;
    m_disconnect_printer = nullptr;
    m_send_message_to_printer = nullptr;
    m_install_device_cert = nullptr;
    m_change_user = nullptr;
    m_is_user_login = nullptr;
    m_user_logout = nullptr;
    m_get_user_id = nullptr;
    m_get_user_name = nullptr;
    m_build_login_cmd = nullptr;
    m_get_bambulab_host = nullptr;
    m_get_user_print_info = nullptr;
    m_get_my_profile = nullptr;
    m_get_my_token = nullptr;
    m_set_extra_http_header = nullptr;
}

} // namespace Slic3r
