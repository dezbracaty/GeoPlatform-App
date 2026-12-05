#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <thread>

namespace {
struct Session {
    std::string directory;
    std::string country;
    bool loggedIn{false};
    bool identified{false};
    bool cloudConnected{false};
};

void waitAtFixtureGate(const char* variable)
{
    const char* directory = std::getenv(variable);
    if (!directory)
        return;
    const std::filesystem::path gate(directory);
    std::ofstream(gate / "started") << "started";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!std::filesystem::exists(gate / "release") && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
}
}

extern "C" {
bool bambu_network_check_debug_consistent(bool) { return true; }
std::string bambu_network_get_version() { return "02.08.04.99"; }
void* bambu_network_create_agent(std::string directory) { return new Session{directory}; }

int bambu_network_destroy_agent(void* agent) {
    delete static_cast<Session*>(agent);
    return 0;
}

int bambu_network_set_config_dir(void* agent, std::string path) {
    return path == static_cast<Session*>(agent)->directory ? 0 : -1;
}
int bambu_network_init_log(void*) { return 0; }
int bambu_network_set_cert_file(void* agent, std::string folder, std::string filename) {
    return folder == static_cast<Session*>(agent)->directory && filename == "fixture.cer" ? 0 : -1;
}
int bambu_network_set_country_code(void* agent, std::string country) {
    if (country != "US" && country != "CN")
        return -1;
    static_cast<Session*>(agent)->country = country;
    return 0;
}

int bambu_network_set_extra_http_header(void* agent, std::map<std::string, std::string> headers) {
    static_cast<Session*>(agent)->identified = headers.size() == 2 &&
        headers["X-BBL-Client-Name"] == "GPlatform" && headers["X-BBL-Client-Version"] == "00.00.06.00";
    return 0;
}

int bambu_network_start(void* agent) {
    auto& session = *static_cast<Session*>(agent);
    const char* retainedRegion = std::getenv("GPLATFORM_BAMBU_TEST_RETAINED_REGION");
    session.loggedIn = retainedRegion && session.country == retainedRegion;
    if (std::getenv("GPLATFORM_BAMBU_TEST_RESTART")) {
        std::ifstream saved(std::filesystem::path(session.directory) / "fixture-account-state");
        std::string country;
        session.loggedIn = (saved >> country) && country == session.country;
    }
    return session.identified ? 0 : -1;
}

std::string bambu_network_get_bambulab_host(void* agent) {
    if (static_cast<Session*>(agent)->country == "CN") {
        const char* chinaOrigin = std::getenv("GPLATFORM_BAMBU_TEST_CHINA_ORIGIN");
        return chinaOrigin ? chinaOrigin : "https://china.vendor.example.invalid";
    }
    const char* origin = std::getenv("GPLATFORM_BAMBU_TEST_ORIGIN");
    return origin ? origin : "https://vendor.example.invalid";
}
std::string bambu_network_build_login_cmd(void*) { return R"({"command":"studio_userlogin"})"; }

int bambu_network_get_my_token(void*, std::string ticket, unsigned int* code, std::string* body) {
    waitAtFixtureGate("GPLATFORM_BAMBU_TEST_TICKET_GATE");
    if (ticket != "fixture+ticket%=1") {
        *code = 400;
        return -1;
    }
    *code = 200;
    *body = R"({"accessToken":"fixture-access","refreshToken":"fixture-refresh","expiresIn":1800,"refreshExpiresIn":3600.25})";
    return 0;
}

int bambu_network_get_my_profile(void*, std::string token, unsigned int* code, std::string* body) {
    if (token != "fixture-access")
        return -1;
    *code = 200;
    *body = R"({"uidStr":"fixture-user","name":"Fixture","account":"fixture-account","avatar":"fixture-avatar"})";
    return 0;
}

int bambu_network_change_user(void* agent, std::string payload) {
    auto& session = *static_cast<Session*>(agent);
    session.loggedIn = payload ==
        R"({"command":"user_login","data":{"autotest_token":"fixture-test","expires_in":"1800.000000","refresh_expires_in":"3600.250000","refresh_token":"fixture-refresh","token":"fixture-access","user":{"account":"fixture-account","avatar":"fixture-avatar","name":"Fixture","uid":"fixture-user"}}})"
        || payload ==
        R"({"data":{"expires_in":"1800.000000","refresh_expires_in":"3600.250000","refresh_token":"fixture-refresh","token":"fixture-access","user":{"account":"fixture-account","avatar":"fixture-avatar","name":"Fixture","uid":"fixture-user"}}})"
        || payload == R"({"command":"user_login","data":{"code":"fixture-code","state":"fixture-state"}})";
    if (session.loggedIn && std::getenv("GPLATFORM_BAMBU_TEST_RESTART"))
        std::ofstream(std::filesystem::path(session.directory) / "fixture-account-state") << session.country;
    waitAtFixtureGate("GPLATFORM_BAMBU_TEST_ADOPTION_GATE");
    return session.loggedIn ? 0 : -1;
}

bool bambu_network_is_user_login(void* agent) {
    return static_cast<Session*>(agent)->loggedIn && !std::getenv("GPLATFORM_BAMBU_TEST_SDK_EXPIRED");
}
std::string bambu_network_get_user_id(void* agent) { return bambu_network_is_user_login(agent) ? "fixture-user" : ""; }
std::string bambu_network_get_user_name(void* agent) { return bambu_network_is_user_login(agent) ? "Fixture" : ""; }

int bambu_network_connect_server(void* agent) {
    auto& session = *static_cast<Session*>(agent);
    session.cloudConnected = session.loggedIn;
    return session.cloudConnected ? 0 : -1;
}

int bambu_network_get_user_print_info(void* agent, unsigned int* code, std::string* body) {
    const auto& session = *static_cast<Session*>(agent);
    if (!session.loggedIn || !session.cloudConnected)
        return -1;

    const char* fixtureMode = std::getenv("GPLATFORM_BAMBU_TEST_DEVICE_RESPONSE");
    const std::string_view mode = fixtureMode ? fixtureMode : "";
    if (mode == "request-failure") {
        *code = 503;
        return -1;
    }
    *code = 200;
    if (mode == "invalid-json")
        *body = "invalid json";
    else if (mode == "missing-list")
        *body = "{}";
    else if (mode == "nested-list")
        *body = R"({"code":41001,"data":{"devices":[]}})";
    else if (mode == "success-envelope")
        *body = R"({"code":0,"message":"fixture-envelope-value","fixture-opaque-member":[{"secret":"fixture-opaque-value"}]})";
    else if (mode == "alternate-list")
        *body = R"({"code":0,"msg":"fixture-envelope-value","deviceList":[{"dev_id":"fixture-alternate-device"}]})";
    else if (mode == "null-list")
        *body = R"({"devices":null})";
    else if (mode == "invalid-list")
        *body = R"({"devices":"fixture-unexpected-response"})";
    else if (mode == "invalid-row")
        *body = R"({"devices":[false]})";
    else if (mode == "missing-id")
        *body = R"({"devices":[{"dev_name":"fixture-unexpected-device"}]})";
    else if (mode == "empty-id")
        *body = R"({"devices":[{"dev_id":""}]})";
    else if (mode == "invalid-field")
        *body = R"({"devices":[{"dev_id":"fixture-device","dev_online":"fixture-unexpected-value"}]})";
    else if (mode == "keyed-list")
        *body = R"({"devices":{"fixture-map-key":{"dev_id":"fixture-device","dev_name":"Fixture printer","dev_model_name":"Fixture model","task_status":null,"dev_online":true}}})";
    else if (mode == "empty-array")
        *body = R"({"devices":[]})";
    else
        *body = R"({"devices":[{"dev_id":"fixture-device","dev_name":"Fixture printer","dev_model_name":"Fixture model","dev_online":true}]})";
    return 0;
}

int bambu_network_user_logout(void* agent, bool request) {
    if (!request || std::getenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE"))
        return -1;
    auto& session = *static_cast<Session*>(agent);
    if (std::getenv("GPLATFORM_BAMBU_TEST_RESTART")) {
        std::error_code error;
        std::filesystem::remove(std::filesystem::path(session.directory) / "fixture-account-state", error);
        if (error)
            return -1;
    }
    session.loggedIn = false;
    session.cloudConnected = false;
    return 0;
}
}
