// Strata - drives: safely removing them, and how healthy they are (see storage.h)
#include "storage.h"
#include <winioctl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <wbemidl.h>
#include <thread>
#include <map>

namespace {
// GUID_DEVINTERFACE_DISK {53f56307-b6bf-11d0-94f2-00a0c91efb8b}
const GUID kDiskInterface = {0x53f56307, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};
const CLSID kCLSID_WbemLocator = {0x4590f811, 0x1d3a, 0x11d0, {0x89, 0x1f, 0x00, 0xaa, 0x00, 0x4b, 0x2e, 0x24}};
const IID kIID_IWbemLocator = {0xdc12a687, 0x737f, 0x11cf, {0x88, 0x4d, 0x00, 0xaa, 0x00, 0x4b, 0x2e, 0x24}};

// Storage query structures, spelled out here so older SDK headers don't matter
struct PropQuery { DWORD PropertyId; DWORD QueryType; BYTE Extra[1]; };
struct TempInfo { WORD Index; SHORT Temperature; SHORT OverThreshold; SHORT UnderThreshold; BOOLEAN OverChangable, UnderChangable, EventGenerated; BYTE R0; DWORD R1; };
struct TempDesc { DWORD Version, Size; SHORT Critical, Warning; WORD InfoCount; BYTE R0[2]; DWORD R1[2]; TempInfo Info[1]; };
struct ProtoData { DWORD ProtocolType, DataType, RequestValue, RequestSubValue, DataOffset, DataLength, Fixed, Sub2, Sub3, Sub4; };
struct ProtoDesc { DWORD Version, Size; ProtoData Data; };
constexpr DWORD kPropDevice = 0, kPropProtocolSpecific = 50, kPropDeviceTemperature = 52;
constexpr DWORD kProtocolNvme = 3, kNvmeDataLogPage = 2, kNvmeLogHealth = 2;

HANDLE OpenVolume(const std::wstring& root, DWORD access) {
    std::wstring v = L"\\\\.\\" + root.substr(0, 2);
    return CreateFileW(v.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
}

bool DeviceNumber(HANDLE h, STORAGE_DEVICE_NUMBER& n) {
    DWORD got = 0;
    return DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &n, sizeof(n), &got, nullptr) != FALSE;
}

std::wstring Trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == 0)) s.pop_back();
    size_t a = s.find_first_not_of(' ');
    s = a == std::string::npos ? "" : s.substr(a);
    return std::wstring(s.begin(), s.end());
}

const wchar_t* BusName(DWORD bus) {
    switch (bus) {
        case 17: return L"NVMe";
        case 11: return L"SATA";
        case 7: return L"USB";
        case 3: return L"ATA";
        case 10: return L"SAS";
        case 12: return L"SD card";
        case 13: return L"MMC";
        case 4: return L"FireWire";
        case 8: return L"RAID";
        case 14: return L"Virtual";
        case 15: return L"Virtual";
        default: return L"";
    }
}

void QueryDescriptor(HANDLE h, DriveExtra& x, DWORD& bus, bool& removableMedia) {
    PropQuery q{kPropDevice, 0, {0}};
    BYTE buf[1024] = {};
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf, sizeof(buf), &got, nullptr)) return;
    auto* d = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf);
    bus = d->BusType;
    removableMedia = d->RemovableMedia != FALSE;
    auto str = [&](DWORD off) { return off && off < got ? std::string(reinterpret_cast<char*>(buf) + off) : std::string(); };
    std::wstring vendor = Trim(str(d->VendorIdOffset)), product = Trim(str(d->ProductIdOffset));
    x.model = vendor.empty() || product.rfind(vendor, 0) == 0 ? product : vendor + L" " + product;
    x.bus = BusName(bus);
}

void QueryTemperature(HANDLE h, DriveExtra& x) {
    PropQuery q{kPropDeviceTemperature, 0, {0}};
    BYTE buf[512] = {};
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf, sizeof(buf), &got, nullptr)) return;
    auto* d = reinterpret_cast<TempDesc*>(buf);
    if (got < sizeof(TempDesc) || d->InfoCount == 0) return;
    int t = d->Info[0].Temperature;
    if (t > -40 && t < 150) x.tempC = t;
    if (d->Warning > 0 && x.tempC >= d->Warning) {
        x.health = std::max(x.health, 1);
        x.healthWhy = L"It's running hot (" + std::to_wstring(x.tempC) + L"\x00B0" L"C)";
    }
}

