#pragma once

#include "whale/automation/AutomationClient.h"
#include "whale/automation/AutomationServer.h"
#include "whale/automation/AutomationSession.h"
#include "whale/automation/Json.h"
#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>

namespace automation_test {

inline std::atomic<unsigned long long>& unique_counter() {
    static std::atomic<unsigned long long> counter{0};
    return counter;
}

struct TempProject {
    std::filesystem::path root;

    TempProject() {
        const auto stamp =
            static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto serial = unique_counter().fetch_add(1);
        root = std::filesystem::temp_directory_path() /
               ("whale-automation-" + std::to_string(stamp) + "-" + std::to_string(serial));
        std::error_code error;
        std::filesystem::create_directories(root / "assets", error);
        std::filesystem::create_directories(root / "scenes", error);
        write_file("assets/triangle.gltf", "{\"asset\":{\"version\":\"2.0\"}}");
        write_file("assets/notes.txt", "automation notes\n");
        write_file("scenes/base.whalescene", "{\"format\":\"whalescene\",\"version\":2,\"entities\":[]}");
    }

    ~TempProject() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    TempProject(const TempProject&) = delete;
    TempProject& operator=(const TempProject&) = delete;

    void write_file(const std::filesystem::path& relative, const std::string& contents) {
        const std::filesystem::path path = root / relative;
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    }

    [[nodiscard]] std::string read_file(const std::filesystem::path& relative) const {
        std::ifstream file(root / relative, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
};

inline whale::automation::AutomationConfig make_config(TempProject& project, bool allow_writes = true,
                                                     std::string token = "test-token") {
    whale::automation::AutomationConfig config;
    config.project_root = project.root;
    config.token = std::move(token);
    config.allow_writes = allow_writes;
    return config;
}

inline whale::automation::Json make_request(std::string_view method,
                                          whale::automation::Json params = whale::automation::Json::object(),
                                          std::string token = "test-token",
                                          whale::automation::Json id = whale::automation::Json(1)) {
    using whale::automation::Json;
    Json request = Json::object();
    request.set("jsonrpc", "2.0");
    request.set("id", std::move(id));
    request.set("method", std::string(method));
    request.set("params", std::move(params));
    if (!token.empty()) {
        request.set("token", std::move(token));
    }
    return request;
}

inline whale::automation::Json invoke(whale::automation::AutomationSession& session, std::string_view method,
                                    whale::automation::Json params = whale::automation::Json::object(),
                                    std::string token = "test-token") {
    using whale::automation::Json;
    Json response;
    if (!session.handle_request(make_request(method, std::move(params), std::move(token)), response)) {
        return Json();
    }
    return response;
}

inline whale::automation::Json result_of(whale::automation::AutomationSession& session, std::string_view method,
                                       whale::automation::Json params = whale::automation::Json::object()) {
    using whale::automation::Json;
    const Json response = invoke(session, method, std::move(params));
    if (!response.is_object()) {
        return Json();
    }
    if (const Json* result = response.find("result"); result != nullptr) {
        return *result;
    }
    return Json();
}

inline std::string error_code(const whale::automation::Json& response) {
    using whale::automation::Json;
    if (!response.is_object()) {
        return {};
    }
    const Json* error = response.find("error");
    if (error == nullptr) {
        return {};
    }
    const Json* data = error->find("data");
    if (data == nullptr) {
        return {};
    }
    const Json* code = data->find("code");
    return code == nullptr ? std::string() : code->as_string();
}

inline std::string error_field(const whale::automation::Json& response) {
    using whale::automation::Json;
    if (!response.is_object()) {
        return {};
    }
    const Json* error = response.find("error");
    if (error == nullptr) {
        return {};
    }
    const Json* data = error->find("data");
    if (data == nullptr) {
        return {};
    }
    const Json* field = data->find("field");
    return field == nullptr ? std::string() : field->as_string();
}

inline whale::automation::Json call_line(whale::automation::AutomationClient& client, const std::string& line) {
    using whale::automation::Json;
    std::string response;
    std::string error;
    if (!client.call(line, response, &error)) {
        return Json();
    }
    std::string parse_error;
    const Json parsed = Json::parse(response, &parse_error);
    if (!parse_error.empty()) {
        return Json();
    }
    return parsed;
}

inline std::string request_line(const whale::automation::Json& request) {
    return request.dump();
}

struct RunningServer {
    whale::automation::AutomationServer server;
    std::atomic<bool> stop{false};
    std::thread pump_thread;

    RunningServer(whale::automation::AutomationSession& session, whale::automation::ServerOptions options)
        : server(session, options) {}

    ~RunningServer() {
        stop.store(true);
        if (pump_thread.joinable()) {
            pump_thread.join();
        }
        server.stop();
    }

    [[nodiscard]] bool start(std::string* error) {
        if (!server.start(error)) {
            return false;
        }
        pump_thread = std::thread([this]() {
            while (!stop.load()) {
                (void)server.pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        return true;
    }
};

} // namespace automation_test
