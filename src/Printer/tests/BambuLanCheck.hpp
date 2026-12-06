#pragma once

bool printerCompatibilityCheck()
{
    using GPlatform::Printer::OrcaBambu::json_diff;
    using GPlatform::Printer::OrcaBambu::load_printer_config;
    using nlohmann::json;
    const auto model = load_printer_config("O1C");
    if (!require(QFile::exists(":/gplatform/bambu/printers/version.txt")
                 && model.is_object() && model.contains("00.00.00.00")
                 && model["00.00.00.00"]["printer_series"] == "series_o",
                 "the pinned Qt printer model resources are missing"))
        return false;

    json_diff decoder;
    auto full = json::parse(R"({"print":{"command":"push_status","mc_percent":17}})");
    if (!require(decoder.load_compatible_settings("BL-P002", "01.05.06.04")
                 && decoder.diff2all_base_reset(full) == 0 && full["print"]["support_mqtt_alive"] == false,
                 "the X1 baseline did not use the original compatibility table below the firmware cutoff"))
        return false;
    json delta = json::parse(R"({"print":{"mc_percent":51}})");
    json restored;
    if (!require(decoder.load_compatible_settings("BL-P002", "01.05.06.05")
                 && decoder.diff2all(delta, restored) == 0 && restored["print"]["support_mqtt_alive"] == true
                 && restored["print"]["support_tunnel_mqtt"] == false && restored["print"]["mc_percent"] == 51,
                 "the original firmware overlay did not update and restore the full status baseline"))
        return false;
    restored.clear();
    if (!require(decoder.load_compatible_settings("BL-P002", "01.05.06.06")
                   && decoder.diff2all(delta, restored) == 0 && restored["print"]["support_tunnel_mqtt"] == true,
                   "the next firmware overlay was not applied at its own version cutoff"))
        return false;

    json_diff withoutBaseline;
    for (int attempts = 1; attempts <= 6; ++attempts) {
        if (!require(withoutBaseline.diff2all(delta, restored) == -1 &&
                     withoutBaseline.is_need_request() == (attempts == 6),
                     "the original missing-baseline threshold for requesting a full status changed"))
            return false;
    }
    return true;
}

