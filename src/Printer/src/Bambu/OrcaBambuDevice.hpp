// SPDX-License-Identifier: AGPL-3.0-only
// Receive-side excerpts from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
#pragma once

#include "Printer/PrinterCoreTypes.hpp"

#include <nlohmann/json.hpp>
#include <chrono>
#include <functional>
#include <map>
#include <utility>

namespace GPlatform::Printer::OrcaBambu {

// DevPrinterConfigUtil and json_diff read the same deployed Orca tables.
nlohmann::json load_printer_config(const std::string& type);

// src/slic3r/Utils/json_diff.hpp
class json_diff {
public:
    bool load_compatible_settings(const std::string& type, const std::string& version);
    int diff2all(const nlohmann::json& in, nlohmann::json& out);
    int diff2all_base_reset(nlohmann::json& base);
    bool is_need_request();

private:
    int restore_objects(const nlohmann::json& in, nlohmann::json& out, const nlohmann::json& base);
    int restore_append_objects(const nlohmann::json& in, nlohmann::json& out);
    void merge_objects(const nlohmann::json& in, nlohmann::json& out);

    std::string printer_type;
    std::string printer_version = "00.00.00.00";
    nlohmann::json settings_base;
    nlohmann::json full_message;
    nlohmann::json diff2all_base;
    int decode_error_count = 0;
};

struct Discovery {
    PrinterCore::Device device;
    std::string wifi_signal;
    std::string dev_connection_type;
    std::string bind_state;
    std::string bind_sec_link;
    std::string dev_connection_name;
    std::string bind_ssdp_version;
    std::string access_code; // A binding belongs to this SDK worker and discovered endpoint.

    bool is_lan_mode_printer() const { return dev_connection_type == "lan"; }
    bool is_avaliable() const { return bind_state == "free"; }
};

void on_machine_alive(std::map<std::string, Discovery>& machines, const std::string& json_str);

class Machine {
public:
    enum class Message { Ignored, Status, Disconnected, RequestFull };
    using Publish = std::function<int(std::string, int, int)>;

    Machine(const PrinterCore::Device& device, int& sequence, Publish publish);
    Message parse_json(std::string payload, bool statusAllowed, std::string& accessCode, bool& retryVersion);
    const PrinterCore::Status& status() const { return m_status; }
    bool light_close_recheck() const { return m_lamp_close_recheck; }

    int command_request_push_all(bool request_now);
    int command_get_version(bool with_retry = true);
    int command_get_access_code();
    int CtrlSetChamberLight(bool on, bool& outcomeUnknown);

private:
    enum LIGHT_EFFECT { LIGHT_EFFECT_ON, LIGHT_EFFECT_OFF, LIGHT_EFFECT_FLASHING, LIGHT_EFFECT_UNKOWN };
    static LIGHT_EFFECT _light_effect_parse(std::string effect_str);
    static std::string _light_effect_str(LIGHT_EFFECT effect);
    int command_set_chamber_light(LIGHT_EFFECT effect, int on_time = 500, int off_time = 500,
                                  int loops = 1, int interval = 1000);
    int command_set_chamber_light2(LIGHT_EFFECT effect, int on_time = 500, int off_time = 500,
                                   int loops = 1, int interval = 1000);
    int publish_json(const nlohmann::json& data, int qos = 0, int flag = 0);
    void update_print_progress(const nlohmann::json& value);
    void parse_version(nlohmann::json& message, bool& retry);
    bool read_access_code(const nlohmann::json& system, std::string& accessCode);

    PrinterCore::Status m_status;
    std::string printer_type;
    json_diff print_json;
    int& m_sequence_id;
    Publish m_publish;
    std::string m_accessCodeSequence;
    int get_version_retry{0};
    int online_version{-1};
    int mc_print_percent{0};
    unsigned m_totalExtruders{1};
    std::chrono::system_clock::time_point last_request_push;
    bool m_lamp_close_recheck{false};
};

} // namespace GPlatform::Printer::OrcaBambu
