// SPDX-License-Identifier: AGPL-3.0-only
// OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
#include "OrcaBambuDevice.hpp"

#include <algorithm>
#include <charconv>

namespace GPlatform::Printer::OrcaBambu {
using json = nlohmann::json;

namespace {
// GUI/DeviceManager.cpp, sanitizeToUtf8.
void sanitizeToUtf8(std::string& str) {
    std::string result;
    size_t i = 0;

    while (i < str.size()) {
        unsigned char c = str[i];
        size_t remainingBytes = 0;
        bool valid = true;

        if ((c & 0x80) == 0x00) { // 1-byte character (ASCII)
            remainingBytes = 0;
        }
        else if ((c & 0xE0) == 0xC0) { // 2-byte character
            remainingBytes = 1;
        }
        else if ((c & 0xF0) == 0xE0) { // 3-byte character
            remainingBytes = 2;
        }
        else if ((c & 0xF8) == 0xF0) { // 4-byte character
            remainingBytes = 3;
        }
        else {
            valid = false; // Invalid first byte
        }

        if (valid && i + remainingBytes < str.size()) {
            for (size_t j = 1; j <= remainingBytes; ++j) {
                if ((str[i + j] & 0xC0) != 0x80) {
                    valid = false; // Invalid continuation byte
                    break;
                }
            }
        }
        else {
            valid = false; // Truncated character
        }

        if (valid) {
            // Append valid UTF-8 character
            result.append(str, i, remainingBytes + 1);
            i += remainingBytes + 1;
        }
        else {
            // Replace invalid character with space
            result += ' ';
            ++i; // Skip the invalid byte
        }
    }
    str = std::move(result);
}

// GUI/DeviceCore/DevConfigUtil.h, get_value_from_config and _parse_printer_type.
std::string printer_config_value(const std::string& type, const char* key)
{
    try {
        const auto config = load_printer_config(type);
        if (config.contains("00.00.00.00"))
            return config["00.00.00.00"].value(key, std::string{});
    } catch (...) {
    }
    return {};
}

std::string _parse_printer_type(const std::string& type_str)
{
    if (type_str == "3DPrinter-X1") return "BL-P002";
    if (type_str == "3DPrinter-X1-Carbon") return "BL-P001";
    if (type_str == "BL-P001" || type_str == "BL-P002") return type_str;

    // Each SDK worker parses its own device messages. Cache only successful lookups.
    static thread_local std::map<std::string, std::string> printer_type_cache;
    const auto cached = printer_type_cache.find(type_str);
    if (cached != printer_type_cache.end())
        return cached->second;
    const auto result = printer_config_value(type_str, "printer_type");
    if (!result.empty()) {
        printer_type_cache.emplace(type_str, result);
        return result;
    }
    return type_str;
}

int get_flag_bits(const std::string& value, int start, int count = 1)
{
    try {
        const auto decimal = std::stoull(value, nullptr, 16);
        return (decimal >> start) & ((1ULL << count) - 1);
    } catch (...) {
        return 0;
    }
}

std::string facade_state(std::string state)
{
    // GUI/DeviceManager.cpp, MachineObject's Bambu print states, mapped to PrinterQtFacade.
    if (state == "RUNNING") return "printing";
    if (state == "PREPARE" || state == "SLICING") return "busy";
    if (state == "FINISH") return "completed";
    if (state == "FAILED") return "error";
    if (state == "IDLE") return "ready";
    return state;
}
} // namespace

// GUI/DeviceCore/DevManager.cpp, DeviceManager::on_machine_alive. One agent owns
// the LAN records. The cloud list and saved credentials stay with their existing owners.
void on_machine_alive(std::map<std::string, Discovery>& machines, const std::string& json_str)
{
    try {
        json j = json::parse(json_str);
        std::string dev_name         = j["dev_name"].get<std::string>();
        std::string dev_id           = j["dev_id"].get<std::string>();
        std::string dev_ip           = j["dev_ip"].get<std::string>();
        std::string printer_type_str = j["dev_type"].get<std::string>();
        std::string printer_signal   = j["dev_signal"].get<std::string>();
        std::string connect_type     = j["connect_type"].get<std::string>();
        std::string bind_state       = j["bind_state"].get<std::string>();

        if (connect_type == "farm") {
            connect_type = "lan";
            bind_state = "free";
        }

        std::string sec_link;
        std::string ssdp_version;
        std::string connection_name;
        if (j.contains("sec_link")) sec_link = j["sec_link"].get<std::string>();
        if (j.contains("ssdp_version")) ssdp_version = j["ssdp_version"].get<std::string>();
        if (j.contains("connection_name")) connection_name = j["connection_name"].get<std::string>();

        if (dev_id.empty() || dev_ip.empty())
            return;
        auto [entry, inserted] = machines.try_emplace(dev_id);
        auto& obj = entry->second;
        const auto oldIp = obj.device.ip;
        if (inserted) {
            obj.device.deviceId = dev_id;
            obj.device.route = PrinterCore::DeviceRoute::LocalNetwork;
            obj.device.ip = dev_ip;
            obj.dev_connection_name = connection_name;
        } else if (obj.device.ip != dev_ip) {
            if (connection_name.empty()) {
                obj.device.ip = dev_ip;
            } else if (obj.dev_connection_name.empty() || obj.dev_connection_name == connection_name) {
                if (obj.dev_connection_name.empty())
                    obj.dev_connection_name = connection_name;
                obj.device.ip = dev_ip;
            }
        }
        obj.device.name = dev_name;
        obj.device.model = _parse_printer_type(printer_type_str);
        obj.wifi_signal = printer_signal;
        obj.dev_connection_type = connect_type;
        obj.bind_state = bind_state;
        obj.bind_sec_link = sec_link;
        obj.bind_ssdp_version = ssdp_version;
        // U0 firmware.
        if (!inserted && obj.dev_connection_type.empty() && obj.bind_state.empty())
            obj.bind_state = "free";
        if (oldIp != obj.device.ip || !obj.is_lan_mode_printer() || !obj.is_avaliable())
            obj.access_code.clear();
        obj.device.online = true;
    } catch (...) {
    }
}

Machine::Machine(const PrinterCore::Device& device, int& sequence, Publish publish)
    : printer_type(device.model), m_sequence_id(sequence), m_publish(std::move(publish))
{
    m_status.deviceId = device.deviceId;
    m_status.name = device.name;
    m_status.ip = device.ip;
}

// GUI/DeviceManager.cpp, MachineObject::parse_json, check_version_valid,
// get_printer_series and parse_version.
void Machine::parse_version(json& message, bool& retry)
{
    if (!message.contains("info") || !message["info"].is_object())
        return;
    try {
        const auto& info = message["info"];
        if (info.value("command", std::string{}) != "get_version")
            return;
        struct ModuleVersion {
            std::string software;
            bool hasSerial;
        };
        std::map<std::string, ModuleVersion> modules;
        for (const auto& module : info.value("module", json{})) {
            const auto name = module.at("name").get<std::string>();
            const auto version = module.value("sw_ver", std::string{});
            const bool hasSerial = !module.value("sn", std::string{}).empty();
            modules.try_emplace(name, ModuleVersion{version, hasSerial}); // store_version_info keeps the first name.
        }
        const bool valid = std::all_of(modules.begin(), modules.end(), [](const auto& entry) {
            const auto& [name, version] = entry;
            return !version.software.empty() && (version.hasSerial || name == "ota" || name == "xm");
        });
        if (valid)
            get_version_retry = 0;
        else if (get_version_retry-- >= 0 && info.value("result", std::string{}) != "fail")
            retry = true;

        auto version = modules.find("ota");
        if (version == modules.end()) {
            const auto series = printer_config_value(printer_type, "printer_series");
            version = modules.find(series == "series_x1" || series == "series_o" ? "rv1126" : "esp32");
        }
        m_status.firmware = version == modules.end() ? std::string{} : version->second.software;
        if (!m_status.firmware.empty() && print_json.load_compatible_settings(printer_type, m_status.firmware)) {
            message.clear();
            print_json.diff2all(json{}, message);
        }
    } catch (...) {
    }
}

// GUI/DeviceManager.cpp, MachineObject::parse_json reads a non-empty system.access_code.
bool Machine::read_access_code(const json& system, std::string& accessCode)
{
    if (!system.is_object() || system.value("command", json{}) != "get_access_code")
        return false;
    // The Orca handler allows a response without sequence_id. Verify the echo when supplied.
    const auto sequence = system.find("sequence_id");
    const auto code = system.find("access_code");
    if (!m_accessCodeSequence.empty() && code != system.end() && code->is_string() &&
        !code->get_ref<const std::string&>().empty() && system.value("result", json{}) != "fail" &&
        (sequence == system.end() || *sequence == m_accessCodeSequence ||
         (sequence->is_number_integer() && sequence->dump() == m_accessCodeSequence))) {
        accessCode = code->get<std::string>();
        m_accessCodeSequence.clear();
    }
    return true;
}

// GUI/DeviceManager.cpp, MachineObject::parse_json. Extract the full/diff restore and
// push_status branches feeding GPlatform. wx notifications and unprojected subsystems
// are left in Orca.
Machine::Message Machine::parse_json(std::string payload, bool statusAllowed, std::string& accessCode, bool& retryVersion)
{
    try {
        json j_pre;
        try {
            j_pre = json::parse(payload);
        } catch (...) {
            sanitizeToUtf8(payload);
            j_pre = json::parse(payload);
        }
        if (j_pre.is_object() && j_pre.contains("event") && j_pre["event"].is_object() &&
            j_pre["event"].contains("event") && j_pre["event"]["event"].is_string() &&
            j_pre["event"]["event"].get<std::string>() == "client.disconnected")
            return Message::Disconnected;

        if (j_pre.contains("system") && read_access_code(j_pre["system"], accessCode))
            j_pre.erase("system"); // Never retain credentials in the full or differential status baseline.
        if (!statusAllowed)
            return Message::Ignored;

        bool restored_json = false;
        bool push_status = false;
        json j;
        if (j_pre.contains("print")) {
            auto& print = j_pre["print"];
            if (print.contains("command") && print["command"].get<std::string>() == "push_status") {
                push_status = true;
                if (print.contains("msg")) {
                    if (print["msg"].get<int>() == 0) {
                        if (!printer_type.empty())
                            print_json.load_compatible_settings(printer_type, "");
                        print_json.diff2all_base_reset(j_pre);
                    } else if (print["msg"].get<int>() == 1) {
                        if (print_json.diff2all(j_pre, j) == 0)
                            restored_json = true;
                        else
                            return print_json.is_need_request() ? Message::RequestFull : Message::Ignored;
                    } else {
                        return Message::Ignored;
                    }
                } else {
                    if (!printer_type.empty())
                        print_json.load_compatible_settings(printer_type, "");
                    print_json.diff2all_base_reset(j_pre);
                }
            }
        }
        if (!restored_json)
            j = j_pre;
        parse_version(j, retryVersion);

        if (!j.contains("print") || !j["print"].contains("command") ||
            j["print"]["command"].get<std::string>() != "push_status")
            return Message::Ignored;

        const auto& jj = j["print"];
        // MachineObject::parse_json refreshes the module versions when online.version changes.
        if (const auto online = jj.find("online"); online != jj.end() && online->is_object()) {
            const auto version = online->find("version");
            if (version != online->end() && version->is_number_integer() && version->get<int>() != online_version) {
                online_version = version->get<int>();
                command_get_version();
            }
        }
        if (jj.contains("mc_percent"))
            update_print_progress(jj["mc_percent"]);
        if (jj.contains("mc_remaining_time")) {
            if (jj["mc_remaining_time"].is_string())
                m_status.estimatedTimeSeconds = std::stoi(j["print"]["mc_remaining_time"].get<std::string>()) * 60.0;
            else if (jj["mc_remaining_time"].is_number_integer())
                m_status.estimatedTimeSeconds = j["print"]["mc_remaining_time"].get<int>() * 60.0;
        }
        if (jj.contains("print_error") && jj["print_error"].is_number()) {
            const int print_error = jj["print_error"].get<int>();
            m_status.errorCode = print_error > 0 ? std::to_string(print_error) : std::string{};
        }
        if (jj.contains("gcode_state"))
            m_status.state = facade_state(jj["gcode_state"].get<std::string>());
        if (jj.contains("job_id")) {
            // DeviceCore/DevUtil.cpp, DevJsonValParser::get_longlong_val.
            const auto& job = jj["job_id"];
            if (job.is_number())
                m_status.jobId = std::to_string(job.get<long long>());
            else if (job.is_string())
                m_status.jobId = job.get<std::string>();
        }
        if (jj.contains("printer_type"))
            printer_type = _parse_printer_type(jj["printer_type"].get<std::string>());
        if (jj.contains("layer_num"))
            m_status.currentLayer = jj["layer_num"].get<int>();
        m_status.totalLayers = jj.contains("total_layer_num") ? jj["total_layer_num"].get<int>() : 0;
        if (jj.contains("gcode_file"))
            m_status.fileName = jj["gcode_file"].get<std::string>();

        // DeviceCore/DevBed.cpp, DevBed::ParseV1_0 and DevExtruderSystem.cpp,
        // ExtderSystemParser::ParseV1_0 (legacy single-extruder temperatures).
        if (jj.contains("bed_temper") && jj["bed_temper"].is_number())
            m_status.bedTemperature = jj["bed_temper"].get<float>();
        if (jj.contains("bed_target_temper") && jj["bed_target_temper"].is_number())
            m_status.targetBedTemperature = jj["bed_target_temper"].get<float>();
        if (m_totalExtruders == 1) {
            if (jj.contains("nozzle_temper") && jj["nozzle_temper"].is_number())
                m_status.nozzleTemperature = jj["nozzle_temper"].get<float>();
            if (jj.contains("nozzle_target_temper") && jj["nozzle_target_temper"].is_number())
                m_status.targetNozzleTemperature = jj["nozzle_target_temper"].get<float>();
        }

        try {
            if (jj.contains("lights_report") && jj["lights_report"].is_array()) {
                for (auto it = jj["lights_report"].begin(); it != jj["lights_report"].end(); it++) {
                    if ((*it)["node"].get<std::string>().compare("chamber_light") == 0) {
                        const auto effect = _light_effect_parse((*it)["mode"].get<std::string>());
                        m_status.controls.light = effect != LIGHT_EFFECT_UNKOWN;
                        m_status.lightOn = effect == LIGHT_EFFECT_ON || effect == LIGHT_EFFECT_FLASHING;
                    }
                }
            }
        } catch (...) {
        }

        // MachineObject::parse_new_info, check_enable_np and DevBed::ParseV2_0.
        if (jj.contains("cfg") && jj.contains("fun") && jj.contains("aux") && jj.contains("stat")) {
            const std::string cfg = jj["cfg"].get<std::string>();
            if (!cfg.empty()) {
                m_status.controls.light = true;
                m_status.lightOn = get_flag_bits(cfg, 7) == 1;
            }
            const std::string stat = jj["stat"].get<std::string>();
            if (!stat.empty())
                m_lamp_close_recheck = get_flag_bits(stat, 36) == 1;
            if (jj.contains("device")) {
                const auto& device = jj["device"];
                if (device.contains("bed_temp") && device["bed_temp"].is_number()) {
                    const auto bed_temp_bits = static_cast<unsigned long long>(device["bed_temp"].get<int>());
                    m_status.bedTemperature = bed_temp_bits & 0xffffULL;
                    m_status.targetBedTemperature = (bed_temp_bits >> 16) & 0xffffULL;
                }
                // DevExtruderSystem::ParseV2_0 and StatusPanel's primary nozzle display.
                if (const auto extruder = device.find("extruder"); extruder != device.end() && extruder->is_object()) {
                    const auto state = extruder->find("state");
                    if (state != extruder->end() && state->is_number_integer())
                        m_totalExtruders = state->get<unsigned>() & 0xfU;
                    const auto records = extruder->find("info");
                    if (records != extruder->end() && records->is_array()) {
                        for (const auto& record : *records) {
                            if (record.is_object() && record.value("id", json{}) == 0 &&
                                record.contains("temp") && record["temp"].is_number_integer()) {
                                const auto temp = record["temp"].get<unsigned>();
                                m_status.nozzleTemperature = temp & 0xffffU;
                                m_status.targetNozzleTemperature = temp >> 16;
                                break;
                            }
                        }
                    }
                }
            }
        }
        return push_status ? Message::Status : Message::Ignored;
    } catch (...) {
        return Message::Ignored;
    }
}

int Machine::publish_json(const json& data, int qos, int flag)
{
    return m_publish(data.dump(), qos, flag);
}

// GUI/DeviceManager.cpp, MachineObject::update_print_progress and status request methods.
void Machine::update_print_progress(const json& value)
{
    if (value.is_string()) {
        const std::string progress = value.get<std::string>();
        int              parsed_progress;
        const auto       result = std::from_chars(progress.data(), progress.data() + progress.size(), parsed_progress);
        if (result.ec != std::errc{} || result.ptr != progress.data() + progress.size())
            return;
        mc_print_percent = parsed_progress;
    } else if (value.is_number_integer())
        mc_print_percent = value.get<int>();
    else
        return;

    m_status.progress = mc_print_percent;
}

int Machine::command_get_version(bool with_retry)
{
    json j;
    j["info"]["sequence_id"] = std::to_string(Machine::m_sequence_id++);
    j["info"]["command"] = "get_version";
    if (with_retry)
        get_version_retry = 10; // GET_VERSION_RETRYS
    return this->publish_json(j, 1);
}

int Machine::command_get_access_code()
{
    json j;
    m_accessCodeSequence = std::to_string(Machine::m_sequence_id++);
    j["system"]["sequence_id"] = m_accessCodeSequence;
    j["system"]["command"] = "get_access_code";

    const int result = this->publish_json(j);
    if (result != 0)
        m_accessCodeSequence.clear();
    return result;
}

int Machine::command_request_push_all(bool request_now)
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_request_push);

    constexpr auto request_push_min_time = 3000;
    if (diff.count() < request_push_min_time && !request_now)
        return -1;
    last_request_push = std::chrono::system_clock::now();

    json j;
    j["pushing"]["sequence_id"] = std::to_string(Machine::m_sequence_id++);
    j["pushing"]["command"]     = "pushall";
    j["pushing"]["version"]     =  1;
    j["pushing"]["push_target"] =  1;
    return this->publish_json(j);
}

