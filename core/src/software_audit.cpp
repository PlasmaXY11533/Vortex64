#include "vortex64/software_audit.hpp"

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <wincrypt.h>
#include <taskschd.h>
#include <wbemidl.h>
#include <comdef.h>
#else
#include <filesystem>
#include <fstream>
#include <sys/utsname.h>
#include <unistd.h>
extern char** environ;
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <set>

namespace vortex64 {

#ifdef _WIN32

namespace {

std::string wide_to_utf8(const wchar_t* ws) {
    if (ws == nullptr || ws[0] == L'\0') return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string reg_read_string(HKEY root, const wchar_t* subkey, const wchar_t* value_name) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) return {};
    wchar_t buf[1024]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    std::string out;
    if (RegQueryValueExW(hkey, value_name, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        out = wide_to_utf8(buf);
    }
    RegCloseKey(hkey);
    return out;
}

DWORD reg_read_dword(HKEY root, const wchar_t* subkey, const wchar_t* value_name, DWORD fallback = 0) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) return fallback;
    DWORD val = fallback;
    DWORD sz = sizeof(val);
    DWORD type = 0;
    if (RegQueryValueExW(hkey, value_name, nullptr, &type, reinterpret_cast<LPBYTE>(&val), &sz) != ERROR_SUCCESS ||
        type != REG_DWORD) {
        val = fallback;
    }
    RegCloseKey(hkey);
    return val;
}

class ComInitGuard final {
public:
    ComInitGuard() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        need_uninit_ = SUCCEEDED(hr);
    }
    ~ComInitGuard() {
        if (need_uninit_) CoUninitialize();
    }
private:
    bool need_uninit_ = false;
};

std::string service_state_str(DWORD st) {
    switch (st) {
        case SERVICE_RUNNING:          return "Running";
        case SERVICE_STOPPED:          return "Stopped";
        case SERVICE_PAUSED:           return "Paused";
        case SERVICE_START_PENDING:    return "Starting";
        case SERVICE_STOP_PENDING:     return "Stopping";
        default:                       return "Other";
    }
}

std::string service_start_str(DWORD start_type) {
    switch (start_type) {
        case SERVICE_BOOT_START:   return "Boot";
        case SERVICE_SYSTEM_START: return "System";
        case SERVICE_AUTO_START:   return "Automatic";
        case SERVICE_DEMAND_START: return "Manual";
        case SERVICE_DISABLED:     return "Disabled";
        default:                   return "Unknown";
    }
}

void enumerate_scm_type(SC_HANDLE scm, DWORD svc_type, bool is_driver, std::vector<ServiceOrDriverEntry>& out) {
    DWORD bytes_needed = 0;
    DWORD count = 0;
    DWORD resume = 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, svc_type, SERVICE_STATE_ALL,
                          nullptr, 0, &bytes_needed, &count, &resume, nullptr);
    if (bytes_needed == 0) return;

    std::vector<uint8_t> buf(bytes_needed);
    if (!EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, svc_type, SERVICE_STATE_ALL,
                               buf.data(), bytes_needed, &bytes_needed, &count, &resume, nullptr)) {
        return;
    }

    auto* arr = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
    std::vector<uint8_t> cfg_buf(8192);

    for (DWORD i = 0; i < count; ++i) {
        ServiceOrDriverEntry entry;
        entry.name = wide_to_utf8(arr[i].lpServiceName);
        entry.display_name = wide_to_utf8(arr[i].lpDisplayName);
        entry.state = service_state_str(arr[i].ServiceStatusProcess.dwCurrentState);
        entry.is_driver = is_driver;

        SC_HANDLE svc = OpenServiceW(scm, arr[i].lpServiceName, SERVICE_QUERY_CONFIG);
        if (svc != nullptr) {
            DWORD cfg_needed = 0;
            if (QueryServiceConfigW(svc, reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg_buf.data()),
                                    static_cast<DWORD>(cfg_buf.size()), &cfg_needed)) {
                auto* q = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfg_buf.data());
                entry.start_type = service_start_str(q->dwStartType);
                entry.binary_path = wide_to_utf8(q->lpBinaryPathName);
                entry.account = wide_to_utf8(q->lpServiceStartName);
            }
            CloseServiceHandle(svc);
        }
        out.push_back(std::move(entry));
    }

    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.name < b.name;
    });
}

