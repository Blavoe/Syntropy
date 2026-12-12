#include "preferences.h"
#include <json.hpp>
#include "../navigation/syntropy_navigation.h"
#include <filesystem>
#include <fstream>
#include <windows.h>
#include <shlobj.h>

namespace {
std::filesystem::path location() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) return {};
    std::filesystem::path dir(path);
    CoTaskMemFree(path);
    return dir/L"Syntropy"/L"settings.json";
}
}
void preferences::load() {
    auto file = location();
    if (file.empty()) return;
    std::ifstream stream(file);
    if (!stream) return;
    auto config = nlohmann::json::parse(stream, nullptr, false);
    if (config.is_object()) Syntropy_navigation::get()->on_load_config(&config);
}
bool preferences::save() {
    const auto file = location();
    if (file.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) return false;
    nlohmann::json config;
    Syntropy_navigation::get()->on_save_config(&config);
    auto tmp = file;
    tmp += L"."+std::to_wstring(GetCurrentProcessId())+L".tmp";
    std::ofstream stream(tmp, std::ios::trunc);
    stream<<config.dump(2)<<'\n';
    stream.close();
    if (stream && MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
    std::filesystem::remove(tmp, ec);
    return false;
}
