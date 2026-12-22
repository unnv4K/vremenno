// Dashboard, servers and demos. Included inside main.cpp's anonymous namespace.
namespace fs = std::filesystem;
struct Server { std::wstring address; std::future<std::string> query; std::string info = "not checked"; };
std::vector<std::wstring> g_versions, g_favorites;
std::vector<Server> g_servers;
std::vector<std::string> g_history;
int g_primary = 0;
float g_uiScale = 1.0f;

void Log(const std::string& text) {
    SYSTEMTIME t{}; GetLocalTime(&t);
    char when[8]; std::snprintf(when, sizeof(when), "%02d:%02d", t.wHour, t.wMinute);
    g_history.insert(g_history.begin(), std::string(when) + "  " + text);
    if (g_history.size() > 8) g_history.pop_back();
}
std::wstring SteamDir() {
    wchar_t path[MAX_PATH]{};
    DWORD size = sizeof(path);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, path, &size);
    return path;
}
std::wstring SteamGame() {
    std::error_code ec;
    const fs::path exe = fs::path(SteamDir()) / L"steamapps/common/Half-Life/hl.exe";
    return fs::exists(exe, ec) && fs::exists(exe.parent_path() / L"cstrike", ec) ? exe.wstring() : L"";
}
void SaveExtras() {
    const std::wstring file = SettingsDir() + L"\\extras.ini";
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) { const wchar_t bom = 0xFEFF; DWORD n; WriteFile(h, &bom, sizeof(bom), &n, nullptr); CloseHandle(h); }
    auto put = [&](const wchar_t* key, const std::wstring& v) { WritePrivateProfileStringW(L"Lists", key, v.c_str(), file.c_str()); };
    std::wstring versions, servers, favorites;
    for (const auto& v : g_versions) versions += v + L";";
    for (const auto& v : g_servers) servers += v.address + L";";
    for (const auto& v : g_favorites) favorites += v + L";";
    put(L"Versions", versions); put(L"Servers", servers); put(L"Favorites", favorites);
    put(L"Primary", std::to_wstring(g_primary)); put(L"Scale", std::to_wstring(g_uiScale));
}
void LoadExtras() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2,2), &wsa);
    const std::wstring file = SettingsDir() + L"\\extras.ini";
    std::vector<wchar_t> buf(8192);
    auto get = [&](const wchar_t* key) { GetPrivateProfileStringW(L"Lists", key, L"", buf.data(), (DWORD)buf.size(), file.c_str()); return std::wstring(buf.data()); };
    g_versions = Split(get(L"Versions"));
    for (const auto& a : Split(get(L"Servers"))) g_servers.push_back({a});
    g_favorites = Split(get(L"Favorites"));
    g_primary = (int)std::wcstol(get(L"Primary").c_str(), nullptr, 10);
    const float scale = std::wcstof(get(L"Scale").c_str(), nullptr);
    if (scale > 0) g_uiScale = std::clamp(scale, 0.8f, 1.5f);
    const std::wstring steam = SteamGame();
    if (!steam.empty() && std::none_of(g_versions.begin(), g_versions.end(), [&](const auto& v) { return _wcsicmp(v.c_str(), steam.c_str()) == 0; }))
        g_versions.insert(g_versions.begin(), steam);
}
bool IsSteam(const std::wstring& exe) { return _wcsicmp(exe.c_str(), SteamGame().c_str()) == 0; }
std::wstring Primary() { return g_primary >= 0 && g_primary < (int)g_versions.size() ? g_versions[g_primary] : L""; }
void Launch(const std::wstring& exe, const std::wstring& extra = L"") {
    if (exe.empty()) return;
    const bool steam = IsSteam(exe);
    const std::wstring program = steam ? SteamDir() + L"/steam.exe" : exe;
    const std::wstring args = (steam ? L"-applaunch 10" : L"-game cstrike") + extra;
    const std::wstring dir = fs::path(program).parent_path().wstring();
    const auto result = (INT_PTR)ShellExecuteW(nullptr, L"open", program.c_str(), args.c_str(), dir.c_str(), SW_SHOWNORMAL);
    Log(result > 32 ? "Game launched" : "Launch failed");
}