void collect_run_key(HKEY root, const wchar_t* subkey, REGSAM wow64_flag,
                     const char* source_label, std::vector<StartupEntry>& out) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | wow64_flag, &hkey) != ERROR_SUCCESS) return;

    for (DWORD idx = 0; ; ++idx) {
        wchar_t val_name[256]{};
        DWORD val_name_len = 256;
        wchar_t data[1024]{};
        DWORD data_sz = sizeof(data);
        DWORD type = 0;

        LONG r = RegEnumValueW(hkey, idx, val_name, &val_name_len, nullptr, &type,
                               reinterpret_cast<LPBYTE>(data), &data_sz);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if (type == REG_SZ || type == REG_EXPAND_SZ) {
            out.push_back({source_label, wide_to_utf8(val_name), wide_to_utf8(data), true});
        }
    }
    RegCloseKey(hkey);
}

void collect_task_scheduler_folder(ITaskFolder* folder, std::vector<StartupEntry>& out, int depth) {
    if (folder == nullptr || depth > 4) return;

    IRegisteredTaskCollection* tasks = nullptr;
    if (SUCCEEDED(folder->GetTasks(0, &tasks)) && tasks != nullptr) {
        LONG count = 0;
        tasks->get_Count(&count);
        for (LONG i = 1; i <= count; ++i) {
            VARIANT v_idx{};
            v_idx.vt = VT_I4;
            v_idx.lVal = i;
            IRegisteredTask* task = nullptr;
            if (SUCCEEDED(tasks->get_Item(v_idx, &task)) && task != nullptr) {
                BSTR b_name = nullptr;
                BSTR b_path = nullptr;
                VARIANT_BOOL enabled = VARIANT_FALSE;
                task->get_Name(&b_name);
                task->get_Path(&b_path);
                task->get_Enabled(&enabled);

                std::string cmd_str;
                ITaskDefinition* def = nullptr;
                if (SUCCEEDED(task->get_Definition(&def)) && def != nullptr) {
                    IActionCollection* actions = nullptr;
                    if (SUCCEEDED(def->get_Actions(&actions)) && actions != nullptr) {
                        LONG acnt = 0;
                        actions->get_Count(&acnt);
                        if (acnt >= 1) {
                            IAction* act = nullptr;
                            if (SUCCEEDED(actions->get_Item(1, &act)) && act != nullptr) {
                                TASK_ACTION_TYPE atype{};
                                if (SUCCEEDED(act->get_Type(&atype)) && atype == TASK_ACTION_EXEC) {
                                    IExecAction* exec = nullptr;
                                    if (SUCCEEDED(act->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(&exec))) && exec != nullptr) {
                                        BSTR b_exe = nullptr;
                                        BSTR b_args = nullptr;
                                        exec->get_Path(&b_exe);
                                        exec->get_Arguments(&b_args);
                                        if (b_exe) cmd_str = wide_to_utf8(b_exe);
                                        if (b_args && b_args[0] != L'\0') cmd_str += " " + wide_to_utf8(b_args);
                                        if (b_exe) SysFreeString(b_exe);
                                        if (b_args) SysFreeString(b_args);
                                        exec->Release();
                                    }
                                }
                                act->Release();
                            }
                        }
                        actions->Release();
                    }
                    def->Release();
                }

                if (!cmd_str.empty()) {
                    out.push_back({
                        "Task Scheduler",
                        b_path ? wide_to_utf8(b_path) : (b_name ? wide_to_utf8(b_name) : "Task"),
                        cmd_str,
                        enabled == VARIANT_TRUE
                    });
                }

                if (b_name) SysFreeString(b_name);
                if (b_path) SysFreeString(b_path);
                task->Release();
            }
        }
        tasks->Release();
    }

    ITaskFolderCollection* subfolders = nullptr;
    if (SUCCEEDED(folder->GetFolders(0, &subfolders)) && subfolders != nullptr) {
        LONG fcnt = 0;
        subfolders->get_Count(&fcnt);
        for (LONG i = 1; i <= fcnt; ++i) {
            VARIANT v_idx{};
            v_idx.vt = VT_I4;
            v_idx.lVal = i;
            ITaskFolder* sub = nullptr;
            if (SUCCEEDED(subfolders->get_Item(v_idx, &sub)) && sub != nullptr) {
                BSTR b_name = nullptr;
                sub->get_Name(&b_name);
                std::string fname = b_name ? wide_to_utf8(b_name) : "";
                if (b_name) SysFreeString(b_name);
                // Recurse top-level user/third-party folders (skip deep Microsoft OS folders to keep audit fast)
                if (fname != "Microsoft") {
                    collect_task_scheduler_folder(sub, out, depth + 1);
                }
                sub->Release();
            }
        }
        subfolders->Release();
    }
}