// GUI/DeviceCore/DevLamp.cpp, DevLamp.h and DevLampCtrl.cpp.
Machine::LIGHT_EFFECT Machine::_light_effect_parse(std::string effect_str)
{
    if (effect_str.compare("on") == 0)
        return LIGHT_EFFECT_ON;
    else if (effect_str.compare("off") == 0)
        return LIGHT_EFFECT_OFF;
    else if (effect_str.compare("flashing") == 0)
        return LIGHT_EFFECT_FLASHING;

    return LIGHT_EFFECT_UNKOWN;
}

std::string Machine::_light_effect_str(LIGHT_EFFECT effect)
{
    switch (effect)
    {
    case LIGHT_EFFECT_ON:
        return "on";
    case LIGHT_EFFECT_OFF:
        return "off";
    case LIGHT_EFFECT_FLASHING:
        return "flashing";
    default:
        return "unknown";
    }
    return "unknown";
}

int Machine::CtrlSetChamberLight(bool on, bool& outcomeUnknown)
{
    const auto effect = on ? LIGHT_EFFECT_ON : LIGHT_EFFECT_OFF;
    const int first = command_set_chamber_light(effect);
    const int second = command_set_chamber_light2(effect);
    // Orca sends both. Report partial acceptance through GPlatform's command outcome.
    outcomeUnknown = (first == 0) != (second == 0);
    return first != 0 ? first : second;
}