// NVMe drives report their own health log: warnings, wear and temperature
bool QueryNvmeHealth(HANDLE h, DriveExtra& x) {
    struct Buf { DWORD PropertyId, QueryType; ProtoData Data; BYTE Log[512]; } b{};
    b.PropertyId = kPropProtocolSpecific;
    b.QueryType = 0;
    b.Data.ProtocolType = kProtocolNvme;
    b.Data.DataType = kNvmeDataLogPage;
    b.Data.RequestValue = kNvmeLogHealth;
    b.Data.DataOffset = sizeof(ProtoData);
    b.Data.DataLength = sizeof(b.Log);
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &b, sizeof(b), &b, sizeof(b), &got, nullptr)) return false;
    auto* desc = reinterpret_cast<ProtoDesc*>(&b);
    if (desc->Version != sizeof(ProtoDesc) || desc->Size != sizeof(ProtoDesc)) return false;
    if (desc->Data.DataOffset < sizeof(ProtoData) || desc->Data.DataLength < 200) return false;
    const BYTE* log = reinterpret_cast<const BYTE*>(&desc->Data) + desc->Data.DataOffset;
    if (log + 176 > reinterpret_cast<const BYTE*>(&b) + sizeof(b)) return false;
    BYTE warn = log[0];
    int kelvin = log[1] | (log[2] << 8);
    int spare = log[3], spareMin = log[4], used = log[5];
    uint64_t hours = 0;
    for (int i = 7; i >= 0; --i) hours = (hours << 8) | log[128 + i];
    if (kelvin > 200 && kelvin < 420) x.tempC = kelvin - 273;
    x.wornPct = used;
    x.powerOnHours = hours;
    x.health = 0;
    if (warn & 0x04) { x.health = 2; x.healthWhy = L"It reports that its reliability is degraded"; }
    else if (warn & 0x08) { x.health = 2; x.healthWhy = L"It has switched itself to read-only"; }
    else if (warn & 0x01 || (spareMin && spare < spareMin)) { x.health = 2; x.healthWhy = L"Its spare space has run low"; }
    else if (warn & 0x02) { x.health = 1; x.healthWhy = L"It's running hot"; }
    else if (used >= 100) { x.health = 1; x.healthWhy = L"It has used up its rated life"; }
    else if (used >= 90) { x.health = 1; x.healthWhy = L"It has used " + std::to_wstring(used) + L"% of its rated life"; }
    return true;
}

// Windows' own verdict for each physical disk (works without admin rights)
std::map<int, std::pair<int, std::wstring>> WmiDiskHealth() {
    std::map<int, std::pair<int, std::wstring>> out;   // disk number -> (health, friendly name)
    IWbemLocator* loc = nullptr;
    IWbemServices* svc = nullptr;
    IEnumWbemClassObject* en = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, kIID_IWbemLocator, (void**)&loc))) return out;
    BSTR ns = SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage");
    HRESULT hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
    SysFreeString(ns);
    if (SUCCEEDED(hr)) {
        CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(L"SELECT DeviceId, FriendlyName, HealthStatus FROM MSFT_PhysicalDisk");
        hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
        SysFreeString(lang);
        SysFreeString(q);
        while (SUCCEEDED(hr) && en) {
            IWbemClassObject* o = nullptr;
            ULONG n = 0;
            if (en->Next(5000, 1, &o, &n) != S_OK || !n) break;
            VARIANT id, name, health;
            VariantInit(&id); VariantInit(&name); VariantInit(&health);
            o->Get(L"DeviceId", 0, &id, nullptr, nullptr);
            o->Get(L"FriendlyName", 0, &name, nullptr, nullptr);
            o->Get(L"HealthStatus", 0, &health, nullptr, nullptr);
            if (id.vt == VT_BSTR && id.bstrVal) {
                int disk = _wtoi(id.bstrVal);
                int hs = health.vt == VT_I4 || health.vt == VT_UI2 || health.vt == VT_I2 ? (health.vt == VT_I4 ? health.lVal : health.uiVal) : 5;
                int h = hs == 0 ? 0 : hs == 1 ? 1 : hs == 2 ? 2 : -1;
                out[disk] = {h, name.vt == VT_BSTR && name.bstrVal ? std::wstring(name.bstrVal) : std::wstring()};
            }
            VariantClear(&id); VariantClear(&name); VariantClear(&health);
            o->Release();
        }
    }
    if (en) en->Release();
    if (svc) svc->Release();
    loc->Release();
    return out;
}
}  // namespace