void collect_uninstall_key(HKEY root, const wchar_t* subkey, REGSAM wow64_flag,
                           std::set<std::string>& seen_names, std::vector<InstalledProgramEntry>& out) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | wow64_flag, &hkey) != ERROR_SUCCESS) return;

    for (DWORD idx = 0; ; ++idx) {
        wchar_t key_name[256]{};
        DWORD key_len = 256;
        LONG r = RegEnumKeyExW(hkey, idx, key_name, &key_len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;

        HKEY item = nullptr;
        if (RegOpenKeyExW(hkey, key_name, 0, KEY_READ | wow64_flag, &item) != ERROR_SUCCESS) continue;

        auto read_val = [&](const wchar_t* vname) -> std::string {
            wchar_t buf[512]{};
            DWORD sz = sizeof(buf);
            DWORD type = 0;
            if (RegQueryValueExW(item, vname, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ)) {
                return wide_to_utf8(buf);
            }
            return {};
        };

        std::string disp_name = read_val(L"DisplayName");
        if (!disp_name.empty()) {
            DWORD sys_comp = 0;
            DWORD sz = sizeof(sys_comp);
            RegQueryValueExW(item, L"SystemComponent", nullptr, nullptr, reinterpret_cast<LPBYTE>(&sys_comp), &sz);
            if (sys_comp == 0 && seen_names.insert(disp_name).second) {
                InstalledProgramEntry p;
                p.name = std::move(disp_name);
                p.version = read_val(L"DisplayVersion");
                p.publisher = read_val(L"Publisher");
                p.install_date = read_val(L"InstallDate");
                p.uninstall_string = read_val(L"UninstallString");
                out.push_back(std::move(p));
            }
        }
        RegCloseKey(item);
    }
    RegCloseKey(hkey);
}

void collect_cert_store(DWORD store_flag, const char* loc_name, const wchar_t* store_name_w,
                        const char* store_name_a, std::vector<CertificateEntry>& out) {
    HCERTSTORE store = CertOpenStore(
        CERT_STORE_PROV_SYSTEM_W,
        0,
        0,
        store_flag | CERT_STORE_READONLY_FLAG,
        store_name_w
    );
    if (store == nullptr) return;

    PCCERT_CONTEXT ctx = nullptr;
    while ((ctx = CertEnumCertificatesInStore(store, ctx)) != nullptr) {
        CertificateEntry ce;
        ce.location = loc_name;
        ce.store = store_name_a;

        wchar_t subj[256]{};
        wchar_t iss[256]{};
        CertGetNameStringW(ctx, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, subj, 256);
        CertGetNameStringW(ctx, CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG, nullptr, iss, 256);
        ce.subject = wide_to_utf8(subj);
        ce.issuer = wide_to_utf8(iss);

        SYSTEMTIME st{};
        if (FileTimeToSystemTime(&ctx->pCertInfo->NotAfter, &st)) {
            char dbuf[32]{};
            std::snprintf(dbuf, sizeof(dbuf), "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
            ce.valid_until = dbuf;
        }

        BYTE hash[32]{};
        DWORD hash_len = sizeof(hash);
        if (CertGetCertificateContextProperty(ctx, CERT_HASH_PROP_ID, hash, &hash_len)) {
            std::string hex;
            hex.reserve(hash_len * 2);
            for (DWORD i = 0; i < hash_len; ++i) {
                char b[4]{};
                std::snprintf(b, sizeof(b), "%02X", hash[i]);
                hex += b;
            }
            ce.thumbprint = std::move(hex);
        }

        out.push_back(std::move(ce));
    }
    CertCloseStore(store, 0);
}

} // namespace