bool lanCheck(GPlatform::Printer::PrinterQtFacade& facade, const QDir& installation)
{
    using GPlatform::Printer::PrinterQtFacade;
    using Slic3r::ConnectStatusLost;
    using Slic3r::ConnectStatusOk;
    if (!printerCompatibilityCheck())
        return false;
    const QDir plugins(installation.filePath("plugins"));
    const auto files = plugins.entryList({"*bambu_networking_02.08.04.99.*"}, QDir::Files);
    if (!require(files.size() == 1, "the LAN regression requires the versioned native fixture"))
        return false;
    QLibrary fixture(plugins.filePath(files.first()));
    const auto calls = reinterpret_cast<std::vector<std::string>(*)()>(fixture.resolve("bambu_fixture_lan_calls"));
    const auto status = reinterpret_cast<bool(*)(std::size_t, std::string, std::string)>(fixture.resolve("bambu_fixture_lan_message"));
    const auto connect = reinterpret_cast<bool(*)(std::size_t, int, std::string)>(fixture.resolve("bambu_fixture_lan_connect_result"));
    if (!require(calls && status && connect, "the SDK fixture lacks LAN callbacks"))
        return false;

    const auto count = [calls](const std::string& value) {
        const auto entries = calls();
        return std::count(entries.begin(), entries.end(), value);
    };
    const auto light = [calls] {
        QList<QJsonObject> commands;
        for (const auto& line : calls()) {
            const auto json = line.find('{');
            if (json == std::string::npos)
                continue;
            const auto data = QJsonDocument::fromJson(QByteArray::fromStdString(line.substr(json))).object();
            const auto command = data.value("system").toObject();
            if (command.value("command") == "ledctrl")
                commands.append(command);
        }
        return commands;
    };
    const auto lightPair = [](const QList<QJsonObject>& commands, int offset, const QString& mode) {
        if (commands.size() != offset + 2)
            return false;
        int previousSequence = -1;
        for (int i = 0; i < 2; ++i) {
            const auto& message = commands.at(offset + i);
            bool sequenceOk = false;
            const auto sequence = message.value("sequence_id").toString().toInt(&sequenceOk);
            if (!sequenceOk || sequence < 20000 || (i && sequence != previousSequence + 1)
                || message.value("led_node") != (i ? "chamber_light2" : "chamber_light")
                || message.value("led_mode") != mode || message.value("led_on_time") != 500
                || message.value("led_off_time") != 500 || message.value("loop_times") != 1
                || message.value("interval_time") != 1000)
                return false;
            previousSequence = sequence;
        }
        return true;
    };
    const QString a = "bambu/lan/fixture-a";
    const QString b = "bambu/lan/fixture-b";
    facade.startDiscovery();
    if (!require(waitFor([&] { return !facade.deviceInfo("bambu/lan/fixture-carbon").isEmpty(); })
                 && !facade.deviceInfo(a).isEmpty() && !facade.deviceInfo(b).isEmpty()
                 && facade.deviceInfo(a).value("ip") == "192.0.2.11"
                 && facade.deviceInfo(a).value("model") == "BL-P002"
                 && facade.deviceInfo(b).value("model") == "C12"
                 && facade.deviceInfo("bambu/lan/fixture-carbon").value("model") == "BL-P001"
                 && facade.deviceInfo("bambu/lan/fixture-cloud").isEmpty()
                 && facade.deviceInfo("bambu/lan/fixture-incomplete").isEmpty()
                 && count("passive-discovery") == 1 && count("connect:fixture-a") == 0,
                 "SSDP fields, farm mode, discovery isolation or passive discovery differ from Orca"))
        return false;
    if (!require(waitForCloud(facade, PrinterQtFacade::DiscoveryError) && facade.signedIn(),
                 "the fixture did not retain the account after its cloud list failed"))
        return false;
    if (!require(facade.connectDevice(a) && waitFor([&] { return facade.deviceAccessRequired(); })
                 && count("connect:fixture-a") == 0,
                 "selecting a discovered LAN device did not request explicit authorization"))
        return false;
    facade.provideDeviceAccess("incorrect-fixture-code");
    if (!require(waitFor([&] { return count("connect:fixture-a") == 1 && facade.deviceAccessRequired(); })
                 && !facade.connected() && !facade.statusFresh(), "an invalid access code enabled the device"))
        return false;
    facade.provideDeviceAccess("fixture-code");
    if (!require(waitFor([&] { return facade.connected() && facade.selectedDeviceId() == a && count("lan-cert:fixture-a") == 1; })
                 && !facade.deviceCapabilities().value("light").toBool(),
                 "LAN success or certificate installation was lost, or controls appeared before telemetry"))
        return false;
    const auto startup = calls();
    const auto has = [&startup](const std::string& token) {
        return std::any_of(startup.begin(), startup.end(), [&token](const auto& line) {
            return line.find(token) != std::string::npos;
        });
    };
    if (!require(has(R"(fixture-a:0:0:{"pushing":{"command":"pushall","push_target":1,"sequence_id":)")
                 && has(R"(fixture-a:1:0:{"info":{"command":"get_version","sequence_id":)")
                 && has(R"(fixture-a:0:0:{"system":{"command":"get_access_code","sequence_id":)"),
                 "the initial read commands did not preserve Orca's native arguments"))
        return false;

    const auto accessSequence = [calls](const std::string& device = "fixture-a") {
        std::string sequence;
        const auto prefix = device + ":0:0:{";
        for (const auto& line : calls()) {
            if (line.rfind(prefix, 0) != 0)
                continue;
            const auto data = QJsonDocument::fromJson(QByteArray::fromStdString(line.substr(line.find('{')))).object();
            const auto system = data.value("system").toObject();
            if (system.value("command") == "get_access_code")
                sequence = system.value("sequence_id").toString().toStdString();
        }
        return sequence;
    };
    const auto accessResult = [](const std::string& sequence, const char* code, const char* result = "success") {
        return nlohmann::json{{"system", {{"command", "get_access_code"}, {"sequence_id", sequence},
                                            {"access_code", code}, {"result", result}}}}.dump();
    };
    const auto sequence = accessSequence();
    if (!require(!sequence.empty()
                 && status(0, "fixture-a", accessResult(sequence, "fixture-stale"))
                 && status(1, "fixture-b", accessResult(sequence, "fixture-foreign"))
                 && status(1, "fixture-a", accessResult("0", "fixture-other-request"))
                 && status(1, "fixture-a", accessResult(sequence, "fixture-failed", "fail"))
                 && status(1, "fixture-a", accessResult(sequence, ""))
                 && status(1, "fixture-a", accessResult(sequence, "fixture-readback")),
                 "the native fixture could not dispatch the access-code response cases"))
        return false;

    // Minimal sanitized status samples with fixture-only job identity and filenames.
    constexpr auto version = R"({"info":{"command":"get_version","module":[{"name":"rv1126","sw_ver":"01.02.03.04","sn":"fixture-soc"}]}})";
    constexpr auto full = R"({"print":{"command":"push_status","msg":0,"gcode_state":"IDLE","job_id":"fixture-job","gcode_file":"fixture.3mf","mc_percent":"17","mc_remaining_time":"2","layer_num":4,"total_layer_num":16,"bed_temper":22.25,"bed_target_temper":50,"nozzle_temper":27.5,"nozzle_target_temper":200,"lights_report":[{"node":"chamber_light","mode":"off"}],"online":{"version":1}}})";
    constexpr auto delta = R"({"print":{"command":"push_status","msg":1,"mc_percent":51,"mc_remaining_time":1,"nozzle_temper":139.5,"lights_report":[{"node":"chamber_light","mode":"on"}],"cfg":"","fun":"","aux":"","stat":"1000000000"}})";
    constexpr auto late = R"({"print":{"command":"push_status","gcode_state":"RUNNING","nozzle_temper":299,"lights_report":[{"node":"chamber_light","mode":"on"}]}})";
    constexpr auto noLight = R"({"print":{"command":"push_status","gcode_state":"IDLE","bed_temper":24.25}})";
    constexpr auto lit = R"({"print":{"command":"push_status","gcode_state":"IDLE","bed_temper":24.25,"lights_report":[{"node":"chamber_light","mode":"on"}]}})";

    const auto versionRequests = [calls] {
        const auto entries = calls();
        return std::count_if(entries.begin(), entries.end(), [](const auto& line) {
            return line.rfind(R"(fixture-a:1:0:{"info":{"command":"get_version")", 0) == 0;
        });
    };
    const auto initialVersionRequests = versionRequests();
    status(1, "fixture-a", R"({"info":{"command":"get_version","module":[{"name":"rv1126"}]}})");
    if (!require(waitFor([&] { return versionRequests() == initialVersionRequests + 1; }) && !facade.statusFresh(),
                 "an incomplete firmware response did not retry, or falsely advanced status freshness"))
        return false;
    status(1, "fixture-a", version);
    status(1, "fixture-a", full);
    if (!require(waitFor([&] { return facade.jobStatusFresh(); }) && facade.nozzleTemperature() == 27.5
                 && facade.targetNozzleTemperature() == 200 && facade.bedTemperature() == 22.25
                 && facade.remainingTime() == "00:02" && facade.printProgress() == 17
                 && facade.deviceDetails().value("firmware") == "01.02.03.04"
                 && versionRequests() == initialVersionRequests + 2
                 && facade.deviceCapabilities().value("light").toBool()
                 && !facade.deviceCapabilities().value("nozzle").toBool()
                 && !facade.deviceCapabilities().value("bed").toBool(),
                 "full push-status did not populate read-only telemetry and proven light support"))
        return false;
    facade.controlDevice("nozzle", 200);
    facade.controlDevice("light", 1);
    if (!require(waitFor([&] { return !facade.deviceControlBusy(); }) && lightPair(light(), 0, "on"),
                 "one light action did not emit both original on messages exactly once"))
        return false;
    int statusEvents = 0;
    QObject receiver;
    QObject::connect(&facade, &PrinterQtFacade::statusChanged, &receiver, [&] { ++statusEvents; });
    status(0, "fixture-a", late); // Callback copied by the failed access-code attempt.
    status(1, "fixture-a", delta);
    if (!require(waitFor([&] { return facade.nozzleTemperature() == 139.5; })
                 && statusEvents == 1 && facade.bedTemperature() == 22.25 && facade.printProgress() == 51
                 && versionRequests() == initialVersionRequests + 2
                 && facade.remainingTime() == "00:01" && facade.jobFileName() == "fixture.3mf"
                 && facade.deviceDetails().value("lightOn").toBool()
                 && facade.deviceDetails().value("lightCloseRecheck").toBool(),
                 "delta restore dropped the baseline or the light confirmation capability"))
        return false;
    facade.controlDevice("light", 0);
    if (!require(!facade.deviceControlBusy() && light().size() == 2
                 && !facade.deviceControlError().isEmpty(), "lamp-off recheck was bypassed"))
        return false;
    const auto firstLightTarget = facade.lightControlTarget();
    facade.controlDevice("light", 0, {}, firstLightTarget);
    if (!require(!firstLightTarget.isEmpty() && waitFor([&] { return !facade.deviceControlBusy(); })
                 && lightPair(light(), 2, "off"),
                 "one confirmed light action did not emit both original off messages exactly once"))
        return false;

    if (!require(facade.connectDevice(b) && waitFor([&] { return facade.deviceAccessRequired(); })
                 && !facade.statusFresh(), "switching did not retire the previous device"))
        return false;
    facade.provideDeviceAccess("sdk-error");
    if (!require(waitFor([&] { return facade.connectionState() == PrinterQtFacade::ConnectionError; })
                 && !facade.connected(), "an immediate SDK failure did not fail the attempt"))
        return false;
    if (!require(facade.connectDevice(b) && waitFor([&] { return facade.deviceAccessRequired(); }),
                 "the second device could not be retried"))
        return false;
    facade.provideDeviceAccess("fixture-code");
    if (!require(waitFor([&] { return facade.connected() && facade.selectedDeviceId() == b; }),
                 "the authorized second printer did not connect"))
        return false;
    status(1, "fixture-a", late);
    status(3, "fixture-b", noLight);
    if (!require(waitFor([&] { return facade.statusFresh(); }) && facade.selectedDeviceId() == b
                 && facade.bedTemperature() == 24.25 && !facade.deviceCapabilities().value("light").toBool(),
                 "device switch inherited stale telemetry or write capability"))
        return false;

    status(3, "fixture-b", lit);
    if (!require(waitFor([&] { return facade.deviceDetails().value("lightOn").toBool(); })
                 && facade.deviceControlsReady(), "fixture B did not report a controllable chamber light"))
        return false;
    const auto secondLightTarget = facade.lightControlTarget();
    facade.controlDevice("light", 0, {}, firstLightTarget);
    if (!require(!secondLightTarget.isEmpty() && secondLightTarget != firstLightTarget
                 && !facade.deviceControlBusy() && light().size() == 4,
                 "a confirmation from the first printer dispatched to the second printer"))
        return false;

    if (!require(facade.disconnectDevice() && connect(3, ConnectStatusOk, "fixture-b")
                 && status(3, "fixture-b", late) && !facade.connected() && !facade.statusFresh()
                 && facade.lightControlTarget().isEmpty(),
                 "explicit disconnect did not invalidate the session"))
        return false;
    if (!require(facade.reconnectDevice() && waitFor([&] { return facade.deviceAccessRequired(); }),
                 "the disconnected device could not be connected again"))
        return false;
    facade.provideDeviceAccess("fixture-code");
    if (!require(waitFor([&] { return facade.connected(); }), "reconnect did not settle"))
        return false;
    status(3, "fixture-b", late);
    connect(3, ConnectStatusLost, "fixture-b");
    status(4, "fixture-b", R"({"info":{"command":"get_version","module":[{"name":"esp32","sw_ver":"01.03.50.01","sn":"fixture-esp"}]}})");
    status(4, "fixture-b", noLight);
    if (!require(waitFor([&] { return facade.statusFresh(); }) && facade.connected()
                 && facade.bedTemperature() == 24.25 && !facade.deviceCapabilities().value("light").toBool()
                 && facade.deviceDetails().value("firmware") == "01.03.50.01",
                 "old callbacks crossed a same-device reconnect"))
        return false;
    status(4, "fixture-b", R"({"print":{"command":"push_status","gcode_state":"IDLE","cfg":"80","fun":"","aux":"","stat":"1000000000","device":{"bed_temp":3276826,"extruder":{"state":2,"info":[{"id":0,"temp":13107339},{"id":1,"temp":14418072}]}}}})");
    if (!require(waitFor([&] { return facade.deviceDetails().value("lightOn").toBool(); })
                 && facade.deviceControlsReady() && facade.nozzleTemperature() == 139
                 && facade.targetNozzleTemperature() == 200 && facade.bedTemperature() == 26
                 && facade.targetBedTemperature() == 50
                 && facade.deviceDetails().value("lightCloseRecheck").toBool(),
                 "packed lamp flags, primary nozzle or bed telemetry were not projected"))
        return false;
    const auto reconnectedLightTarget = facade.lightControlTarget();
    facade.controlDevice("light", 0, {}, secondLightTarget);
    if (!require(!reconnectedLightTarget.isEmpty() && reconnectedLightTarget != secondLightTarget
                 && !facade.deviceControlBusy() && light().size() == 4,
                 "an earlier confirmation dispatched after the same printer reconnected"))
        return false;
    facade.controlDevice("light", 0, {}, reconnectedLightTarget);
    if (!require(waitFor([&] { return !facade.deviceControlBusy(); }) && lightPair(light(), 4, "off"),
                 "a matching confirmation did not dispatch Orca's two LED messages after reconnect"))
        return false;
    status(4, "fixture-b", R"({"event":{"event":"client.disconnected"}})");
    if (!require(waitFor([&] { return !facade.connected(); }) && !facade.statusFresh() && facade.signedIn(),
                 "an Orca disconnect notification left live telemetry or signed out the cloud account"))
        return false;
    if (!require(facade.reconnectDevice() && waitFor([&] { return facade.deviceAccessRequired(); }),
                 "the link loss prevented an explicit retry"))
        return false;
    const auto previousBSequence = accessSequence("fixture-b");
    facade.provideDeviceAccess("pending");
    if (!require(waitFor([&] { return accessSequence("fixture-b") != previousBSequence; })
                 && count("connect:fixture-b") == 4
                 && status(5, "fixture-b", R"({"system":{"command":"get_access_code","access_code":"fixture-unconfirmed"}})")
                 && !facade.connected() && !facade.statusFresh(),
                 "the SDK did not request the access code during the pending attempt"))
        return false;
    facade.cancelConnection();
    const auto disconnects = count("disconnect");
    if (!require(connect(5, ConnectStatusOk, "fixture-b")
                 && waitFor([&] { return count("disconnect") > disconnects; })
                 && !facade.connected() && !facade.statusFresh(),
                 "cancelling an in-flight SDK connect published a late success"))
        return false;
    if (!require(facade.reconnectDevice() && waitFor([&] { return facade.deviceAccessRequired(); })
                 && count("connect:fixture-b") == 4,
                 "an access code received before connection confirmation survived cancellation"))
        return false;
    facade.cancelConnection();

    if (!require(facade.connectDevice(a)
                 && waitFor([&] { return facade.connected() && facade.selectedDeviceId() == a; })
                 && count("reused-access:fixture-a") == 1 && !facade.deviceAccessRequired() && !facade.statusFresh(),
                 "the valid response did not bind A for its next explicit selection"))
        return false;
    if (!require(waitFor([&] { return accessSequence() != sequence; })
                 && status(1, "fixture-a", accessResult(accessSequence(), "fixture-late"))
                 && status(6, "fixture-a", R"({"info":{"command":"get_version","module":[{"name":"ota","sw_ver":"01.06.06.00"},{"name":"rv1126","sw_ver":"01.02.03.04","sn":"fixture-soc"}]}})")
                 && status(6, "fixture-a", noLight)
                 && waitFor([&] { return facade.statusFresh(); })
                 && facade.deviceDetails().value("firmware") == "01.06.06.00",
                 "same-device late credentials or OTA precedence were not testable after reconnect"))
        return false;
    if (!require(facade.disconnectDevice() && facade.reconnectDevice()
                 && waitFor([&] { return facade.connected(); })
                 && count("reused-access:fixture-a") == 2 && !facade.deviceAccessRequired(),
                 "a retired same-device callback overwrote the established authorization"))
        return false;
    return require(light().size() == 6, "a stale or unsupported operation dispatched an extra light message");
}