// Standard server info query, with a short timeout on a worker thread.
std::string QueryServer(std::string host, std::string port) {
    addrinfo hints{}, *list{};
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &list) != 0) return "bad address";
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    const DWORD timeout = 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    std::string request("\xFF\xFF\xFF\xFFTSource Engine Query", 25);
    char data[1500]{};
    int n = -1;
    auto sent = std::chrono::steady_clock::now();
    if (s != INVALID_SOCKET && connect(s, list->ai_addr, (int)list->ai_addrlen) == 0) {
        sent = std::chrono::steady_clock::now();
        send(s, request.data(), (int)request.size(), 0);
        n = recv(s, data, sizeof(data), 0);
        if (n >= 9 && data[4] == 'A') {
            request.append(data + 5, 4);
            send(s, request.data(), (int)request.size(), 0);
            n = recv(s, data, sizeof(data), 0);
        }
    }
    const auto ping = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - sent).count();
    freeaddrinfo(list);
    if (s != INVALID_SOCKET) closesocket(s);
    if (n < 6 || (data[4] != 'I' && data[4] != 'm')) return "offline";
    int pos = data[4] == 'I' ? 6 : 5;
    auto next = [&] { std::string out; while (pos < n && data[pos]) out += data[pos++]; ++pos; return out; };
    if (data[4] == 'm') next();
    const std::string name = next(), map = next(); next(); next();
    if (data[4] == 'I') pos += 2;
    if (pos + 1 >= n) return "bad reply";
    return name + "\t" + map + "\t" + std::to_string((unsigned char)data[pos]) + "/" + std::to_string((unsigned char)data[pos+1]) + "\t" + std::to_string(ping);
}
void Refresh(Server& server) {
    if (server.query.valid()) return;
    const std::string address = Utf8(server.address);
    const auto colon = address.find(':');
    server.info = "checking...";
    server.query = std::async(std::launch::async, QueryServer, address.substr(0, colon),
        colon == std::string::npos ? std::string("27015") : address.substr(colon + 1));
}