OsSummaryInfo SoftwareAuditDetector::detect_os_summary() {
    OsSummaryInfo os;
    const wchar_t* nt_cur = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    os.product_name    = reg_read_string(HKEY_LOCAL_MACHINE, nt_cur, L"ProductName");
    os.display_version = reg_read_string(HKEY_LOCAL_MACHINE, nt_cur, L"DisplayVersion");
    if (os.display_version.empty()) {
        os.display_version = reg_read_string(HKEY_LOCAL_MACHINE, nt_cur, L"ReleaseId");
    }
    std::string build = reg_read_string(HKEY_LOCAL_MACHINE, nt_cur, L"CurrentBuildNumber");
    DWORD ubr = reg_read_dword(HKEY_LOCAL_MACHINE, nt_cur, L"UBR", 0);
    if (!build.empty()) {
        os.build_number = build + "." + std::to_string(ubr);
        // Windows 11 builds >= 22000 still report "Windows 10" in registry ProductName
        if (std::atoi(build.c_str()) >= 22000 && os.product_name.find("Windows 10") != std::string::npos) {
            auto pos = os.product_name.find("Windows 10");
            os.product_name.replace(pos, 10, "Windows 11");
        }
    }

    DWORD install_ts = reg_read_dword(HKEY_LOCAL_MACHINE, nt_cur, L"InstallDate", 0);
    if (install_ts > 0) {
        std::time_t t = static_cast<std::time_t>(install_ts);
        std::tm tm_val{};
        localtime_s(&tm_val, &t);
        char dbuf[32]{};
        std::strftime(dbuf, sizeof(dbuf), "%Y-%m-%d %H:%M:%S", &tm_val);
        os.install_date = dbuf;
    }

    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    os.architecture = (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) ? "x64 (AMD64)" : "Other";

    wchar_t comp[128]{};
    DWORD clen = 128;
    if (GetComputerNameW(comp, &clen)) os.computer_name = wide_to_utf8(comp);

    wchar_t user[128]{};
    DWORD ulen = 128;
    if (GetUserNameW(user, &ulen)) os.user_name = wide_to_utf8(user);

    os.uptime_seconds = GetTickCount64() / 1000ULL;
    return os;
}

std::vector<ProcessEntry> SoftwareAuditDetector::detect_processes() {
    std::vector<ProcessEntry> list;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return list;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            ProcessEntry item;
            item.pid = pe.th32ProcessID;
            item.parent_pid = pe.th32ParentProcessID;
            item.thread_count = pe.cntThreads;
            item.name = wide_to_utf8(pe.szExeFile);
            item.arch = "x64";

            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
            if (hp == nullptr) {
                hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            }
            if (hp != nullptr) {
                item.priority_class = GetPriorityClass(hp);
                BOOL is_wow64 = FALSE;
                if (IsWow64Process(hp, &is_wow64) && is_wow64) {
                    item.arch = "x86 (WOW64)";
                }
                wchar_t path_buf[MAX_PATH]{};
                DWORD plen = MAX_PATH;
                if (QueryFullProcessImageNameW(hp, 0, path_buf, &plen)) {
                    item.image_path = wide_to_utf8(path_buf);
                }
                PROCESS_MEMORY_COUNTERS pmc{};
                if (GetProcessMemoryInfo(hp, &pmc, sizeof(pmc))) {
                    item.working_set_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
                }
                CloseHandle(hp);
            }
            list.push_back(std::move(item));
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
        return a.working_set_mb > b.working_set_mb;
    });
    return list;
}

