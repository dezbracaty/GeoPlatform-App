// SPDX-License-Identifier: AGPL-3.0-only
// OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365), src/slic3r/Utils/json_diff.cpp.
// Receive-side methods. Use the app's bundled printer tables and omit payload logging.
#include "OrcaBambuDevice.hpp"

#include <QFile>

namespace GPlatform::Printer::OrcaBambu {
using json = nlohmann::json;

json load_printer_config(const std::string& type)
{
    // Model IDs come from discovery and telemetry. Only allow local resource basenames.
    if (type.empty() || type.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos)
        return {};
    QFile file(QStringLiteral(":/gplatform/bambu/printers/") + QString::fromStdString(type) + QStringLiteral(".json"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto data = file.readAll();
    return json::parse(data.begin(), data.end());
}

bool json_diff::load_compatible_settings(std::string const &type, std::string const &version)
{
    // Reload on empty type and version
    if (!type.empty() || !version.empty()) {
        std::string type2    = type.empty() ? printer_type : type;
        std::string version2 = version.empty() ? printer_version : version;
        if (type2 == printer_type && version2 == printer_version)
            return false;
        printer_type    = type2;
        printer_version = version2;
    }
    settings_base.clear();
    try {
        const auto versions = load_printer_config(printer_type);
        if (!versions.is_object())
            return false;
        for (auto iter = versions.begin(); iter != versions.end(); ++iter) {
            if (iter.key() > printer_version)
                break;
            merge_objects(*iter, settings_base);
        }
        if (!full_message.empty())
            diff2all_base_reset(full_message);
        return true;
    } catch (...) {
    }
    return false;
}

int json_diff::restore_objects(json const &in, json &out, json const &base)
{
    for (auto& el: base.items()) {
        /*element not in input json,
          use base element to restore*/
        if (!in.contains(el.key()) ) {
            out[el.key()] = el.value();
            /*
            BBL_LOG_INFO("json_c restore compressed key " << el.key()
                        << " type: "  << el.value().type_name()
                        << " value: " << el.value());
            */
            continue;
        }

        /*element in both base and input, but json type changed
           use input to restore*/
        if (el.value().type() != in[el.key()].type() ){
            out[el.key()] = in[el.key()];
            continue;
        }

        /*element in both base and input, it is a object
          recursive until basic type*/
        if (el.value().is_object()) {
            json recur_out;
            int recur_ret = restore_objects(
                              in[el.key()], recur_out, el.value());
            if (recur_ret == 0) {
                out[el.key()] = recur_out;
            }
            continue;
        }

        /*element in both base and input, but value changed
          use input to restore*/
        if (el.value() != in[el.key()]) {
            out[el.key()] = in[el.key()];
            continue;
        }
        /*element in both base and input,value is same
          use base to restore*/
        out[el.key()] = el.value();
    }

    if (out.empty())
        return  -1;

    return 0;
}

int json_diff::restore_append_objects(json const &in, json &out)
{
    /*a new element comming, but be recoreded in base
      need be added to output*/
    for (auto& el: in.items()) {

        if (!out.contains(el.key()) ) {
            out[el.key()] = el.value();
            continue;
        }

        if (el.value().is_object()) {
            int recur_ret =
                     restore_append_objects(el.value(), out[el.key()]);
            if (recur_ret != 0) {
                return recur_ret;
            }
        }
    }
    return 0;
}

void json_diff::merge_objects(json const &in, json &out)
{
    for (auto &el : in.items()) {
        if (!out.contains(el.key())) {
            out[el.key()] = el.value();
            continue;
        }
        if (el.value().is_object()) {
            merge_objects(el.value(), out[el.key()]);
            continue;
        }
        out[el.key()] = el.value();
    }
}

int json_diff::diff2all(json const &in, json &out)
{
    if (!diff2all_base.empty()) {
        int ret = restore_objects(in, out, diff2all_base);
        if (ret < 0) {
            decode_error_count++;
            return ret;
        }
    } else {
        decode_error_count++;
        return -1;
    }
    restore_append_objects(in, out);
    diff2all_base = out;
    decode_error_count = 0;
    return 0;
}

bool json_diff::is_need_request()
{
    if (decode_error_count > 5) {
        return true;
    }
    return false;
}

int json_diff::diff2all_base_reset(json &base)
{
    full_message = base;
    if (!settings_base.empty()) {
        merge_objects(settings_base, base);
    }
    diff2all_base = base;
    return 0;
}

} // namespace GPlatform::Printer::OrcaBambu