std::vector<DriveExtra> StorageQuery(const std::vector<std::wstring>& roots) {
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto wmi = WmiDiskHealth();
        wchar_t winDir[MAX_PATH] = {};
        GetWindowsDirectoryW(winDir, MAX_PATH);
        std::vector<DriveExtra> result;
        auto* out = &result;
        for (auto& root : roots) {
            if (root.size() < 2 || root[1] != L':') continue;
            DriveExtra x;
            x.root = root;
            UINT type = GetDriveTypeW(root.c_str());
            if (type == DRIVE_REMOTE || type == DRIVE_CDROM || type == DRIVE_NO_ROOT_DIR) { out->push_back(x); continue; }
            HANDLE h = OpenVolume(root, 0);
            DWORD bus = 0;
            bool removableMedia = false;
            int disk = -1;
            if (h != INVALID_HANDLE_VALUE) {
                QueryDescriptor(h, x, bus, removableMedia);
                STORAGE_DEVICE_NUMBER dn{};
                if (DeviceNumber(h, dn) && dn.DeviceType == FILE_DEVICE_DISK) disk = (int)dn.DeviceNumber;
                bool nvme = QueryNvmeHealth(h, x);
                if (!nvme) {
                    // some drives only answer on a handle that can read (often needs admin): try, quietly
                    HANDLE rw = OpenVolume(root, GENERIC_READ | GENERIC_WRITE);
                    if (rw != INVALID_HANDLE_VALUE) { nvme = QueryNvmeHealth(rw, x); CloseHandle(rw); }
                }
                if (x.tempC < 0) QueryTemperature(h, x);
                CloseHandle(h);
            }
            auto w = disk >= 0 ? wmi.find(disk) : wmi.end();
            if (w != wmi.end()) {
                if (!w->second.second.empty()) x.model = w->second.second;
                if (w->second.first > x.health) {
                    x.health = w->second.first;
                    if (x.health == 1 && x.healthWhy.empty()) x.healthWhy = L"Windows reports a warning for this drive";
                    if (x.health == 2 && x.healthWhy.empty()) x.healthWhy = L"Windows reports this drive as unhealthy";
                } else if (x.health < 0) {
                    x.health = w->second.first;
                }
            }
            bool system = towupper(root[0]) == towupper(winDir[0]);
            x.ejectable = !system && (type == DRIVE_REMOVABLE || bus == 7 /*USB*/ || bus == 4 /*1394*/ || bus == 12 /*SD*/ || bus == 13 /*MMC*/);
            out->push_back(x);
        }
        if (SUCCEEDED(co)) CoUninitialize();
        return result;
}

void StorageQueryAsync(HWND notify, const std::vector<std::wstring>& roots) {
    std::thread([notify, roots] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        auto* out = new std::vector<DriveExtra>(StorageQuery(roots));
        if (!PostMessageW(notify, WM_STRATA_STORAGE, 0, (LPARAM)out)) delete out;
    }).detach();
}

// ---------------------------------------------------------------- safely removing a drive
static bool DiskDevInst(DWORD number, DEVINST& inst) {
    HDEVINFO set = SetupDiGetClassDevsW(&kDiskInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    SP_DEVICE_INTERFACE_DATA ifd{sizeof(ifd)};
    for (DWORD i = 0; !found && SetupDiEnumDeviceInterfaces(set, nullptr, &kDiskInterface, i, &ifd); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::vector<BYTE> buf(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA dev{sizeof(dev)};
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, detail, need, nullptr, &dev)) continue;
        HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        STORAGE_DEVICE_NUMBER dn{};
        if (DeviceNumber(h, dn) && dn.DeviceNumber == number && dn.DeviceType == FILE_DEVICE_DISK) { inst = dev.DevInst; found = true; }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

void EjectDriveAsync(HWND notify, const std::wstring& root) {
    std::thread([notify, root] {
        auto* r = new EjectResult;
        r->root = root;
        std::wstring name = root.substr(0, 2);
        HANDLE h = OpenVolume(root, 0);
        STORAGE_DEVICE_NUMBER dn{};
        bool haveNumber = h != INVALID_HANDLE_VALUE && DeviceNumber(h, dn);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        DEVINST disk = 0;
        if (!haveNumber || !DiskDevInst(dn.DeviceNumber, disk)) {
            r->message = L"Windows didn't let Strata find the device behind " + name + L".";
        } else {
            // the removable device is the disk's parent (the USB storage device itself)
            DEVINST target = disk, parent = 0;
            if (CM_Get_Parent(&parent, disk, 0) == CR_SUCCESS) target = parent;
            PNP_VETO_TYPE veto = PNP_VetoTypeUnknown;
            wchar_t vetoName[MAX_PATH] = {};
            for (int attempt = 0; attempt < 3; ++attempt) {
                veto = PNP_VetoTypeUnknown;
                vetoName[0] = 0;
                CONFIGRET cr = CM_Request_Device_EjectW(target, &veto, vetoName, MAX_PATH, 0);
                if (cr == CR_SUCCESS && veto == PNP_VetoTypeUnknown) { r->ok = true; break; }
                Sleep(600);   // something might just be finishing with it
            }
            if (!r->ok) {
                std::wstring who = vetoName;
                switch (veto) {
                    case PNP_VetoWindowsApp:
                        r->message = who.empty() ? L"A program is still using it." : L"\"" + who + L"\" is still using it.";
                        break;
                    case PNP_VetoWindowsService:
                        r->message = L"The Windows service \"" + who + L"\" is still using it.";
                        break;
                    case PNP_VetoInsufficientRights:
                        r->message = L"Windows needs administrator rights to remove it.";
                        break;
                    case PNP_VetoIllegalDeviceRequest: case PNP_VetoNonDisableable:
                        r->message = L"Windows doesn't allow this drive to be removed while it's running.";
                        break;
                    default:
                        r->message = L"Something still has files open on it. Close any programs or windows using it (File Explorer, an open document, a "
                                     L"backup or sync app) and try again.";
                        break;
                }
            }
        }
        if (!PostMessageW(notify, WM_STRATA_EJECT, 0, (LPARAM)r)) delete r;
    }).detach();
}