void SoftwareAuditDetector::detect_services_and_drivers(
    std::vector<ServiceOrDriverEntry>& out_services,
    std::vector<ServiceOrDriverEntry>& out_drivers
) {
    out_services.clear();
    out_drivers.clear();

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (scm == nullptr) return;

    enumerate_scm_type(scm, SERVICE_WIN32, false, out_services);
    enumerate_scm_type(scm, SERVICE_DRIVER, true, out_drivers);
    CloseServiceHandle(scm);
}

std::vector<StartupEntry> SoftwareAuditDetector::detect_startup_items() {
    std::vector<StartupEntry> out;
    collect_run_key(HKEY_CURRENT_USER,  L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, "HKCU\\Run", out);
    collect_run_key(HKEY_CURRENT_USER,  L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", 0, "HKCU\\RunOnce", out);
    collect_run_key(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY, "HKLM\\Run (64)", out);
    collect_run_key(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_32KEY, "HKLM\\Run (32)", out);

    // Task Scheduler COM
    ComInitGuard com;
    ITaskService* svc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITaskService, reinterpret_cast<void**>(&svc))) && svc != nullptr) {
        VARIANT empty{};
        VariantInit(&empty);
        if (SUCCEEDED(svc->Connect(empty, empty, empty, empty))) {
            ITaskFolder* root = nullptr;
            BSTR b_root = SysAllocString(L"\\");
            if (SUCCEEDED(svc->GetFolder(b_root, &root)) && root != nullptr) {
                collect_task_scheduler_folder(root, out, 0);
                root->Release();
            }
            SysFreeString(b_root);
        }
        svc->Release();
    }
    return out;
}

std::vector<InstalledProgramEntry> SoftwareAuditDetector::detect_installed_programs() {
    std::vector<InstalledProgramEntry> out;
    std::set<std::string> seen;
    const wchar_t* uninst = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    collect_uninstall_key(HKEY_LOCAL_MACHINE, uninst, KEY_WOW64_64KEY, seen, out);
    collect_uninstall_key(HKEY_LOCAL_MACHINE, uninst, KEY_WOW64_32KEY, seen, out);
    collect_uninstall_key(HKEY_CURRENT_USER,  uninst, 0, seen, out);

    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.name < b.name;
    });
    return out;
}