int Machine::command_set_chamber_light(LIGHT_EFFECT effect, int on_time, int off_time, int loops, int interval)
{
    json j;
    j["system"]["command"] = "ledctrl";
    j["system"]["led_node"] = "chamber_light";
    j["system"]["sequence_id"] = std::to_string(Machine::m_sequence_id++);
    j["system"]["led_mode"] = _light_effect_str(effect);
    j["system"]["led_on_time"] = on_time;
    j["system"]["led_off_time"] = off_time;
    j["system"]["loop_times"] = loops;
    j["system"]["interval_time"] = interval;
    return publish_json(j);
}

int Machine::command_set_chamber_light2(LIGHT_EFFECT effect, int on_time, int off_time, int loops, int interval)
{
    json j;
    j["system"]["command"] = "ledctrl";
    j["system"]["led_node"] = "chamber_light2";
    j["system"]["sequence_id"] = std::to_string(Machine::m_sequence_id++);
    j["system"]["led_mode"] = _light_effect_str(effect);
    j["system"]["led_on_time"] = on_time;
    j["system"]["led_off_time"] = off_time;
    j["system"]["loop_times"] = loops;
    j["system"]["interval_time"] = interval;
    return publish_json(j);
}

} // namespace GPlatform::Printer::OrcaBambu