int g_page = 0;
void OpenDir(const wchar_t* sub) {
    if (Primary().empty()) return;
    const fs::path dir = fs::path(Primary()).parent_path() / sub;
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOW);
}
void BackupConfigs() {
    if (Primary().empty()) return;
    std::error_code ec;
    const fs::path to = fs::path(SettingsDir()) / (L"config-backup-" + std::to_wstring(std::time(nullptr)));
    fs::create_directories(to, ec);
    int count = 0;
    for (fs::directory_iterator it(fs::path(Primary()).parent_path() / L"cstrike", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code copyError;
        if (_wcsicmp(it->path().extension().c_str(), L".cfg") == 0 && fs::copy_file(it->path(), to / it->path().filename(), copyError)) ++count;
    }
    Log("Configs backed up: " + std::to_string(count));
}
std::string RegText(const wchar_t* key, const wchar_t* name) {
    wchar_t text[256]{};
    DWORD size = sizeof(text);
    RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, text, &size);
    return Utf8(text);
}
const std::vector<std::string>& SystemInfo() {
    static std::vector<std::string> info;
    if (!info.empty()) return info;
    const int build = std::atoi(RegText(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber").c_str());
    info.push_back(std::string(build >= 22000 ? "Windows 11" : "Windows 10") + " (" + std::to_string(build) + ")");
    info.push_back(RegText(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString"));
    MEMORYSTATUSEX memory{ sizeof(memory) };
    GlobalMemoryStatusEx(&memory);
    info.push_back(std::to_string((memory.ullTotalPhys + (1ull << 29)) >> 30) + " GB RAM");
    IDXGIFactory1* factory{};
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        IDXGIAdapter1* adapter{};
        if (SUCCEEDED(factory->EnumAdapters1(0, &adapter))) {
            DXGI_ADAPTER_DESC1 desc{};
            adapter->GetDesc1(&desc);
            info.push_back(Utf8(desc.Description));
            adapter->Release();
        }
        factory->Release();
    }
    return info;
}
void Card(const char* title, float width, float height) {
    ImGui::BeginChild(title, ImVec2(width, height), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted(title);
    ImGui::Separator();
}
void DashboardTab() {
    static bool queried = false;
    if (!queried) { queried = true; for (auto& s : g_servers) Refresh(s); }
    ImGui::Text("Welcome!");
    ImGui::TextDisabled("Your Counter-Strike 1.6 companion");
    const ImVec2 space = ImGui::GetContentRegionAvail();
    const float gap = ImGui::GetStyle().ItemSpacing.x, w = space.x, h = space.y - 2*gap;
    const ImVec2 wide(-FLT_MIN, 0);

    Card("Game status", w*0.46f, h*0.38f);
    ImGui::Text(g_versions.empty() ? "CS 1.6 not found" : "CS 1.6 detected: %d", (int)g_versions.size());
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##version", Primary().empty() ? "-" : Utf8(Primary()).c_str())) {
        for (int i = 0; i < (int)g_versions.size(); ++i) {
            ImGui::PushID(i);
            if (ImGui::Selectable((IsSteam(g_versions[i]) ? std::string("Steam version") : Utf8(g_versions[i])).c_str(), i == g_primary)) { g_primary = i; SaveExtras(); }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button("Launch game", ImVec2(-FLT_MIN, 40))) Launch(Primary());
    if (ImGui::Button("Add hl.exe")) {
        wchar_t path[MAX_PATH]{};
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = g_mainWindow;
        ofn.lpstrFilter = L"hl.exe\0hl.exe\0";
        ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) { g_versions.push_back(path); g_primary = (int)g_versions.size() - 1; SaveExtras(); Log("Game version added"); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove selected") && !Primary().empty()) { g_versions.erase(g_versions.begin() + g_primary); g_primary = 0; SaveExtras(); }
    ImGui::EndChild(); ImGui::SameLine();

    Card("System", w*0.29f, h*0.38f);
    for (const auto& line : SystemInfo()) ImGui::TextWrapped("%s", line.c_str());
    const auto minutes = GetTickCount64() / 60000;
    ImGui::TextDisabled("Uptime: %llu h %llu min", minutes / 60, minutes % 60);
    ImGui::EndChild(); ImGui::SameLine();

    Card("Quick actions", 0, h*0.38f);
    if (ImGui::Button("Verify game files", wide) && IsSteam(Primary())) ShellExecuteW(nullptr, L"open", L"steam://validate/10", nullptr, nullptr, SW_SHOW);
    if (ImGui::Button("Back up configs", wide)) BackupConfigs();
    if (ImGui::Button("Open game folder", wide)) OpenDir(L"");
    if (ImGui::Button("Watch demos", wide)) g_page = 2;
    ImGui::EndChild();

    Card("Favorite servers", w*0.60f, h*0.38f);
    if (ImGui::SmallButton("Refresh")) for (auto& s : g_servers) Refresh(s);
    ImGui::SameLine();
    if (ImGui::SmallButton("All servers")) g_page = 1;
    if (ImGui::BeginTable("servers", 4, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Server", 0, 3); ImGui::TableSetupColumn("Map", 0, 2);
        ImGui::TableSetupColumn("Players", 0, 1); ImGui::TableSetupColumn("Ping", 0, 1);
        ImGui::TableHeadersRow();
        for (auto& s : g_servers) {
            if (s.query.valid() && s.query.wait_for(std::chrono::seconds(0)) == std::future_status::ready) s.info = s.query.get();
            std::vector<std::string> cell(1);
            for (char c : s.info) if (c == '\t') cell.emplace_back(); else cell.back() += c;
            ImGui::TableNextRow();
            ImGui::PushID(&s);
            ImGui::TableNextColumn();
            const std::string name = cell.size() == 4 ? cell[0] : Utf8(s.address) + " (" + s.info + ")";
            if (ImGui::Selectable(name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) Launch(Primary(), L" +connect \"" + s.address + L"\"");
            for (int i = 1; i < 4; ++i) { ImGui::TableNextColumn(); if (cell.size() == 4) ImGui::TextUnformatted(cell[i].c_str()); }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild(); ImGui::SameLine();

    Card("Recent actions", 0, h*0.38f);
    for (const auto& line : g_history) ImGui::TextUnformatted(line.c_str());
    ImGui::EndChild();

    Card("Tools", 0, 0);
    const ImVec2 tile((ImGui::GetContentRegionAvail().x - 4*gap) / 5, ImGui::GetContentRegionAvail().y);
    if (ImGui::Button("Demo\nManager", tile)) g_page = 2;
    ImGui::SameLine(); if (ImGui::Button("Maps\nfolder", tile)) OpenDir(L"cstrike/maps");
    ImGui::SameLine(); if (ImGui::Button("Models\nfolder", tile)) OpenDir(L"cstrike/models");
    ImGui::SameLine(); if (ImGui::Button("Configs\nfolder", tile)) OpenDir(L"cstrike");
    ImGui::SameLine(); if (ImGui::Button("Crosshair\neditor", tile)) g_page = 3;
    ImGui::EndChild();
}

void ServersTab() {
    static char address[128]{}, filter[64]{};
    ImGui::InputText("ip:port", address, sizeof(address));
    ImGui::SameLine();
    if (ImGui::Button("Add server") && address[0]) { g_servers.push_back({Wide(address)}); address[0] = 0; SaveExtras(); }
    ImGui::InputText("Search", filter, sizeof(filter));
    if (ImGui::Button("Refresh all")) for (auto& s : g_servers) Refresh(s);
    for (size_t i = 0; i < g_servers.size(); ++i) {
        Server& s = g_servers[i];
        if (s.query.valid() && s.query.wait_for(std::chrono::seconds(0)) == std::future_status::ready) s.info = s.query.get();
        std::string line = Utf8(s.address) + "  " + s.info;
        std::replace(line.begin(), line.end(), '\t', ' ');
        if (filter[0] && line.find(filter) == std::string::npos) continue;
        ImGui::PushID((int)i);
        if (ImGui::SmallButton("Join")) Launch(Primary(), L" +connect \"" + s.address + L"\"");
        ImGui::SameLine();
        if (ImGui::SmallButton("Refresh")) Refresh(s);
        ImGui::SameLine();
        const bool remove = ImGui::SmallButton("Remove");
        ImGui::SameLine(); ImGui::TextUnformatted(line.c_str());
        ImGui::PopID();
        if (remove) { g_servers.erase(g_servers.begin() + i); SaveExtras(); break; }
    }
}

bool BackupDemo(const fs::path& demo) {
    std::error_code ec;
    const fs::path dir = fs::path(SettingsDir()) / L"demo-backup";
    fs::create_directories(dir, ec);
    fs::path target = dir / demo.filename();
    // Never overwrite an earlier backup that has the same name.
    for (int i = 2; fs::exists(target, ec); ++i) target = dir / (demo.stem().wstring() + L"-" + std::to_wstring(i) + L".dem");
    const bool ok = fs::copy_file(demo, target, ec);
    Log(ok ? "Demo backed up" : "Demo backup failed");
    return ok;
}
void DemosTab() {
    static std::vector<std::pair<fs::file_time_type, fs::path>> demos;
    static std::wstring scanned;
    const std::wstring exe = Primary();
    if (exe.empty()) { ImGui::TextDisabled("Add a game version on the Dashboard."); return; }
    if (ImGui::Button("Rescan") || scanned != exe) {
        scanned = exe; demos.clear();
        std::error_code ec;
        for (fs::directory_iterator it(fs::path(exe).parent_path() / L"cstrike", ec), end; !ec && it != end; it.increment(ec))
            if (_wcsicmp(it->path().extension().c_str(), L".dem") == 0) demos.push_back({it->last_write_time(ec), it->path()});
        std::sort(demos.rbegin(), demos.rend());
    }
    for (size_t i = 0; i < demos.size(); ++i) {
        const fs::path demo = demos[i].second;
        const std::wstring name = demo.filename().wstring();
        const auto fav = std::find(g_favorites.begin(), g_favorites.end(), name);
        ImGui::PushID((int)i);
        if (ImGui::SmallButton(fav == g_favorites.end() ? "[ ]" : "[*]")) {
            if (fav == g_favorites.end()) g_favorites.push_back(name); else g_favorites.erase(fav);
            SaveExtras();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Watch")) Launch(exe, L" +playdemo \"" + demo.stem().wstring() + L"\"");
        ImGui::SameLine();
        if (ImGui::SmallButton("Backup")) BackupDemo(demo);
        ImGui::SameLine();
        const bool remove = ImGui::SmallButton("Delete");
        ImGui::SameLine(); ImGui::TextUnformatted(Utf8(name).c_str());
        ImGui::PopID();
        // Delete only after a copy exists.
        if (remove && BackupDemo(demo)) { std::error_code ec; fs::remove(demo, ec); scanned.clear(); break; }
    }
}

// Short fade-in when a tab or the menu appears.
void Fade(int tab) {
    static int lastTab = 0, lastFrame = 0;
    static double start = 0;
    const int frame = ImGui::GetFrameCount();
    if (tab != lastTab || frame > lastFrame + 1) start = ImGui::GetTime();
    lastTab = tab; lastFrame = frame;
    const float left = 1.0f - (float)(ImGui::GetTime() - start) / 0.18f;
    if (left > 0) ImGui::GetForegroundDrawList()->AddRectFilled(ImGui::GetCursorScreenPos(), ImGui::GetIO().DisplaySize, IM_COL32(14,15,17,(int)(left*255)));
}