std::vector<WindowsUpdateEntry> SoftwareAuditDetector::detect_windows_updates() {
    std::vector<WindowsUpdateEntry> out;
    ComInitGuard com;

    IWbemLocator* loc = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWbemLocator, reinterpret_cast<void**>(&loc))) || loc == nullptr) {
        return out;
    }

    IWbemServices* svc = nullptr;
    BSTR ns = SysAllocString(L"ROOT\\CIMV2");
    if (SUCCEEDED(loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc)) && svc != nullptr) {
        CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                          RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

        BSTR wql = SysAllocString(L"WQL");
        BSTR query = SysAllocString(L"SELECT HotFixID, Description, InstalledOn, InstalledBy FROM Win32_QuickFixEngineering");
        IEnumWbemClassObject* enumerator = nullptr;
        if (SUCCEEDED(svc->ExecQuery(wql, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                     nullptr, &enumerator)) && enumerator != nullptr) {
            IWbemClassObject* obj = nullptr;
            ULONG ret = 0;
            while (enumerator->Next(WBEM_INFINITE, 1, &obj, &ret) == S_OK && obj != nullptr) {
                auto get_bstr = [&](const wchar_t* prop) -> std::string {
                    VARIANT v{};
                    VariantInit(&v);
                    std::string res;
                    if (SUCCEEDED(obj->Get(prop, 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR && v.bstrVal != nullptr) {
                        res = wide_to_utf8(v.bstrVal);
                    }
                    VariantClear(&v);
                    return res;
                };

                WindowsUpdateEntry u;
                u.hotfix_id = get_bstr(L"HotFixID");
                u.description = get_bstr(L"Description");
                u.installed_on = get_bstr(L"InstalledOn");
                u.installed_by = get_bstr(L"InstalledBy");
                if (!u.hotfix_id.empty()) {
                    out.push_back(std::move(u));
                }
                obj->Release();
            }
            enumerator->Release();
        }
        SysFreeString(wql);
        SysFreeString(query);
        svc->Release();
    }
    SysFreeString(ns);
    loc->Release();
    return out;
}

std::vector<EnvVarEntry> SoftwareAuditDetector::detect_environment_vars() {
    std::vector<EnvVarEntry> out;

    auto read_reg_env = [&](HKEY root, const wchar_t* subkey, const char* scope) {
        HKEY hkey = nullptr;
        if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) return;
        for (DWORD i = 0; ; ++i) {
            wchar_t name[256]{};
            DWORD nlen = 256;
            wchar_t val[4096]{};
            DWORD vsz = sizeof(val);
            DWORD type = 0;
            LONG r = RegEnumValueW(hkey, i, name, &nlen, nullptr, &type, reinterpret_cast<LPBYTE>(val), &vsz);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
                out.push_back({scope, wide_to_utf8(name), wide_to_utf8(val)});
            }
        }
        RegCloseKey(hkey);
    };

    read_reg_env(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", "System");
    read_reg_env(HKEY_CURRENT_USER,  L"Environment", "User");

    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.scope != b.scope) return a.scope < b.scope;
        return a.name < b.name;
    });
    return out;
}

std::vector<CertificateEntry> SoftwareAuditDetector::detect_certificates() {
    std::vector<CertificateEntry> out;
    collect_cert_store(CERT_SYSTEM_STORE_LOCAL_MACHINE, "LocalMachine", L"MY", "My", out);
    collect_cert_store(CERT_SYSTEM_STORE_LOCAL_MACHINE, "LocalMachine", L"TrustedPublisher", "TrustedPublisher", out);
    collect_cert_store(CERT_SYSTEM_STORE_LOCAL_MACHINE, "LocalMachine", L"ROOT", "Root", out);
    collect_cert_store(CERT_SYSTEM_STORE_CURRENT_USER,  "CurrentUser",  L"MY", "My", out);
    return out;
}

#else // Arch Linux / POSIX software audit

namespace {

std::string trim_copy(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    return s;
}

std::string read_first_line(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::string s;
    if (std::getline(f, s)) return trim_copy(s);
    return {};
}

} // namespace

OsSummaryInfo SoftwareAuditDetector::detect_os_summary() {
    OsSummaryInfo os;
    std::ifstream rel("/etc/os-release");
    std::string line;
    while (std::getline(rel, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            std::string v = line.substr(12);
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            os.product_name = v;
        } else if (line.rfind("BUILD_ID=", 0) == 0) {
            os.display_version = line.substr(9);
        }
    }
    if (os.product_name.empty()) os.product_name = "Arch Linux";

    struct utsname uts{};
    if (uname(&uts) == 0) {
        os.build_number = uts.release;
        os.architecture = uts.machine;
        os.computer_name = uts.nodename;
    }
    const char* user = std::getenv("USER");
    os.user_name = user ? user : "unknown";

    std::ifstream upf("/proc/uptime");
    double up_sec = 0.0;
    if (upf >> up_sec) os.uptime_seconds = static_cast<uint64_t>(up_sec);

    std::error_code ec;
    if (std::filesystem::exists("/var/log/pacman.log", ec)) {
        std::ifstream plog("/var/log/pacman.log");
        if (std::getline(plog, line) && line.size() >= 20 && line.front() == '[') {
            auto rb = line.find(']');
            if (rb != std::string::npos) os.install_date = line.substr(1, rb - 1);
        }
    }
    return os;
}

std::vector<ProcessEntry> SoftwareAuditDetector::detect_processes() {
    std::vector<ProcessEntry> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
        std::string pid_str = entry.path().filename().string();
        if (pid_str.empty() || !std::isdigit(static_cast<unsigned char>(pid_str[0]))) continue;
        uint32_t pid = static_cast<uint32_t>(std::strtoul(pid_str.c_str(), nullptr, 10));

        ProcessEntry pe;
        pe.pid = pid;
        pe.name = read_first_line(entry.path() / "comm");
        pe.arch = "x86_64";

        std::ifstream st(entry.path() / "status");
        std::string line;
        while (std::getline(st, line)) {
            if (line.rfind("PPid:", 0) == 0) pe.parent_pid = static_cast<uint32_t>(std::strtoul(line.c_str() + 5, nullptr, 10));
            else if (line.rfind("Threads:", 0) == 0) pe.thread_count = static_cast<uint32_t>(std::strtoul(line.c_str() + 8, nullptr, 10));
            else if (line.rfind("VmRSS:", 0) == 0) {
                uint64_t kb = std::strtoull(line.c_str() + 6, nullptr, 10);
                pe.working_set_mb = static_cast<double>(kb) / 1024.0;
            }
        }
        char exe_buf[512]{};
        ssize_t n = readlink((entry.path() / "exe").c_str(), exe_buf, sizeof(exe_buf) - 1);
        if (n > 0) pe.image_path.assign(exe_buf, static_cast<size_t>(n));
        out.push_back(std::move(pe));
    }
    std::sort(out.begin(), out.end(), [](const ProcessEntry& a, const ProcessEntry& b) {
        return a.working_set_mb > b.working_set_mb;
    });
    return out;
}

void SoftwareAuditDetector::detect_services_and_drivers(
    std::vector<ServiceOrDriverEntry>& out_services,
    std::vector<ServiceOrDriverEntry>& out_drivers
) {
    out_services.clear();
    out_drivers.clear();

    // Systemd services
    FILE* fp = popen("systemctl list-units --type=service --all --no-pager --plain --no-legend 2>/dev/null", "r");
    if (fp) {
        char buf[1024]{};
        while (std::fgets(buf, sizeof(buf), fp)) {
            std::string line = trim_copy(buf);
            if (line.empty()) continue;
            auto sp1 = line.find(' ');
            if (sp1 == std::string::npos) continue;
            ServiceOrDriverEntry se;
            se.name = line.substr(0, sp1);
            if (line.find(" active ") != std::string::npos) se.state = "Running";
            else if (line.find(" failed ") != std::string::npos) se.state = "Failed";
            else se.state = "Inactive";
            se.display_name = trim_copy(line.substr(sp1 + 1));
            se.start_type = "systemd";
            out_services.push_back(std::move(se));
        }
        pclose(fp);
    }

    // Loaded kernel modules (/proc/modules)
    std::ifstream mods("/proc/modules");
    std::string line;
    while (std::getline(mods, line)) {
        auto sp = line.find(' ');
        if (sp == std::string::npos) continue;
        ServiceOrDriverEntry dr;
        dr.name = line.substr(0, sp);
        dr.display_name = dr.name;
        dr.state = "Running";
        dr.start_type = "Kernel Module";
        dr.is_driver = true;
        out_drivers.push_back(std::move(dr));
    }
}

std::vector<StartupEntry> SoftwareAuditDetector::detect_startup_items() {
    std::vector<StartupEntry> out;
    std::error_code ec;
    const char* home = std::getenv("HOME");
    std::vector<std::filesystem::path> dirs = {"/etc/xdg/autostart"};
    if (home) dirs.push_back(std::filesystem::path(home) / ".config/autostart");

    for (const auto& d : dirs) {
        if (!std::filesystem::exists(d, ec)) continue;
        for (const auto& e : std::filesystem::directory_iterator(d, ec)) {
            if (e.path().extension() != ".desktop") continue;
            StartupEntry st;
            st.source = d.string();
            st.name = e.path().stem().string();
            std::ifstream f(e.path());
            std::string line;
            while (std::getline(f, line)) {
                if (line.rfind("Name=", 0) == 0) st.name = line.substr(5);
                else if (line.rfind("Exec=", 0) == 0) st.command = line.substr(5);
                else if (line.rfind("Hidden=true", 0) == 0) st.enabled = false;
            }
            out.push_back(std::move(st));
        }
    }
    return out;
}

std::vector<InstalledProgramEntry> SoftwareAuditDetector::detect_installed_programs() {
    std::vector<InstalledProgramEntry> out;
    std::error_code ec;
    std::filesystem::path pac("/var/lib/pacman/local");
    if (!std::filesystem::exists(pac, ec)) return out;

    for (const auto& entry : std::filesystem::directory_iterator(pac, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::filesystem::path desc = entry.path() / "desc";
        if (!std::filesystem::exists(desc, ec)) continue;
        std::ifstream f(desc);
        std::string line, section;
        InstalledProgramEntry pr;
        while (std::getline(f, line)) {
            line = trim_copy(line);
            if (line.empty()) { section.clear(); continue; }
            if (line.front() == '%' && line.back() == '%') { section = line; continue; }
            if (section == "%NAME%") pr.name = line;
            else if (section == "%VERSION%") pr.version = line;
            else if (section == "%PACKAGER%") pr.publisher = line;
            else if (section == "%INSTALLDATE%") {
                time_t ts = static_cast<time_t>(std::strtoll(line.c_str(), nullptr, 10));
                struct tm tmv{};
                localtime_r(&ts, &tmv);
                char dbuf[32]{};
                std::snprintf(dbuf, sizeof(dbuf), "%04d-%02d-%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
                pr.install_date = dbuf;
            }
        }
        if (!pr.name.empty()) out.push_back(std::move(pr));
    }
    std::sort(out.begin(), out.end(), [](const InstalledProgramEntry& a, const InstalledProgramEntry& b) {
        return a.name < b.name;
    });
    return out;
}

std::vector<WindowsUpdateEntry> SoftwareAuditDetector::detect_windows_updates() {
    std::vector<WindowsUpdateEntry> out;
    struct utsname uts{};
    if (uname(&uts) == 0) {
        out.push_back({uts.release, "Running Linux Kernel", uts.version, "pacman"});
    }
    return out;
}

std::vector<EnvVarEntry> SoftwareAuditDetector::detect_environment_vars() {
    std::vector<EnvVarEntry> out;
    if (environ) {
        for (char** env = environ; *env != nullptr; ++env) {
            std::string entry(*env);
            auto eq = entry.find('=');
            if (eq != std::string::npos) {
                out.push_back({"Process", entry.substr(0, eq), entry.substr(eq + 1)});
            }
        }
    }
    return out;
}

std::vector<CertificateEntry> SoftwareAuditDetector::detect_certificates() {
    std::vector<CertificateEntry> out;
    std::error_code ec;
    std::filesystem::path certs("/etc/ssl/certs");
    if (std::filesystem::exists(certs, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(certs, ec)) {
            if (entry.path().extension() == ".pem" || entry.path().extension() == ".crt") {
                out.push_back({"System", "/etc/ssl/certs", entry.path().stem().string(), "CA Store", "-", "-"});
                if (out.size() >= 256) break;
            }
        }
    }
    return out;
}

#endif // _WIN32

SoftwareAuditSnapshot SoftwareAuditDetector::detect_all() {
    SoftwareAuditSnapshot snap;
    snap.os = detect_os_summary();
    snap.processes = detect_processes();
    detect_services_and_drivers(snap.services, snap.drivers);
    snap.startup_items = detect_startup_items();
    snap.programs = detect_installed_programs();
    snap.updates = detect_windows_updates();
    snap.env_vars = detect_environment_vars();
    snap.certificates = detect_certificates();
    snap.security = detect_security_audit();
    snap.batteries = detect_batteries();
    return snap;
}

} // namespace vortex64
