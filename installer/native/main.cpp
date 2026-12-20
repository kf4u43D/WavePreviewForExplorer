#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <optional>
#include <sstream>
#include <stop_token>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include "RegistrySupport.h"
#include "ThumbnailRefresh.h"
#include "../../src/Common/Guids.h"

#ifdef _MSC_VER
// Both installer entry points can show the form. Use the user's Windows visual style.
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {
using namespace wpv::installer;
// Unit tests replace both roots with handles below a private test key.
HKEY userRegistryRoot = HKEY_CURRENT_USER;
HKEY classesRegistryRoot = HKEY_CLASSES_ROOT;
constexpr wchar_t kProductName[] = L"AudioPreview for Explorer";
constexpr wchar_t kPublisherName[] = L"AudioPreview";
constexpr wchar_t kInstallFolderName[] = L"AudioPreviewForExplorer";
constexpr wchar_t kShellExtensionDllName[] = L"AudioPreviewShellExtension.dll";
constexpr wchar_t kLegacyShellExtensionDllName[] = L"WavePreviewShellExtension.dll";
constexpr wchar_t kInstallerExeName[] = L"AudioPreviewInstaller.exe";
constexpr wchar_t kInstallerGuiExeName[] = L"AudioPreviewInstallerGui.exe";
constexpr wchar_t kLegacyInstallerExeName[] = L"WavePreviewInstaller.exe";
constexpr wchar_t kLegacyInstallerGuiExeName[] = L"WavePreviewInstallerGui.exe";
constexpr wchar_t kInstallSubkey[] = L"Software\\AudioPreviewForExplorer\\Install";
constexpr wchar_t kLegacyInstallSubkey[] = L"Software\\WavePreviewForExplorer\\Install";
constexpr wchar_t kPreviewOptionsSubkey[] = L"Software\\AudioPreviewForExplorer\\Preview";
constexpr wchar_t kLegacyPreviewOptionsSubkey[] = L"Software\\WavePreviewForExplorer\\Preview";
constexpr wchar_t kUninstallSubkey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\AudioPreviewForExplorer";
constexpr wchar_t kLegacyUninstallSubkey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\WavePreviewForExplorer";
constexpr wchar_t kClassesRoot[] = L"Software\\Classes";
constexpr wchar_t kAssociationManifestSubkey[] = L"Software\\AudioPreviewForExplorer\\Associations";
constexpr wchar_t kApprovedSubkey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved";
constexpr wchar_t kPreviewHandlersSubkey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers";

constexpr wchar_t kPreviewClsid[] = WPV_CLSID_PREVIEW_HANDLER_WSTRING;
constexpr wchar_t kThumbnailClsid[] = WPV_CLSID_THUMBNAIL_PROVIDER_WSTRING;
constexpr wchar_t kPreviewHandlerGuid[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
constexpr wchar_t kThumbnailHandlerGuid[] = L"{e357fccd-a995-4576-b01f-234630154e96}";
constexpr wchar_t kPrevhostAppId[] = L"{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}";

enum class OptionAction {
  None,
  SetOff,
  SetOn,
  Remove,
};

struct InstallerOptions {
  std::wstring command = L"help";
  std::filesystem::path thumbnailFolder;
  bool recursive = false;
  std::filesystem::path sourceDll;
  std::filesystem::path installDir;
  std::vector<std::wstring> extensions{L".wav", L".wave"};
  bool extensionsSpecified = false;
  bool preview = true;
  bool thumbnail = true;
  bool restartExplorer = false;
  bool keepSettings = false;
  bool resetOptions = false;
  OptionAction enableAudio = OptionAction::None;
  OptionAction autoPlay = OptionAction::None;
  OptionAction spaceToPlay = OptionAction::None;
  OptionAction musicColumns = OptionAction::None;
};

std::wstring toLower(std::wstring value) {
  std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
    return static_cast<wchar_t>(std::towlower(ch));
  });
  return value;
}

bool iequals(std::wstring_view left, std::wstring_view right) {
  return toLower(std::wstring(left)) == toLower(std::wstring(right));
}

std::wstring quote(const std::filesystem::path& path) {
  return L"\"" + path.wstring() + L"\"";
}

std::wstring joinPathForRegistry(const std::wstring& left, const std::wstring& right) {
  if (left.empty()) return right;
  if (right.empty()) return left;
  return left + L"\\" + right;
}

std::wstring normalizeExtension(std::wstring extension) {
  if (extension.empty()) return extension;
  if (extension.front() != L'.') extension.insert(extension.begin(), L'.');
  return toLower(std::move(extension));
}

std::vector<std::wstring> splitExtensions(const std::wstring& value) {
  std::vector<std::wstring> extensions;
  std::wstringstream stream(value);
  std::wstring item;
  while (std::getline(stream, item, L',')) {
    const auto first = item.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) continue;
    extensions.push_back(normalizeExtension(item.substr(first, item.find_last_not_of(L" \t\r\n") - first + 1)));
  }
  return extensions;
}

bool validExtension(const std::wstring& extension) {
  return extension.size() >= 2 && extension.size() <= 64 && extension.front() == L'.' &&
         extension.back() != L'.' && extension.find(L"..") == std::wstring::npos &&
         std::all_of(extension.begin() + 1, extension.end(), [](wchar_t ch) {
           return std::iswalnum(ch) || ch == L'.' || ch == L'_' || ch == L'-';
         });
}

bool validExtensions(const std::vector<std::wstring>& extensions) {
  if (extensions.empty()) {
    std::wcerr << L"Enter at least one file extension, for example .wav,.wave.\n";
    return false;
  }
  for (const auto& extension : extensions) {
    if (!validExtension(extension)) {
      std::wcerr << L"Invalid file extension: " << extension << L". Enter extensions separated by commas.\n";
      return false;
    }
  }
  return true;
}

std::filesystem::path modulePath() {
  std::wstring buffer(MAX_PATH, L'\0');
  while (true) {
    const auto written = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (written == 0) return {};
    if (written < buffer.size() - 1) {
      buffer.resize(written);
      return buffer;
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::filesystem::path defaultInstallDir() {
  PWSTR rawPath = nullptr;
  const auto hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath);
  if (FAILED(hr) || rawPath == nullptr) {
    return std::filesystem::temp_directory_path() / kInstallFolderName;
  }

  std::filesystem::path path(rawPath);
  CoTaskMemFree(rawPath);
  return path / kInstallFolderName;
}

bool createKey(HKEY root, const std::wstring& subkey, RegistryKey& out) {
  HKEY key = nullptr;
  const auto status = RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE | KEY_READ, nullptr, &key, nullptr);
  if (status != ERROR_SUCCESS) {
    std::wcerr << L"Registry create failed: " << subkey << L" (" << status << L")\n";
    return false;
  }
  out.key = key;
  return true;
}

bool openKey(HKEY root, const std::wstring& subkey, REGSAM access, RegistryKey& out) {
  HKEY key = nullptr;
  const auto status = RegOpenKeyExW(root, subkey.c_str(), 0, access, &key);
  if (status != ERROR_SUCCESS) return false;
  out.key = key;
  return true;
}

bool setStringValue(HKEY key, const wchar_t* name, const std::wstring& value) {
  const auto bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  const auto status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
  if (status != ERROR_SUCCESS) {
    std::wcerr << L"Registry string write failed (" << status << L")\n";
    return false;
  }
  return true;
}

bool setDwordValue(HKEY key, const wchar_t* name, DWORD value) {
  const auto status = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
  if (status != ERROR_SUCCESS) {
    std::wcerr << L"Registry DWORD write failed (" << status << L")\n";
    return false;
  }
  return true;
}

bool setDefaultString(HKEY root, const std::wstring& subkey, const std::wstring& value) {
  RegistryKey key;
  if (!createKey(root, subkey, key)) return false;
  return setStringValue(key.key, nullptr, value);
}

std::optional<std::wstring> readStringValue(HKEY root, const std::wstring& subkey, const wchar_t* name) {
  DWORD type = 0;
  DWORD bytes = 0;
  auto status = RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, &type, nullptr, &bytes);
  if (status != ERROR_SUCCESS || bytes == 0 || bytes % sizeof(wchar_t) != 0) return std::nullopt;

  std::wstring value(bytes / sizeof(wchar_t), L'\0');
  status = RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, &type, value.data(), &bytes);
  if (status != ERROR_SUCCESS || bytes % sizeof(wchar_t) != 0) return std::nullopt;
  while (!value.empty() && value.back() == L'\0') value.pop_back();
  if (value.find(L'\0') != std::wstring::npos) return std::nullopt;
  return value;
}

std::optional<DWORD> readDwordValue(HKEY root, const std::wstring& subkey, const wchar_t* name) {
  DWORD value = 0;
  DWORD bytes = sizeof(value);
  const auto status = RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
  if (status != ERROR_SUCCESS) return std::nullopt;
  return value;
}

std::optional<std::wstring> readInstallValue(const wchar_t* name) {
  auto value = readStringValue(userRegistryRoot, kInstallSubkey, name);
  if (value.has_value()) return value;
  return readStringValue(userRegistryRoot, kLegacyInstallSubkey, name);
}

std::optional<DWORD> readPreviewOption(const wchar_t* name) {
  auto value = readDwordValue(userRegistryRoot, kPreviewOptionsSubkey, name);
  if (value.has_value()) return value;
  return readDwordValue(userRegistryRoot, kLegacyPreviewOptionsSubkey, name);
}

bool deleteTreeIfPresent(HKEY root, const std::wstring& subkey) {
  const auto status = RegDeleteTreeW(root, subkey.c_str());
  if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND) {
    std::wcerr << L"Registry delete failed: " << subkey << L" (" << status << L")\n";
    return false;
  }
  return true;
}

bool deleteValueIfPresent(HKEY root, const std::wstring& subkey, const wchar_t* name) {
  return WriteRegistryValue(root, subkey, name ? name : L"", std::nullopt);
}

std::wstring classesSubkey(const std::wstring& relative) {
  return joinPathForRegistry(kClassesRoot, relative);
}

std::optional<std::wstring> currentProgIdForExtension(const std::wstring& extension) {
  return readStringValue(classesRegistryRoot, extension, nullptr);
}

bool registerComServer(const std::wstring& clsid,
                       const std::wstring& name,
                       const std::filesystem::path& dllPath,
                       const std::optional<std::wstring>& appId) {
  const auto clsidKey = classesSubkey(joinPathForRegistry(L"CLSID", clsid));
  const auto inprocKey = joinPathForRegistry(clsidKey, L"InprocServer32");
  if (!setDefaultString(userRegistryRoot, clsidKey, name)) return false;
  if (!setDefaultString(userRegistryRoot, inprocKey, dllPath.wstring())) return false;

  RegistryKey key;
  if (!createKey(userRegistryRoot, inprocKey, key)) return false;
  if (!setStringValue(key.key, L"ThreadingModel", L"Apartment")) return false;

  if (appId.has_value()) {
    RegistryKey clsidRegistryKey;
    if (!createKey(userRegistryRoot, clsidKey, clsidRegistryKey)) return false;
    if (!setStringValue(clsidRegistryKey.key, L"AppID", appId.value())) return false;
  }

  return true;
}

struct AssociationBackup {
  std::wstring path;
  std::wstring owner;
  std::optional<RegistryValue> previous;
};

bool readAssociationManifest(std::vector<AssociationBackup>& records) {
  records.clear();
  RegistryKey key;
  const auto status = RegOpenKeyExW(userRegistryRoot, kAssociationManifestSubkey, 0, KEY_READ, &key.key);
  if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
  if (status != ERROR_SUCCESS) return false;
  for (DWORD index = 0; ; ++index) {
    wchar_t name[256];
    DWORD length = static_cast<DWORD>(std::size(name));
    const auto result = RegEnumKeyExW(key.key, index, name, &length, nullptr, nullptr, nullptr, nullptr);
    if (result == ERROR_NO_MORE_ITEMS) return true;
    if (result != ERROR_SUCCESS || index >= 4096) return false;
    const auto path = readStringValue(key.key, name, L"Path");
    const auto owner = readStringValue(key.key, name, L"Owner");
    if (!path || !owner || path->find(std::wstring(kClassesRoot) + L"\\") != 0) return false;
    const auto expectedSuffix = std::wstring(L"\\shellex\\") +
        (iequals(*owner, kPreviewClsid) ? kPreviewHandlerGuid : kThumbnailHandlerGuid);
    if ((!iequals(*owner, kPreviewClsid) && !iequals(*owner, kThumbnailClsid)) ||
        !toLower(*path).ends_with(toLower(expectedSuffix))) return false;
    AssociationBackup record{*path, *owner, std::nullopt};
    if (!ReadRegistryValue(key.key, name, L"Previous", record.previous)) return false;
    records.push_back(std::move(record));
  }
}

bool registerAssociation(const std::wstring& keyPath, const std::wstring& handlerGuid, const std::wstring& clsid) {
  const auto path = joinPathForRegistry(keyPath, joinPathForRegistry(L"shellex", handlerGuid));
  std::vector<AssociationBackup> records;
  if (!readAssociationManifest(records)) return false;
  const auto existing = std::find_if(records.begin(), records.end(), [&](const auto& record) {
    return iequals(record.path, path);
  });
  if (existing == records.end()) {
    std::optional<RegistryValue> previous;
    if (!ReadRegistryValue(userRegistryRoot, path, L"", previous)) return false;
    // Legacy installations have no backup; do not restore our own orphaned CLSID.
    const auto current = readStringValue(userRegistryRoot, path, nullptr);
    if (current && iequals(*current, clsid)) previous.reset();
    const auto recordPath = joinPathForRegistry(kAssociationManifestSubkey, std::to_wstring(records.size()));
    RegistryKey key;
    if (!createKey(userRegistryRoot, recordPath, key) ||
        !setStringValue(key.key, L"Path", path) || !setStringValue(key.key, L"Owner", clsid) ||
        !WriteRegistryValue(userRegistryRoot, recordPath, L"Previous", previous)) return false;
  }
  // Persist the backup before replacing an association.
  return setDefaultString(userRegistryRoot, path, clsid);
}

bool removeOwnedAssociation(const std::wstring& path, const std::wstring& owner,
                            const std::optional<RegistryValue>& previous = std::nullopt) {
  std::optional<RegistryValue> current;
  if (!ReadRegistryValue(userRegistryRoot, path, L"", current)) return false;
  if (!current || current->type != REG_SZ || current->bytes.size() % sizeof(wchar_t) != 0) return true;
  std::wstring value(current->bytes.size() / sizeof(wchar_t), L'\0');
  if (!current->bytes.empty()) std::memcpy(value.data(), current->bytes.data(), current->bytes.size());
  while (!value.empty() && value.back() == L'\0') value.pop_back();
  if (!iequals(value, owner)) return true;
  if (!WriteRegistryValue(userRegistryRoot, path, L"", previous)) return false;
  RemoveEmptyRegistryKey(userRegistryRoot, path);
  return true;
}

std::vector<std::wstring> associationKeysForExtension(const std::wstring& extension) {
  // Uninstall can also read legacy metadata written outside of this installer.
  if (!validExtension(extension)) return {};
  std::vector<std::wstring> keys{
      classesSubkey(extension),
      classesSubkey(joinPathForRegistry(L"SystemFileAssociations", extension)),
  };

  const auto progId = currentProgIdForExtension(extension);
  if (progId.has_value() && !progId->empty()) {
    keys.push_back(classesSubkey(progId.value()));
    std::wcout << L"Detected " << extension << L" ProgID: " << progId.value() << L"\n";
  }
  return keys;
}

bool registerShellProviders(const InstallerOptions& options, const std::filesystem::path& dllPath) {
  if (options.thumbnail) {
    if (!registerComServer(kThumbnailClsid, L"AudioPreview Thumbnail Provider", dllPath, std::nullopt)) return false;
  }
  if (options.preview) {
    if (!registerComServer(kPreviewClsid, L"AudioPreview Preview Handler", dllPath, std::wstring(kPrevhostAppId))) return false;
  }

  RegistryKey approvedKey;
  if (!createKey(userRegistryRoot, kApprovedSubkey, approvedKey)) return false;
  if (options.thumbnail && !setStringValue(approvedKey.key, kThumbnailClsid, L"AudioPreview Thumbnail Provider")) return false;
  if (options.preview && !setStringValue(approvedKey.key, kPreviewClsid, L"AudioPreview Preview Handler")) return false;

  if (options.preview) {
    RegistryKey previewHandlersKey;
    if (!createKey(userRegistryRoot, kPreviewHandlersSubkey, previewHandlersKey)) return false;
    if (!setStringValue(previewHandlersKey.key, kPreviewClsid, L"AudioPreview Preview Handler")) return false;
  }

  for (const auto& extension : options.extensions) {
    for (const auto& associationKey : associationKeysForExtension(extension)) {
      if (options.thumbnail && !registerAssociation(associationKey, kThumbnailHandlerGuid, kThumbnailClsid)) return false;
      if (options.preview && !registerAssociation(associationKey, kPreviewHandlerGuid, kPreviewClsid)) return false;
    }
  }

  return true;
}

bool unregisterShellProviders(const std::vector<std::wstring>& extensions) {
  std::vector<AssociationBackup> records;
  if (!readAssociationManifest(records)) return false;
  bool ok = true;
  for (const auto& record : records)
    ok = removeOwnedAssociation(record.path, record.owner, record.previous) && ok;
  // Ownership checks also make migration from pre-manifest/dev versions safe.
  for (const auto& extension : extensions) {
    for (const auto& associationKey : associationKeysForExtension(extension)) {
      for (const auto& handler : {std::pair{kThumbnailHandlerGuid, kThumbnailClsid},
                                  std::pair{kPreviewHandlerGuid, kPreviewClsid}}) {
        const auto path = joinPathForRegistry(associationKey, joinPathForRegistry(L"shellex", handler.first));
        const auto recorded = std::any_of(records.begin(), records.end(), [&](const auto& record) {
          return iequals(record.path, path);
        });
        if (!recorded) ok = removeOwnedAssociation(path, handler.second) && ok;
      }
    }
  }
  if (!ok) return false; // Keep the manifest so a failed uninstall can be retried.
  ok = deleteValueIfPresent(userRegistryRoot, kApprovedSubkey, kThumbnailClsid) && ok;
  ok = deleteValueIfPresent(userRegistryRoot, kApprovedSubkey, kPreviewClsid) && ok;
  ok = deleteValueIfPresent(userRegistryRoot, kPreviewHandlersSubkey, kPreviewClsid) && ok;
  ok = deleteTreeIfPresent(userRegistryRoot, classesSubkey(joinPathForRegistry(L"CLSID", kThumbnailClsid))) && ok;
  ok = deleteTreeIfPresent(userRegistryRoot, classesSubkey(joinPathForRegistry(L"CLSID", kPreviewClsid))) && ok;
  if (ok) ok = deleteTreeIfPresent(userRegistryRoot, kAssociationManifestSubkey);
  return ok;
}

bool watchRegistration(RegistryTransaction& transaction, const std::vector<std::wstring>& extensions) {
  std::vector<AssociationBackup> records;
  if (!readAssociationManifest(records)) return false;
  // The key may be shared with another provider. Only its default value is ours to modify.
  for (const auto& record : records) if (!transaction.WatchValue(record.path, L"")) return false;
  for (const auto& extension : extensions) {
    for (const auto& key : associationKeysForExtension(extension)) {
      for (const auto* handler : {kThumbnailHandlerGuid, kPreviewHandlerGuid})
        if (!transaction.WatchValue(joinPathForRegistry(key, joinPathForRegistry(L"shellex", handler)), L"")) return false;
    }
  }
  for (const auto* path : {kAssociationManifestSubkey, kInstallSubkey, kLegacyInstallSubkey,
                          kPreviewOptionsSubkey, kLegacyPreviewOptionsSubkey,
                          kUninstallSubkey, kLegacyUninstallSubkey})
    if (!transaction.WatchTree(path)) return false;
  for (const auto* clsid : {kThumbnailClsid, kPreviewClsid}) {
    if (!transaction.WatchTree(classesSubkey(joinPathForRegistry(L"CLSID", clsid))) ||
        !transaction.WatchValue(kApprovedSubkey, clsid)) return false;
  }
  return transaction.WatchValue(kPreviewHandlersSubkey, kPreviewClsid);
}

bool applyOption(const wchar_t* name, OptionAction action) {
  if (action == OptionAction::None) return true;

  RegistryKey key;
  if (!createKey(userRegistryRoot, kPreviewOptionsSubkey, key)) return false;

  if (action == OptionAction::Remove) {
    const auto status = RegDeleteValueW(key.key, name);
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) {
      std::wcerr << L"Failed to remove option " << name << L" (" << status << L")\n";
      return false;
    }
    return true;
  }

  return setDwordValue(key.key, name, action == OptionAction::SetOn ? 1 : 0);
}

bool applyPreviewOptions(const InstallerOptions& options, bool installDefaults) {
  auto enableAudio = options.enableAudio;
  auto autoPlay = options.autoPlay;
  auto spaceToPlay = options.spaceToPlay;

  if (installDefaults) {
    if (enableAudio == OptionAction::None) enableAudio = OptionAction::SetOn;
    if (autoPlay == OptionAction::None) autoPlay = OptionAction::SetOff;
    if (spaceToPlay == OptionAction::None) spaceToPlay = OptionAction::SetOn;
  }

  return applyOption(L"EnableAudio", enableAudio) &&
         applyOption(L"AutoPlay", autoPlay) &&
         applyOption(L"SpaceToPlay", spaceToPlay);
}

bool removePreviewOptions() {
  const auto current = deleteTreeIfPresent(userRegistryRoot, kPreviewOptionsSubkey);
  const auto legacy = deleteTreeIfPresent(userRegistryRoot, kLegacyPreviewOptionsSubkey);
  return current && legacy;
}

// Explorer resolves saved per-folder views before these template defaults.
// Only override the Music detail view. Never reset Bags, BagMRU or other types.
constexpr wchar_t kMusicView[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FolderTypes\\"
    L"{94D6DDCC-4A68-4175-A374-BD584A510B78}\\TopViews\\{00000000-0000-0000-0000-000000000000}";
constexpr wchar_t kGeneralView[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FolderTypes\\"
    L"{5C4F28B5-F869-4E84-8E60-F11DB97C5CC7}\\TopViews\\{00000000-0000-0000-0000-000000000000}";
constexpr wchar_t kMusicBackup[] = L"Software\\AudioPreviewForExplorer\\MusicColumns";

std::wstring generalColumns() {
  for (const auto root : {userRegistryRoot, HKEY_LOCAL_MACHINE}) {
    auto columns = readStringValue(root, kGeneralView, L"ColumnList");
    if (columns && columns->starts_with(L"prop:") && columns->find(L"System.ItemNameDisplay") != std::wstring::npos)
      return *columns;
  }
  return L"prop:0System.ItemNameDisplay;0System.DateModified;0System.ItemTypeText;0System.Size";
}

bool musicColumnsEnabled() {
  const auto applied = readStringValue(userRegistryRoot, kMusicBackup, L"Applied");
  return applied && applied == readStringValue(userRegistryRoot, kMusicView, L"ColumnList");
}

bool applyMusicColumns(RegistryTransaction& tx, OptionAction action) {
  if (action == OptionAction::None) return true;
  const bool enable = action == OptionAction::SetOn;
  const auto root = userRegistryRoot;
  std::optional<RegistryValue> applied, current;
  if (!ReadRegistryValue(root, kMusicBackup, L"Applied", applied)) return false;
  if (!enable && !applied) return true;
  if (!ReadRegistryValue(root, kMusicView, L"ColumnList", current)) return false;
  const bool owned = applied && current == applied;
  if (!tx.WatchTree(kMusicBackup)) return false;
  // A third party replaced our columns. Their new view takes precedence.
  if (!enable && !owned) return deleteTreeIfPresent(root, kMusicBackup);

  if (!tx.WatchValue(kMusicView, L"ColumnList")) return false;
  // A new HKCU TopView needs its own view descriptors. Never replace an
  // existing descriptor, even when it differs from the Windows defaults.
  struct Descriptor { const wchar_t* name; RegistryValue data; };
  const auto textValue = [](const wchar_t* value) {
    const auto* start = reinterpret_cast<const BYTE*>(value);
    return RegistryValue{REG_SZ, {start, start + (wcslen(value) + 1) * sizeof(wchar_t)}};
  };
  const Descriptor descriptors[] = {
    {L"Name", textValue(L"NoName")},
    {L"LogicalViewMode", {REG_DWORD, {1, 0, 0, 0}}},
    {L"Order", {REG_DWORD, {0, 0, 0, 0}}},
    {L"SortByList", textValue(L"prop:System.ItemNameDisplay")}
  };
  // Only release keys we created, and only while they are still empty.
  const std::wstring view(kMusicView);
  const auto views = view.substr(0, view.rfind(L'\\'));
  const auto type = views.substr(0, views.rfind(L'\\'));
  const std::wstring* paths[] = {&view, &views, &type};
  DWORD added = 0;
  if (owned) {
    const auto saved = readDwordValue(root, kMusicBackup, L"Added");
    if (!saved) return false;
    added = *saved;
  } else {
    for (unsigned i = 0; i < std::size(paths); ++i) {
      RegistryKey key;
      if (!openKey(root, *paths[i], KEY_QUERY_VALUE, key)) added |= 1u << (8 + i);
    }
    if (!WriteRegistryValue(root, kMusicBackup, L"Previous", current)) return false;
  }
  for (unsigned i = 0; i < std::size(descriptors); ++i) {
    const auto& item = descriptors[i];
    std::optional<RegistryValue> value;
    if (!ReadRegistryValue(root, kMusicView, item.name, value)) return false;
    if (enable && !value) {
      if (!tx.WatchValue(kMusicView, item.name) || !WriteRegistryValue(root, kMusicView, item.name, item.data))
        return false;
      added |= 1u << i;
    } else if (!enable && (added & (1u << i)) && value == item.data) {
      if (!tx.WatchValue(kMusicView, item.name) || !deleteValueIfPresent(root, kMusicView, item.name)) return false;
    }
  }
  if (enable) {
    const auto columns = generalColumns();
    RegistryKey key;
    return createKey(root, kMusicBackup, key) && setDwordValue(key.key, L"Added", added) &&
           setStringValue(key.key, L"Applied", columns) &&
           WriteRegistryValue(root, kMusicView, L"ColumnList", textValue(columns.c_str()));
  }

  std::optional<RegistryValue> previous;
  if (!ReadRegistryValue(root, kMusicBackup, L"Previous", previous) ||
      !WriteRegistryValue(root, kMusicView, L"ColumnList", previous) ||
      !deleteTreeIfPresent(root, kMusicBackup)) return false;
  for (unsigned i = 0; i < std::size(paths); ++i)
    if (added & (1u << (8 + i))) RemoveEmptyRegistryKey(root, *paths[i]);
  return true;
}

void printPreviewOptions() {
  const auto enableAudio = readPreviewOption(L"EnableAudio").value_or(1);
  const auto autoPlay = readPreviewOption(L"AutoPlay").value_or(0);
  const auto spaceToPlay = readPreviewOption(L"SpaceToPlay").value_or(1);

  std::wcout << L"Options:\n"
             << L"  EnableAudio = " << (enableAudio ? L"On" : L"Off") << L"\n"
             << L"  AutoPlay = " << (autoPlay ? L"On" : L"Off") << L"\n"
             << L"  SpaceToPlay = " << (spaceToPlay ? L"On" : L"Off") << L"\n"
             << L"  MusicColumns = " << (musicColumnsEnabled() ? L"On (general columns)" : L"Off") << L"\n";
}

std::wstring newInstallToken() {
  GUID guid{};
  if (FAILED(CoCreateGuid(&guid))) throw std::runtime_error("Cannot generate installation token");
  wchar_t text[40]{};
  if (!StringFromGUID2(guid, text, static_cast<int>(std::size(text))))
    throw std::runtime_error("Cannot format installation token");
  return text;
}

bool advanceInstallGeneration(HKEY key) {
  if (!setStringValue(key, L"InstallGeneration", newInstallToken())) return false;
  for (const auto* value : {L"PendingCleanupToken", L"PendingCleanupExecutable"}) {
    const auto status = RegDeleteValueW(key, value);
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) return false;
  }
  return true;
}

std::wstring installerMutexName() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    throw std::runtime_error("Cannot identify installer user");
  DWORD bytes = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
  std::vector<BYTE> data(bytes);
  const bool found = GetTokenInformation(token, TokenUser, data.data(), bytes, &bytes) != FALSE;
  CloseHandle(token);
  if (!found) throw std::runtime_error("Cannot read installer user");
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid))
    throw std::runtime_error("Cannot format installer user");
  std::wstring name = L"Global\\AudioPreviewInstaller-" + std::wstring(sid);
  LocalFree(sid);
  return name;
}

class InstallerOperationGuard {
public:
  InstallerOperationGuard() {
#ifndef WPV_INSTALLER_TESTING
    mutex_ = CreateMutexW(nullptr, FALSE, installerMutexName().c_str());
    if (!mutex_) throw std::runtime_error("Cannot acquire installer lock");
    const auto status = WaitForSingleObject(mutex_, 30000);
    if (status != WAIT_OBJECT_0 && status != WAIT_ABANDONED) {
      CloseHandle(mutex_);
      mutex_ = nullptr;
      throw std::runtime_error("Another installation or cleanup is still running");
    }
#endif
  }
  ~InstallerOperationGuard() { if (mutex_) { ReleaseMutex(mutex_); CloseHandle(mutex_); } }
private:
  HANDLE mutex_ = nullptr;
};

bool writeInstallMetadata(const std::filesystem::path& installDir,
                          const std::filesystem::path& dllPath,
                          const std::filesystem::path& installerPath,
                          const std::vector<std::wstring>& extensions) {
  RegistryKey key;
  if (!createKey(userRegistryRoot, kInstallSubkey, key)) return false;

  std::wstring extensionsValue;
  for (std::size_t i = 0; i < extensions.size(); ++i) {
    if (i != 0) extensionsValue += L",";
    extensionsValue += extensions[i];
  }

  return setStringValue(key.key, L"InstallDir", installDir.wstring()) &&
         setStringValue(key.key, L"DllPath", dllPath.wstring()) &&
         setStringValue(key.key, L"InstallerPath", installerPath.wstring()) &&
         setStringValue(key.key, L"Extensions", extensionsValue) &&
         advanceInstallGeneration(key.key);
}

bool writeUninstallEntry(const std::filesystem::path& installDir, const std::filesystem::path& installerPath) {
  RegistryKey key;
  if (!createKey(userRegistryRoot, kUninstallSubkey, key)) return false;

  const auto uninstallCommand = quote(installerPath) + L" uninstall";
  return setStringValue(key.key, L"DisplayName", kProductName) &&
         setStringValue(key.key, L"DisplayVersion", L"0.2.0") &&
         setStringValue(key.key, L"Publisher", kPublisherName) &&
         setStringValue(key.key, L"InstallLocation", installDir.wstring()) &&
         setStringValue(key.key, L"UninstallString", uninstallCommand) &&
         setStringValue(key.key, L"QuietUninstallString", uninstallCommand);
}

std::vector<std::wstring> installedExtensionsOrDefault() {
  const auto value = readInstallValue(L"Extensions");
  if (!value.has_value() || value->empty()) return {L".wav", L".wave"};

  auto extensions = splitExtensions(value.value());
  if (extensions.empty()) extensions = {L".wav", L".wave"};
  return extensions;
}

std::filesystem::path installedDirOrDefault(const InstallerOptions& options) {
  if (!options.installDir.empty()) return options.installDir;
  const auto value = readInstallValue(L"InstallDir");
  if (value.has_value() && !value->empty()) return value.value();
  return defaultInstallDir();
}

void stopProcessByName(const std::wstring& name) {
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return;

  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (!iequals(entry.szExeFile, name)) continue;
      DWORD currentSession = 0, processSession = 0;
      if (!ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) ||
          !ProcessIdToSessionId(entry.th32ProcessID, &processSession) || currentSession != processSession) continue;

      HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID);
      if (process == nullptr) continue;
      std::wcout << L"Stopping " << entry.szExeFile << L" [" << entry.th32ProcessID << L"]\n";
      TerminateProcess(process, 0);
      WaitForSingleObject(process, 5000);
      CloseHandle(process);
    } while (Process32NextW(snapshot, &entry));
  }

  CloseHandle(snapshot);
}

void restartShellHostsBeforeInstall() {
  stopProcessByName(L"prevhost.exe");
  stopProcessByName(L"explorer.exe");
}

void startExplorer() {
  ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
}

bool copyFileIfNeeded(const std::filesystem::path& source, const std::filesystem::path& destination) {
  std::error_code ec;
  if (std::filesystem::equivalent(source, destination, ec)) return true;

  std::filesystem::create_directories(destination.parent_path(), ec);
  if (ec) {
    std::wcerr << L"Cannot create directory: " << destination.parent_path().wstring() << L"\n";
    return false;
  }

  std::filesystem::copy_file(source, destination, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    std::wcerr << L"Cannot copy " << source.wstring() << L" to " << destination.wstring()
               << L" (error " << ec.value() << L")\n";
    return false;
  }
  return true;
}

std::filesystem::path resolveSourceDll(const InstallerOptions& options) {
  if (!options.sourceDll.empty()) return options.sourceDll;
  const auto directory = modulePath().parent_path();
  const auto audioPreviewDll = directory / kShellExtensionDllName;
  if (std::filesystem::exists(audioPreviewDll)) return audioPreviewDll;
  return directory / kLegacyShellExtensionDllName;
}

std::filesystem::path resolveInstallerCliSource() {
  const auto self = modulePath();
  const auto directory = self.parent_path();
  const auto audioPreviewCli = directory / kInstallerExeName;
  if (std::filesystem::exists(audioPreviewCli)) return audioPreviewCli;

  const auto legacyCli = directory / kLegacyInstallerExeName;
  if (std::filesystem::exists(legacyCli)) return legacyCli;

  return self;
}

std::optional<std::filesystem::path> resolveInstallerGuiSource() {
  const auto directory = modulePath().parent_path();
  const auto audioPreviewGui = directory / kInstallerGuiExeName;
  if (std::filesystem::exists(audioPreviewGui)) return audioPreviewGui;

  const auto legacyGui = directory / kLegacyInstallerGuiExeName;
  if (std::filesystem::exists(legacyGui)) return legacyGui;

  return std::nullopt;
}

constexpr int kCleanupPending = 3010;

bool removeInstalledFile(const std::filesystem::path& path) {
  // DeleteFileW cannot remove an unrelated directory with the same name.
  if (DeleteFileW(path.c_str())) return true;
  const auto error = GetLastError();
  if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
  std::wcerr << L"Cannot remove " << path.wstring() << L" (Windows error " << error << L").\n";
  return false;
}

class ShellRestartGuard {
public:
  using Action = void (*)();
  ShellRestartGuard(bool enabled, Action stop = restartShellHostsBeforeInstall, Action start = startExplorer)
      : enabled_(enabled), start_(start) {
    if (!enabled_) return;
    try { stop(); } catch (...) {
      start_(); // The destructor will not run if construction fails.
      throw;
    }
  }
  ~ShellRestartGuard() { if (enabled_) start_(); }
private:
  bool enabled_;
  Action start_;
};

class FileInstallTransaction {
public:
  ~FileInstallTransaction() {
    std::error_code error;
    for (auto it = files_.rbegin(); it != files_.rend(); ++it) {
      if (!committed_ && it->replaced) {
        std::filesystem::remove(it->destination, error);
        if (!it->backup.empty()) std::filesystem::rename(it->backup, it->destination, error);
        if (error) std::wcerr << L"File rollback failed: " << it->destination.wstring() << L"\n";
      }
      std::filesystem::remove(it->staging, error);
      if (committed_ && !it->backup.empty()) {
        std::filesystem::remove(it->backup, error);
        if (error) std::wcerr << L"Previous version still in use: " << it->backup.wstring() << L"\n";
      }
    }
  }
  bool Copy(const std::filesystem::path& source, const std::filesystem::path& destination) {
    std::error_code error;
    if (std::filesystem::equivalent(source, destination, error)) return true;
    const auto suffix = L".wpv-" + newInstallToken();
    Entry entry{destination, destination.wstring() + suffix + L".new", {}, false};
    if (std::filesystem::exists(destination, error)) {
      if (!std::filesystem::is_regular_file(destination, error)) {
        std::wcerr << L"Cannot replace " << destination.wstring() << L". A regular file was expected.\n";
        return false;
      }
      entry.backup = destination.wstring() + suffix + L".old";
    } else if (error) {
      std::wcerr << L"Cannot access " << destination.wstring() << L" (error " << error.value() << L").\n";
      return false;
    }
    files_.push_back(std::move(entry));
    auto& file = files_.back();
    if (!copyFileIfNeeded(source, file.staging)) return false;
    if (!file.backup.empty()) {
      std::filesystem::rename(destination, file.backup, error);
      if (error) {
        std::wcerr << L"Cannot replace " << destination.wstring() << L" (error " << error.value()
                   << L"). Close applications using this file and try again.\n";
        return false;
      }
    }
    file.replaced = true;
    std::filesystem::rename(file.staging, destination, error);
    if (error) std::wcerr << L"Cannot install " << destination.wstring() << L" (error " << error.value() << L").\n";
    return !error;
  }
  void Commit() noexcept { committed_ = true; }
private:
  struct Entry { std::filesystem::path destination, staging, backup; bool replaced; };
  std::vector<Entry> files_;
  bool committed_ = false;
};

void notifyAssociationChange() {
#ifndef WPV_INSTALLER_TESTING
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
}

int install(const InstallerOptions& requestedOptions) {
  InstallerOperationGuard operationGuard;
  auto options = requestedOptions;
  if (!options.extensionsSpecified) options.extensions = installedExtensionsOrDefault();
  if (!validExtensions(options.extensions)) return 2;
  const auto sourceDll = resolveSourceDll(options);
  if (!std::filesystem::is_regular_file(sourceDll)) {
    std::wcerr << L"Shell extension DLL not found: " << sourceDll.wstring() << L"\n";
    return 2;
  }
  const auto installDir = std::filesystem::absolute(installedDirOrDefault(options)).lexically_normal();
  const auto installedDll = installDir / kShellExtensionDllName;
  const auto installedInstaller = installDir / kInstallerExeName;
  const auto installedInstallerGui = installDir / kInstallerGuiExeName;
  auto watchedExtensions = installedExtensionsOrDefault();
  watchedExtensions.insert(watchedExtensions.end(), options.extensions.begin(), options.extensions.end());

  ShellRestartGuard shellGuard(options.restartExplorer);
  FileInstallTransaction files;
  if (!files.Copy(sourceDll, installedDll) || !files.Copy(resolveInstallerCliSource(), installedInstaller)) return 1;
  const auto guiSource = resolveInstallerGuiSource();
  if (guiSource && !files.Copy(*guiSource, installedInstallerGui)) return 1;
  RegistryTransaction registryTransaction(userRegistryRoot);
  if (!watchRegistration(registryTransaction, watchedExtensions)) return 1;
  if (!unregisterShellProviders(installedExtensionsOrDefault()) ||
      !registerShellProviders(options, installedDll) || !applyPreviewOptions(options, true) ||
      (options.musicColumns != OptionAction::None && !applyMusicColumns(registryTransaction, options.musicColumns)) ||
      !writeInstallMetadata(installDir, installedDll, installedInstaller, options.extensions) ||
      !writeUninstallEntry(installDir, installedInstaller)) return 1;
  registryTransaction.Commit();
  files.Commit();
  notifyAssociationChange();
  std::wcout << L"Installed AudioPreview for Explorer to: " << installDir.wstring() << L"\n";
  printPreviewOptions();
  return 0;
}

int configure(const InstallerOptions& options) {
  InstallerOperationGuard operationGuard;
  RegistryTransaction transaction(userRegistryRoot);
  if (!transaction.WatchTree(kPreviewOptionsSubkey) || !transaction.WatchTree(kLegacyPreviewOptionsSubkey)) return 1;
  if (options.resetOptions) {
    if (!removePreviewOptions()) return 1;
  } else if (!applyPreviewOptions(options, false)) {
    return 1;
  }
  const auto columns = options.resetOptions ? OptionAction::Remove : options.musicColumns;
  if (columns != OptionAction::None && !applyMusicColumns(transaction, columns)) return 1;
  transaction.Commit();
  printPreviewOptions();
  if (columns != OptionAction::None)
    std::wcout << L"Music folders with saved views may keep their current columns.\n";
  std::wcout << L"Reload the preview pane for running handlers to pick up option changes.\n";
  return 0;
}

std::wstring powerShellLiteral(const std::wstring& value) {
  std::wstring escaped = L"'";
  for (const auto ch : value) {
    escaped += ch;
    if (ch == L'\'') escaped += ch;
  }
  return escaped + L"'";
}

std::wstring cleanupScript(const std::filesystem::path& executable, const std::filesystem::path& directory,
                           DWORD processId, const std::wstring& cleanupToken, const std::wstring& generation,
                           const std::wstring& mutexName) {
  // The lock closes the check/delete race with reinstall. The persisted token also
  // cancels an old helper when another operation completed before it acquired the lock.
  return L"$ErrorActionPreference='Stop'; Wait-Process -Id " + std::to_wstring(processId) +
    L" -ErrorAction SilentlyContinue; $target=" + powerShellLiteral(executable.wstring()) +
    L"; $metadata='Registry::HKEY_CURRENT_USER\\" + std::wstring(kInstallSubkey) +
    L"'; $expectedToken=" + powerShellLiteral(cleanupToken) + L"; $expectedGeneration=" + powerShellLiteral(generation) +
    L"; function Test-CleanupOwner { $state=Get-ItemProperty -LiteralPath $metadata -ErrorAction SilentlyContinue; "
    L"return ($null -ne $state -and $state.PendingCleanupToken -ceq $expectedToken -and "
    L"[string]$state.InstallGeneration -ceq $expectedGeneration -and $state.PendingCleanupExecutable -ieq $target) }; "
    L"$mutex=[System.Threading.Mutex]::new($false," + powerShellLiteral(mutexName) + L"); $held=$false; "
    L"try { try { $held=$mutex.WaitOne(30000) } catch [System.Threading.AbandonedMutexException] { $held=$true }; "
    L"if(!$held){throw 'Another installation is still running'}; if(!(Test-CleanupOwner)){exit 0}; "
    L"for($attempt=0;$attempt -lt 60;$attempt++){ if(!(Test-CleanupOwner)){exit 0}; "
    L"try { Remove-Item -LiteralPath $target -Force -ErrorAction Stop; break } "
    L"catch { if(!(Test-Path -LiteralPath $target)){break}; Start-Sleep -Milliseconds 500 } }; "
    L"if(Test-Path -LiteralPath $target){throw 'Installer executable is still locked'}; "
    L"foreach($key in @('Registry::HKEY_CURRENT_USER\\" + std::wstring(kLegacyInstallSubkey) +
    L"','Registry::HKEY_CURRENT_USER\\" + kUninstallSubkey +
    L"','Registry::HKEY_CURRENT_USER\\" + kLegacyUninstallSubkey +
    L"')){ if(!(Test-CleanupOwner)){exit 0}; if(Test-Path -LiteralPath $key){Remove-Item -LiteralPath $key -Recurse -Force} }; "
    L"if(!(Test-CleanupOwner)){exit 0}; Remove-Item -LiteralPath $metadata -Recurse -Force; "
    L"$directory=" + powerShellLiteral(directory.wstring()) +
    L"; if((Get-ChildItem -LiteralPath $directory -Force | Measure-Object).Count -eq 0){[System.IO.Directory]::Delete($directory,$false)} "
    L"} catch { [System.IO.File]::WriteAllText(" + powerShellLiteral((directory / L"uninstall-error.txt").wstring()) +
    L",$_.ToString()); exit 1 } finally { if($held){$mutex.ReleaseMutex()}; $mutex.Dispose() }";
}

std::wstring base64Utf16(const std::wstring& script) {
  constexpr wchar_t alphabet[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const auto* bytes = reinterpret_cast<const unsigned char*>(script.data());
  const auto size = script.size() * sizeof(wchar_t);
  std::wstring encoded;
  for (std::size_t i = 0; i < size; i += 3) {
    const unsigned value = (static_cast<unsigned>(bytes[i]) << 16) |
      (i + 1 < size ? static_cast<unsigned>(bytes[i + 1]) << 8 : 0) |
      (i + 2 < size ? bytes[i + 2] : 0);
    encoded += alphabet[(value >> 18) & 63];
    encoded += alphabet[(value >> 12) & 63];
    encoded += i + 1 < size ? alphabet[(value >> 6) & 63] : L'=';
    encoded += i + 2 < size ? alphabet[value & 63] : L'=';
  }
  return encoded;
}

bool deferSelfRemoval(const std::filesystem::path& executable, const std::filesystem::path& directory) {
  wchar_t systemDirectory[MAX_PATH + 1]{};
  if (!GetSystemDirectoryW(systemDirectory, MAX_PATH)) return false;
  const auto powershell = std::filesystem::path(systemDirectory) / L"WindowsPowerShell/v1.0/powershell.exe";
  std::error_code pathError;
  if (!std::filesystem::equivalent(executable, modulePath(), pathError)) return false;
  const auto cleanupToken = newInstallToken();
  const auto generation = readInstallValue(L"InstallGeneration").value_or(L"");
  RegistryKey metadata;
  if (!createKey(userRegistryRoot, kInstallSubkey, metadata) ||
      !setStringValue(metadata.key, L"PendingCleanupExecutable", executable.wstring()) ||
      !setStringValue(metadata.key, L"PendingCleanupToken", cleanupToken)) return false;
  auto command = quote(powershell) + L" -NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand " +
    base64Utf16(cleanupScript(executable, directory, GetCurrentProcessId(), cleanupToken, generation, installerMutexName()));
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, systemDirectory, &startup, &process)) return false;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
}

bool removeInstallMetadata() {
  bool ok = true;
  for (const auto* key : {kUninstallSubkey, kLegacyUninstallSubkey, kInstallSubkey, kLegacyInstallSubkey})
    ok = deleteTreeIfPresent(userRegistryRoot, key) && ok;
  return ok;
}

int uninstall(const InstallerOptions& options) {
  InstallerOperationGuard operationGuard;
  // The manifest and stored extensions describe what was actually installed, even
  // after a default application/ProgID change or edits in the installer window.
  auto extensions = installedExtensionsOrDefault();
  if (options.extensionsSpecified) extensions.insert(extensions.end(), options.extensions.begin(), options.extensions.end());
  const auto recordedDir = readInstallValue(L"InstallDir").value_or(L"");
  const auto installDir = std::filesystem::absolute(installedDirOrDefault(options)).lexically_normal();
  const bool removeFiles = !recordedDir.empty() || !options.installDir.empty();
  if (!recordedDir.empty() && !options.installDir.empty()) {
    const auto expected = std::filesystem::absolute(recordedDir).lexically_normal();
    std::error_code error;
    if (installDir != expected && !std::filesystem::equivalent(installDir, expected, error)) {
      std::wcerr << L"The selected folder does not match the recorded installation at " << expected.wstring() << L".\n";
      return 2;
    }
  }
  if (removeFiles && std::filesystem::exists(installDir) && !std::filesystem::is_directory(installDir)) {
    std::wcerr << L"Expected an installation folder at " << installDir.wstring() << L".\n";
    return 1;
  }
  ShellRestartGuard shellGuard(options.restartExplorer);
  RegistryTransaction registryTransaction(userRegistryRoot);
  if (!watchRegistration(registryTransaction, extensions) || !unregisterShellProviders(extensions)) return 1;
  if (!applyMusicColumns(registryTransaction, OptionAction::SetOff)) return 1;
  if (!options.keepSettings && !removePreviewOptions()) return 1;
  registryTransaction.Commit();
  notifyAssociationChange();

  // Development-only registrations have no installed files to remove.
  if (!removeFiles) return removeInstallMetadata() ? 0 : 1;
  // Keep the command registered in Windows Apps available if a DLL or GUI is
  // locked. A retry from the same uninstaller must still be possible.
  std::optional<std::filesystem::path> runningInstaller;
  const auto self = modulePath();
  for (const auto* name : {kShellExtensionDllName, kLegacyShellExtensionDllName,
                          kInstallerGuiExeName, kLegacyInstallerGuiExeName, kLegacyInstallerExeName, kInstallerExeName}) {
    const auto path = installDir / name;
    std::error_code error;
    if (std::filesystem::equivalent(path, self, error)) runningInstaller = path;
    else if (!removeInstalledFile(path)) {
      std::wcerr << L"Shell registration removed, but some files remain. Close applications using them and retry uninstall.\n";
      return 1;
    }
  }
  if (runningInstaller) {
    if (!deferSelfRemoval(*runningInstaller, installDir)) {
      std::wcerr << L"Cannot start final cleanup. Run uninstall from a separate installer copy.\n";
      return 1;
    }
    std::wcout << L"Shell providers removed. Final cleanup starts when this installer closes. "
                  L"If cleanup fails, details are saved to uninstall-error.txt in the install folder.\n";
    return kCleanupPending;
  }
  if (!removeInstallMetadata()) return 1;
  if (!RemoveDirectoryW(installDir.c_str())) {
    const auto error = GetLastError();
    if (error != ERROR_DIR_NOT_EMPTY && error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
      std::wcerr << L"Cannot remove the install folder (Windows error " << error << L").\n";
      return 1;
    }
  }
  std::wcout << L"Uninstalled AudioPreview shell providers.\n";
  return 0;
}

int registerDevelopment(const InstallerOptions& requested) {
  InstallerOperationGuard operationGuard;
  auto options = requested;
  if (!options.extensionsSpecified) options.extensions = installedExtensionsOrDefault();
  if (!validExtensions(options.extensions)) return 2;
  const auto dll = std::filesystem::absolute(resolveSourceDll(options));
  if (!std::filesystem::is_regular_file(dll)) return 2;
  auto extensions = installedExtensionsOrDefault();
  extensions.insert(extensions.end(), options.extensions.begin(), options.extensions.end());
  RegistryTransaction transaction(userRegistryRoot);
  if (!watchRegistration(transaction, extensions) || !unregisterShellProviders(installedExtensionsOrDefault()) ||
      !registerShellProviders(options, dll)) return 1;
  RegistryKey metadata;
  std::wstring joined;
  for (const auto& extension : options.extensions) { if (!joined.empty()) joined += L","; joined += extension; }
  if (!createKey(userRegistryRoot, kInstallSubkey, metadata) || !setStringValue(metadata.key, L"Extensions", joined) || !advanceInstallGeneration(metadata.key)) return 1;
  transaction.Commit();
  notifyAssociationChange();
  return 0;
}

int unregisterDevelopment(const InstallerOptions& options) {
  InstallerOperationGuard operationGuard;
  auto extensions = installedExtensionsOrDefault();
  if (options.extensionsSpecified) extensions.insert(extensions.end(), options.extensions.begin(), options.extensions.end());
  RegistryTransaction transaction(userRegistryRoot);
  if (!watchRegistration(transaction, extensions) || !unregisterShellProviders(extensions)) return 1;
  transaction.Commit();
  notifyAssociationChange();
  return 0;
}

std::optional<std::wstring> registeredDll(const wchar_t* clsid) {
  return readStringValue(userRegistryRoot, classesSubkey(std::wstring(L"CLSID\\") + clsid + L"\\InprocServer32"), nullptr);
}

int status() {
  const auto thumbnailDll = registeredDll(kThumbnailClsid);
  const auto previewDll = registeredDll(kPreviewClsid);
  std::wcout << L"AudioPreview installer status\n";
  std::wcout << L"  Thumbnail DLL: " << (thumbnailDll.has_value() ? thumbnailDll.value() : L"(not registered)") << L"\n";
  std::wcout << L"  Preview DLL: " << (previewDll.has_value() ? previewDll.value() : L"(not registered)") << L"\n";
  printPreviewOptions();
  return 0;
}

void printUsage() {
  std::wcout
      << L"AudioPreviewInstaller.exe gui\n"
      << L"AudioPreviewInstaller.exe install [options]\n"
      << L"AudioPreviewInstaller.exe configure [options]\n"
      << L"AudioPreviewInstaller.exe uninstall [options]\n"
      << L"AudioPreviewInstaller.exe refresh-thumbnails <local-folder> [--recursive]\n"
      << L"AudioPreviewInstaller.exe status\n\n"
      << L"Install options:\n"
      << L"  --dll <path>              Shell extension DLL to install. Defaults to DLL next to installer.\n"
      << L"  --install-dir <path>      Defaults to %LOCALAPPDATA%\\AudioPreviewForExplorer.\n"
      << L"  --extensions .wav,.wave   File extensions to register.\n"
      << L"  --preview on|off          Register preview handler. Default: on.\n"
      << L"  --thumbnail on|off        Register thumbnail provider. Default: on.\n"
      << L"  --restart-explorer        Stop prevhost/explorer before install and restart Explorer after.\n\n"
      << L"Options for install and configure:\n"
      << L"  --audio on|off|default\n"
      << L"  --autoplay on|off|default\n"
      << L"  --space-to-play on|off|default\n"
      << L"  --music-columns on|off|default  Use general columns by default in Music folders.\n"
      << L"                                 Off or default restores the previous setting.\n"
      << L"  --reset-options           configure only: remove all option overrides.\n\n"
      << L"Uninstall options:\n"
      << L"  --keep-settings           Keep audio options. Music folder defaults are restored.\n";
}

enum InstallerControlId {
  IDC_DLL_PATH = 1001,
  IDC_BROWSE_DLL = 1002,
  IDC_INSTALL_DIR = 1003,
  IDC_BROWSE_INSTALL_DIR = 1004,
  IDC_EXTENSIONS = 1005,
  IDC_PREVIEW = 1006,
  IDC_THUMBNAIL = 1007,
  IDC_RESTART_EXPLORER = 1008,
  IDC_AUDIO = 1009,
  IDC_AUTOPLAY = 1010,
  IDC_SPACE_TO_PLAY = 1011,
  IDC_INSTALL = 1012,
  IDC_CONFIGURE = 1013,
  IDC_STATUS = 1014,
  IDC_UNINSTALL = 1015,
  IDC_MUSIC_COLUMNS = 1016,
  IDC_REFRESH_THUMBNAILS,
  IDC_STATUS_TEXT,
  IDC_INTEGRATION_TITLE,
  IDC_DLL_LABEL,
  IDC_FOLDER_LABEL,
  IDC_EXTENSIONS_LABEL,
  IDC_EXTENSIONS_HINT,
  IDC_PLAYBACK_TITLE,
  IDC_STATUS_TITLE,
};

constexpr UINT_PTR kActionTimer = 1;

struct GuiResult {
  int exitCode;
  std::wstring message;
};

struct GuiState {
  HWND window = nullptr;
  UINT dpi = 96;
  HWND dllPath = nullptr;
  HWND installDir = nullptr;
  HWND extensions = nullptr;
  HWND preview = nullptr;
  HWND thumbnail = nullptr;
  HWND restartExplorer = nullptr;
  HWND musicColumns = nullptr;
  bool initialMusicColumns = false;
  HWND audio = nullptr;
  HWND autoPlay = nullptr;
  HWND spaceToPlay = nullptr;
  HWND statusText = nullptr;
  HFONT font = nullptr;
  HFONT headingFont = nullptr;
  HWND previousFocus = nullptr;
  std::future<GuiResult> pending;
  std::optional<std::stop_source> thumbnailRefresh;
  ~GuiState() {
    if (thumbnailRefresh) thumbnailRefresh->request_stop();
    if (font) DeleteObject(font);
    if (headingFont) DeleteObject(headingFont);
  }
};

std::wstring windowText(HWND window) {
  const auto length = GetWindowTextLengthW(window);
  if (length <= 0) return {};

  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  const int copied = GetWindowTextW(window, text.data(), static_cast<int>(text.size()));
  text.resize(static_cast<std::size_t>(copied));
  return text;
}

void setWindowText(HWND window, const std::wstring& text) {
  SetWindowTextW(window, text.c_str());
}

bool isChecked(HWND checkbox) {
  return SendMessageW(checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void setChecked(HWND checkbox, bool checked) {
  SendMessageW(checkbox, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

void refreshControls(const GuiState& state) {
  const bool ready = !state.pending.valid();
  for (int id = IDC_DLL_PATH; id <= IDC_MUSIC_COLUMNS; ++id) {
    bool enabled = ready;
    if (id == IDC_AUTOPLAY || id == IDC_SPACE_TO_PLAY) enabled = ready && isChecked(state.audio);
    if (id == IDC_INSTALL) enabled = ready && (isChecked(state.preview) || isChecked(state.thumbnail));
    EnableWindow(GetDlgItem(state.window, id), enabled);
  }
  const HWND refresh = GetDlgItem(state.window, IDC_REFRESH_THUMBNAILS);
  SetWindowTextW(refresh, state.thumbnailRefresh ? L"Cancel refresh" : L"Refresh &thumbnails...");
  EnableWindow(refresh, state.thumbnailRefresh ? !state.thumbnailRefresh->stop_requested()
      : ready && registeredDll(kThumbnailClsid).has_value());
}

HWND createControl(const GuiState& state, int id, const wchar_t* className, const wchar_t* text,
                   DWORD style = 0, DWORD exStyle = 0) {
  const DWORD tabStop = id <= IDC_STATUS_TEXT ? WS_TABSTOP : 0;
  HWND control = CreateWindowExW(exStyle, className, text, WS_CHILD | WS_VISIBLE | style | tabStop,
      0, 0, 0, 0, state.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
  if (!control) throw std::runtime_error("Cannot create installer control");
  return control;
}

void updateGuiFonts(GuiState& state, UINT dpi) {
  state.dpi = dpi ? dpi : 96;
  NONCLIENTMETRICSW metrics{sizeof(NONCLIENTMETRICSW)};
  auto& font = metrics.lfMessageFont;
  if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, state.dpi))
    wcscpy_s(font.lfFaceName, L"Segoe UI");
  font.lfHeight = std::min<LONG>(font.lfHeight, -MulDiv(14, state.dpi, 96));
  const auto body = CreateFontIndirectW(&font);
  font.lfHeight -= MulDiv(3, state.dpi, 96);
  font.lfWeight = FW_SEMIBOLD;
  const auto heading = CreateFontIndirectW(&font);
  for (int id = IDC_DLL_PATH; id <= IDC_STATUS_TITLE; ++id) {
    const bool title = id == IDC_INTEGRATION_TITLE || id == IDC_PLAYBACK_TITLE || id == IDC_STATUS_TITLE;
    const HFONT face = title && heading ? heading : body;
    SendDlgItemMessageW(state.window, id, WM_SETFONT, reinterpret_cast<WPARAM>(
        face ? face : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT))), FALSE);
  }
  if (state.font) DeleteObject(state.font);
  if (state.headingFont) DeleteObject(state.headingFont);
  state.font = body;
  state.headingFont = heading;
}

// All dimensions are in 96-DPI units. Resize the status area and path fields
// with the window, keeping the action row visible even on short displays.
SIZE installerWindowSize(UINT dpi, DWORD style, bool minimum) {
  RECT bounds{0, 0, MulDiv(minimum ? 554 : 684, dpi, 96), MulDiv(minimum ? 424 : 518, dpi, 96)};
  AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, dpi);
  return {bounds.right - bounds.left, bounds.bottom - bounds.top};
}

void fitInstallerWindow(HWND window, RECT bounds) {
  MONITORINFO monitor{sizeof(MONITORINFO)};
  LONG width = bounds.right - bounds.left;
  LONG height = bounds.bottom - bounds.top;
  if (!IsZoomed(window) && GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &monitor)) {
    const auto& work = monitor.rcWork;
    width = std::min(width, work.right - work.left);
    height = std::min(height, work.bottom - work.top);
    bounds.left = std::clamp(bounds.left, work.left, work.right - width);
    bounds.top = std::clamp(bounds.top, work.top, work.bottom - height);
  }
  SetWindowPos(window, nullptr, bounds.left, bounds.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void layoutGui(const GuiState& state) {
  RECT area{};
  if (!state.statusText || !GetClientRect(state.window, &area) || !area.right || !area.bottom) return;
  const int width = MulDiv(area.right, 96, state.dpi);
  const int height = MulDiv(area.bottom, 96, state.dpi);
  const bool compact = height < 486;
  const int margin = compact || width < 610 ? 16 : 22;
  const int right = width - margin;
  const int field = margin + 138;
  const int column = (right - margin + 12) / 3;
  const int row = compact ? 32 : 36;
  const int first = compact ? 42 : 51;
  const int statusTop = compact ? 290 : 340;
  const int actionTop = height - (compact ? 46 : 56);
  const int actionHeight = compact ? 30 : 34;
  const auto px = [&](int value) { return MulDiv(value, state.dpi, 96); };
  auto positions = BeginDeferWindowPos(IDC_STATUS_TITLE - IDC_DLL_PATH + 1);
  const auto place = [&](int id, int x, int y, int w, int h) {
    const auto control = GetDlgItem(state.window, id);
    constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
    if (positions) positions = DeferWindowPos(positions, control, nullptr, px(x), px(y), px(w), px(h), flags);
    if (!positions) SetWindowPos(control, nullptr, px(x), px(y), px(w), px(h), flags);
  };

  place(IDC_INTEGRATION_TITLE, margin, compact ? 10 : 16, right - margin, 25);
  for (int i = 0; i < 3; ++i) {
    const int y = first + i * row;
    place(IDC_DLL_LABEL + i, margin, y + 3, field - margin - 6, 21);
    if (i < 2) {
      place(i ? IDC_INSTALL_DIR : IDC_DLL_PATH, field, y, right - field - 106, 26);
      place(i ? IDC_BROWSE_INSTALL_DIR : IDC_BROWSE_DLL, right - 96, y - 1, 96, 28);
    } else {
      const int extWidth = std::min(190, right - field - 208);
      place(IDC_EXTENSIONS, field, y, extWidth, 26);
      place(IDC_EXTENSIONS_HINT, field + extWidth + 12, y + 3, right - field - extWidth - 12, 21);
    }
  }
  place(IDC_MUSIC_COLUMNS, margin, compact ? 166 : 193, right - margin, 24);
  place(IDC_PLAYBACK_TITLE, margin, compact ? 197 : 236, right - margin, 25);
  for (int i = 0; i < 3; ++i) {
    const int x = margin + i * column;
    place(IDC_PREVIEW + i, x, compact ? 140 : 163, column - 12, 24);
    place(IDC_AUDIO + i, x, compact ? 226 : 267, column - 12, 24);
  }
  place(IDC_STATUS_TITLE, margin, statusTop - 34, right - margin - 312, 25);
  place(IDC_REFRESH_THUMBNAILS, right - 300, statusTop - 37, 166, 28);
  place(IDC_STATUS, right - 124, statusTop - 37, 124, 28);
  place(IDC_STATUS_TEXT, margin, statusTop, right - margin, std::max(1, actionTop - statusTop - 16));
  place(IDC_UNINSTALL, margin, actionTop, 118, actionHeight);
  place(IDC_CONFIGURE, right - 274, actionTop, 136, actionHeight);
  place(IDC_INSTALL, right - 126, actionTop, 126, actionHeight);
  if (positions) EndDeferWindowPos(positions);

  RECT text{};
  GetClientRect(state.statusText, &text);
  InflateRect(&text, -px(10), -px(7));
  SendMessageW(state.statusText, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&text));
}

std::wstring boolState(DWORD value) {
  return value != 0 ? L"On" : L"Off";
}

std::wstring installerStatusText() {
  const auto thumbnailDll = registeredDll(kThumbnailClsid);
  const auto previewDll = registeredDll(kPreviewClsid);
  const auto installDir = readInstallValue(L"InstallDir");
  const auto enableAudio = readPreviewOption(L"EnableAudio").value_or(1);
  const auto autoPlay = readPreviewOption(L"AutoPlay").value_or(0);
  const auto spaceToPlay = readPreviewOption(L"SpaceToPlay").value_or(1);

  std::wostringstream out;
  if (installDir) out << L"Install folder: " << *installDir << L"\r\n";
  if (!thumbnailDll && !previewDll) {
    out << L"AudioPreview is not registered in Explorer.\r\n";
  } else if (thumbnailDll == previewDll) {
    out << L"Preview pane and thumbnails: " << *previewDll << L"\r\n";
  } else {
    out << L"Preview pane: " << previewDll.value_or(L"(not registered)") << L"\r\n"
        << L"Thumbnails: " << thumbnailDll.value_or(L"(not registered)") << L"\r\n";
  }
  out << L"Audio: " << boolState(enableAudio) << L"     Auto-play: " << boolState(enableAudio && autoPlay)
      << L"     Space to play: " << boolState(enableAudio && spaceToPlay)
      << L"     Music columns: " << (musicColumnsEnabled() ? L"General" : L"Default");
  return out.str();
}

void updateGuiStatus(GuiState& state, const std::wstring& prefix = {}) {
  std::wstring text;
  if (!prefix.empty()) {
    text += prefix;
    text += L"\r\n\r\n";
  }
  text += installerStatusText();
  setWindowText(state.statusText, text);
}

OptionAction optionFromCheckbox(HWND checkbox) {
  return isChecked(checkbox) ? OptionAction::SetOn : OptionAction::SetOff;
}

void loadMusicColumns(GuiState& state) {
  state.initialMusicColumns = musicColumnsEnabled();
  setChecked(state.musicColumns, state.initialMusicColumns);
}

InstallerOptions optionsFromGui(const GuiState& state) {
  InstallerOptions options;
  options.sourceDll = windowText(state.dllPath);
  options.installDir = windowText(state.installDir);
  options.extensionsSpecified = true;
  options.extensions = splitExtensions(windowText(state.extensions));
  options.preview = isChecked(state.preview);
  options.thumbnail = isChecked(state.thumbnail);
  options.restartExplorer = isChecked(state.restartExplorer);
  // Only an explicit change in this form should update Explorer's folder defaults.
  if (isChecked(state.musicColumns) != state.initialMusicColumns)
    options.musicColumns = optionFromCheckbox(state.musicColumns);
  options.enableAudio = optionFromCheckbox(state.audio);
  options.autoPlay = optionFromCheckbox(state.autoPlay);
  options.spaceToPlay = optionFromCheckbox(state.spaceToPlay);
  return options;
}

std::filesystem::path choosePath(HWND owner, HWND edit, bool folder) {
  using Microsoft::WRL::ComPtr;
  ComPtr<IFileOpenDialog> dialog;
  HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
  FILEOPENDIALOGOPTIONS flags{};
  if (SUCCEEDED(result)) result = dialog->GetOptions(&flags);
  if (SUCCEEDED(result)) result = dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
      FOS_NOCHANGEDIR | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
  if (SUCCEEDED(result)) {
    dialog->SetTitle(!edit ? L"Refresh cached WAV thumbnails in this folder"
                           : folder ? L"Choose the installation folder" : L"Choose the shell extension DLL");
    if (!folder) {
      constexpr COMDLG_FILTERSPEC types[]{{L"Shell extension DLL", L"*.dll"}, {L"All files", L"*.*"}};
      result = dialog->SetFileTypes(static_cast<UINT>(std::size(types)), types);
    }
    const std::filesystem::path path = edit ? windowText(edit) : std::wstring{};
    const auto initialFolder = folder ? path : path.parent_path();
    ComPtr<IShellItem> initial;
    if (!initialFolder.empty() && SUCCEEDED(SHCreateItemFromParsingName(
        initialFolder.c_str(), nullptr, IID_PPV_ARGS(&initial)))) dialog->SetFolder(initial.Get());
  }
  if (SUCCEEDED(result)) result = dialog->Show(owner);
  if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
  ComPtr<IShellItem> selection;
  if (SUCCEEDED(result)) result = dialog->GetResult(&selection);
  PWSTR path = nullptr;
  if (SUCCEEDED(result)) result = selection->GetDisplayName(SIGDN_FILESYSPATH, &path);
  std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected(path, CoTaskMemFree);
  if (SUCCEEDED(result) && path) {
    if (edit) {
      SetWindowTextW(edit, path);
      SetFocus(edit);
    }
    return std::filesystem::path(path);
  }
  MessageBoxW(owner, L"Could not open the selection.", kProductName, MB_OK | MB_ICONWARNING);
  return {};
}

struct ComApartment {
  HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ~ComApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

GuiResult runThumbnailRefresh(const InstallerOptions& options, std::stop_token stop = {}) {
  ComApartment apartment;
  if (FAILED(apartment.result)) return {1, L"Could not initialize Windows Shell services."};
  if (!registeredDll(kThumbnailClsid)) return {1, L"Install the thumbnail provider before refreshing."};
  try {
    const auto stats = refreshThumbnails(options.thumbnailFolder, options.recursive, stop);
    std::wostringstream message;
    message << (stats.cancelled ? L"Refresh cancelled. " : L"")
            << L"WAV thumbnails refreshed: " << stats.refreshed << L"     Skipped: " << stats.skipped
            << L"     Failed: " << stats.failed;
    return {stats.failed ? 1 : 0, message.str()};
  } catch (const std::exception&) {
    return {1, L"Cannot refresh this folder. Choose an accessible local folder below the drive root."};
  }
}

// One operation runs at a time. The worker owns its input, never accesses HWNDs
// and returns the same diagnostic text as the command-line installer.
GuiResult performGuiAction(int controlId, InstallerOptions options) {
  ComApartment apartment;
  if (FAILED(apartment.result)) return {1, L"Could not initialize Windows Shell services."};
  std::wostringstream errors;
  struct RestoreDiagnostics {
    std::wstreambuf* previous;
    ~RestoreDiagnostics() { std::wcerr.rdbuf(previous); }
  } restore{std::wcerr.rdbuf(errors.rdbuf())};

  int result = 1;
  try {
    switch (controlId) {
    case IDC_INSTALL:
      result = install(options);
      if (result == 0) return {0, options.preview
          ? L"Installed. Press Alt+P in File Explorer to show the preview pane."
          : L"Installation completed."};
      break;
    case IDC_CONFIGURE:
      result = configure(options);
      if (result == 0) return {0, options.musicColumns == OptionAction::None
          ? L"Options applied. Reload the preview pane to use them."
          : L"Options applied. Music folders with saved views may keep their current columns."};
      break;
    case IDC_UNINSTALL:
      options.installDir.clear();
      options.extensionsSpecified = false;
      result = uninstall(options);
      if (result == 0) return {0, L"Uninstall completed."};
      if (result == kCleanupPending) return {result, L"Shell integration removed. Close this installer to finish deleting its files. "
          L"Any cleanup error will be recorded in uninstall-error.txt in the install folder."};
      break;
    }
  } catch (const std::exception& error) {
    errors << error.what();
  }
  auto message = errors.str();
  if (message.empty()) message = L"Could not update the installation. Check access to the install folder and your user registry.";
  return {result, std::move(message)};
}

void runGuiAction(HWND owner, GuiState& state, int controlId) {
  if (controlId == IDC_STATUS) {
    if (isChecked(state.musicColumns) == state.initialMusicColumns) loadMusicColumns(state);
    refreshControls(state);
    updateGuiStatus(state);
    return;
  }
  if (controlId == IDC_UNINSTALL && MessageBoxW(owner,
      L"Uninstall AudioPreview shell providers for the current user?", kProductName,
      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return;

  InstallerOptions options;
  if (controlId == IDC_REFRESH_THUMBNAILS) {
    options.thumbnailFolder = choosePath(owner, nullptr, true);
    if (options.thumbnailFolder.empty()) return;
    const int choice = MessageBoxW(owner, L"Include subfolders?\n\nOnly cached WAV thumbnails will be refreshed. "
        L"Audio files will not be modified.", kProductName, MB_ICONQUESTION | MB_YESNOCANCEL | MB_DEFBUTTON2);
    if (choice != IDYES && choice != IDNO) return;
    options.recursive = choice == IDYES;
  } else options = optionsFromGui(state);
  if (!SetTimer(owner, kActionTimer, 100, nullptr)) throw std::runtime_error("Cannot monitor installation");
  state.previousFocus = GetFocus();
  if (controlId == IDC_REFRESH_THUMBNAILS) {
    state.thumbnailRefresh.emplace();
    state.pending = std::async(std::launch::async, runThumbnailRefresh, std::move(options), state.thumbnailRefresh->get_token());
  } else state.pending = std::async(std::launch::async, performGuiAction, controlId, std::move(options));
  setWindowText(state.statusText, state.thumbnailRefresh ? L"Refreshing cached WAV thumbnails..." :
      controlId == IDC_INSTALL ? L"Installing AudioPreview..." :
      controlId == IDC_UNINSTALL ? L"Removing AudioPreview..." : L"Applying options...");
  SetFocus(state.statusText);
  refreshControls(state);
}

void pollGuiAction(HWND owner, GuiState& state) {
  if (!state.pending.valid() || state.pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
  KillTimer(owner, kActionTimer);
  const auto result = state.pending.get();
  if (result.exitCode == kCleanupPending) {
    MessageBoxW(owner, result.message.c_str(), kProductName, MB_OK | MB_ICONINFORMATION);
    DestroyWindow(owner);
    return;
  }
  if (!state.thumbnailRefresh && result.exitCode == 0) loadMusicColumns(state);
  state.thumbnailRefresh.reset();
  refreshControls(state);
  updateGuiStatus(state, result.message);
  if (result.exitCode != 0) MessageBoxW(owner, result.message.c_str(), kProductName, MB_OK | MB_ICONERROR);
  if (GetFocus() == state.statusText && IsChild(owner, state.previousFocus) && IsWindowEnabled(state.previousFocus))
    SetFocus(state.previousFocus);
  state.previousFocus = nullptr;
}

LRESULT CALLBACK installerWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) try {
  if (message == WM_NCCREATE) {
    auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
    auto* state = static_cast<GuiState*>(create->lpCreateParams);
    state->window = window;
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }

  auto* state = reinterpret_cast<GuiState*>(GetWindowLongPtrW(window, GWLP_USERDATA));

  switch (message) {
  case WM_GETMINMAXINFO: {
    const auto minimum = installerWindowSize(state ? state->dpi : 96, GetWindowLongW(window, GWL_STYLE), true);
    reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = {minimum.cx, minimum.cy};
    return 0;
  }
  case WM_SIZE:
    if (state && wparam != SIZE_MINIMIZED) layoutGui(*state);
    return 0;
  case WM_DPICHANGED:
    if (state && state->statusText) {
      updateGuiFonts(*state, HIWORD(wparam));
      fitInstallerWindow(window, *reinterpret_cast<const RECT*>(lparam));
      layoutGui(*state);
      RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    return 0;
  case WM_SETTINGCHANGE:
  case WM_THEMECHANGED:
  case WM_SYSCOLORCHANGE:
    if (state && state->statusText) {
      updateGuiFonts(*state, state->dpi);
      layoutGui(*state);
      RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    break;
  case WM_CTLCOLORBTN:
  case WM_CTLCOLORSTATIC: {
    const bool status = state && reinterpret_cast<HWND>(lparam) == state->statusText;
    const auto dc = reinterpret_cast<HDC>(wparam);
    const int background = status ? COLOR_WINDOW : COLOR_BTNFACE;
    SetTextColor(dc, GetSysColor(status ? COLOR_WINDOWTEXT : COLOR_BTNTEXT));
    SetBkColor(dc, GetSysColor(background));
    return reinterpret_cast<LRESULT>(GetSysColorBrush(background));
  }
  case WM_CREATE: {
    if (state == nullptr) return -1;
    createControl(*state, IDC_INTEGRATION_TITLE, L"STATIC", L"Explorer integration");
    createControl(*state, IDC_DLL_LABEL, L"STATIC", L"Shell extension &DLL");
    state->dllPath = createControl(*state, IDC_DLL_PATH, L"EDIT", (modulePath().parent_path() / kShellExtensionDllName).c_str(),
                                   ES_AUTOHSCROLL, WS_EX_CLIENTEDGE);
    createControl(*state, IDC_BROWSE_DLL, L"BUTTON", L"Browse...", BS_PUSHBUTTON);

    createControl(*state, IDC_FOLDER_LABEL, L"STATIC", L"Install &folder");
    state->installDir = createControl(*state, IDC_INSTALL_DIR, L"EDIT", installedDirOrDefault(InstallerOptions{}).c_str(),
                                      ES_AUTOHSCROLL, WS_EX_CLIENTEDGE);
    createControl(*state, IDC_BROWSE_INSTALL_DIR, L"BUTTON", L"Browse...", BS_PUSHBUTTON);

    createControl(*state, IDC_EXTENSIONS_LABEL, L"STATIC", L"E&xtensions");
    state->extensions = createControl(*state, IDC_EXTENSIONS, L"EDIT", readInstallValue(L"Extensions").value_or(L".wav,.wave").c_str(),
                                      ES_AUTOHSCROLL, WS_EX_CLIENTEDGE);
    createControl(*state, IDC_EXTENSIONS_HINT, L"STATIC", L"Separate with commas");
    state->preview = createControl(*state, IDC_PREVIEW, L"BUTTON", L"&Preview pane", BS_AUTOCHECKBOX);
    state->thumbnail = createControl(*state, IDC_THUMBNAIL, L"BUTTON", L"&Thumbnails", BS_AUTOCHECKBOX);
    state->restartExplorer = createControl(*state, IDC_RESTART_EXPLORER, L"BUTTON", L"&Restart Explorer", BS_AUTOCHECKBOX);
    state->musicColumns = createControl(*state, IDC_MUSIC_COLUMNS, L"BUTTON",
                                        L"Use general columns for &music folders", BS_AUTOCHECKBOX);
    loadMusicColumns(*state);

    createControl(*state, IDC_PLAYBACK_TITLE, L"STATIC", L"Playback options");
    state->audio = createControl(*state, IDC_AUDIO, L"BUTTON", L"&Audio playback", BS_AUTOCHECKBOX);
    state->autoPlay = createControl(*state, IDC_AUTOPLAY, L"BUTTON", L"Auto-pla&y", BS_AUTOCHECKBOX);
    state->spaceToPlay = createControl(*state, IDC_SPACE_TO_PLAY, L"BUTTON", L"&Space to play or stop", BS_AUTOCHECKBOX);

    const bool preview = registeredDll(kPreviewClsid).has_value();
    const bool thumbnail = registeredDll(kThumbnailClsid).has_value();
    setChecked(state->preview, preview || !thumbnail);
    setChecked(state->thumbnail, thumbnail || !preview);
    setChecked(state->audio, readPreviewOption(L"EnableAudio").value_or(1) != 0);
    setChecked(state->autoPlay, readPreviewOption(L"AutoPlay").value_or(0) != 0);
    setChecked(state->spaceToPlay, readPreviewOption(L"SpaceToPlay").value_or(1) != 0);

    createControl(*state, IDC_STATUS_TITLE, L"STATIC", L"Current status");
    createControl(*state, IDC_REFRESH_THUMBNAILS, L"BUTTON", L"Refresh &thumbnails...", BS_PUSHBUTTON);
    createControl(*state, IDC_STATUS, L"BUTTON", L"Refres&h status", BS_PUSHBUTTON);
    state->statusText = createControl(*state, IDC_STATUS_TEXT, L"EDIT", L"",
                                      ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL);
    createControl(*state, IDC_UNINSTALL, L"BUTTON", L"&Uninstall...", BS_PUSHBUTTON);
    createControl(*state, IDC_CONFIGURE, L"BUTTON", L"Apply &options", BS_PUSHBUTTON);
    createControl(*state, IDC_INSTALL, L"BUTTON", L"&Install", BS_DEFPUSHBUTTON);
    updateGuiFonts(*state, GetDpiForWindow(window));
    layoutGui(*state);
    refreshControls(*state);
    updateGuiStatus(*state);
    return 0;
  }
  case WM_COMMAND:
    if (state == nullptr) break;
    if (state->thumbnailRefresh && (LOWORD(wparam) == IDC_REFRESH_THUMBNAILS || LOWORD(wparam) == IDCANCEL)) {
      state->thumbnailRefresh->request_stop();
      refreshControls(*state);
      setWindowText(state->statusText, L"Finishing the current thumbnail...");
      return 0;
    }
    if (state->pending.valid() || HIWORD(wparam) != BN_CLICKED) return 0;
    switch (LOWORD(wparam)) {
    case IDCANCEL:
      DestroyWindow(window);
      return 0;
    case IDC_AUDIO:
    case IDC_PREVIEW:
    case IDC_THUMBNAIL:
      refreshControls(*state);
      return 0;
    case IDC_BROWSE_DLL:
      choosePath(window, state->dllPath, false);
      return 0;
    case IDC_BROWSE_INSTALL_DIR:
      choosePath(window, state->installDir, true);
      return 0;
    case IDC_INSTALL:
    case IDC_CONFIGURE:
    case IDC_REFRESH_THUMBNAILS:
    case IDC_STATUS:
    case IDC_UNINSTALL:
      runGuiAction(window, *state, LOWORD(wparam));
      return 0;
    default:
      break;
    }
    break;
  case WM_TIMER:
    if (state && wparam == kActionTimer) pollGuiAction(window, *state);
    return 0;
  case WM_CLOSE:
    if (state && state->pending.valid()) {
      SetWindowTextW(state->statusText, L"Please wait for the current operation to finish before closing.");
      return 0;
    }
    DestroyWindow(window);
    return 0;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    break;
  }

  return DefWindowProcW(window, message, wparam, lparam);
} catch (...) {
  // Never unwind through user32. Failed async startup must leave the form usable.
  if (message == WM_NCCREATE) return FALSE;
  if (message == WM_CREATE) return -1;
  auto* state = reinterpret_cast<GuiState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (state && !state->pending.valid()) {
    KillTimer(window, kActionTimer);
    state->thumbnailRefresh.reset();
    refreshControls(*state);
  }
  MessageBoxW(window, L"An unexpected installer error occurred. Refresh the status and try again.",
              kProductName, MB_OK | MB_ICONERROR);
  return 0;
}

int runGui(HINSTANCE instance) {
  constexpr wchar_t kInstallerWindowClass[] = L"AudioPreviewInstallerWindow";
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  ComApartment apartment;
  if (FAILED(apartment.result)) {
    MessageBoxW(nullptr, L"Could not initialize Windows Shell services.", kProductName, MB_OK | MB_ICONERROR);
    return 1;
  }

  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = installerWindowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
  windowClass.lpszClassName = kInstallerWindowClass;

  const auto atom = RegisterClassExW(&windowClass);
  if (atom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    MessageBoxW(nullptr, L"Could not register installer window class.", kProductName, MB_OK | MB_ICONERROR);
    return 1;
  }

  GuiState state;
  constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
  const auto bounds = installerWindowSize(GetDpiForSystem(), style, false);
  HWND window = CreateWindowExW(0,
                                kInstallerWindowClass,
                                kProductName,
                                style,
                                CW_USEDEFAULT,
                                CW_USEDEFAULT,
                                bounds.cx,
                                bounds.cy,
                                nullptr,
                                nullptr,
                                instance,
                                &state);
  if (window == nullptr) {
    MessageBoxW(nullptr, L"Could not create installer window.", kProductName, MB_OK | MB_ICONERROR);
    return 1;
  }

  RECT initial{};
  if (GetWindowRect(window, &initial)) {
    const auto size = installerWindowSize(state.dpi, style, false);
    fitInstallerWindow(window, {initial.left, initial.top, initial.left + size.cx, initial.top + size.cy});
  }
  ShowWindow(window, SW_SHOW);
  UpdateWindow(window);
  SetFocus(state.dllPath);

  MSG msg{};
  BOOL result;
  while ((result = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
    if (msg.message == WM_KEYDOWN && msg.wParam == 'A' && GetKeyState(VK_CONTROL) < 0 &&
        (msg.hwnd == state.dllPath || msg.hwnd == state.installDir ||
         msg.hwnd == state.extensions || msg.hwnd == state.statusText)) {
      SendMessageW(msg.hwnd, EM_SETSEL, 0, -1);
      continue;
    }
    if (IsDialogMessageW(window, &msg)) continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return result == -1 ? 1 : static_cast<int>(msg.wParam);
}

bool requireValue(const std::vector<std::wstring>& args, std::size_t& index, const std::wstring& option) {
  if (index + 1 >= args.size() || args[index + 1].empty() || args[index + 1].starts_with(L"--")) {
    std::wcerr << L"Missing value for " << option << L"\n";
    return false;
  }
  ++index;
  return true;
}

std::optional<bool> parseOnOff(const std::wstring& value) {
  if (iequals(value, L"on") || iequals(value, L"true") || value == L"1") return true;
  if (iequals(value, L"off") || iequals(value, L"false") || value == L"0") return false;
  return std::nullopt;
}

std::optional<OptionAction> parseOptionAction(const std::wstring& value) {
  if (iequals(value, L"default")) return OptionAction::Remove;
  const auto onOff = parseOnOff(value);
  if (!onOff.has_value()) return std::nullopt;
  return onOff.value() ? OptionAction::SetOn : OptionAction::SetOff;
}

bool parseArgs(int argc, wchar_t** argv, InstallerOptions& options) {
  std::vector<std::wstring> args;
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

  if (args.empty()) {
    options.command = L"gui";
    return true;
  }

  options.command = toLower(args[0]);
  if (options.command == L"refresh-thumbnails") {
    if (args.size() < 2 || args.size() > 3 || args[1].empty() || args[1].starts_with(L"--") ||
        (args.size() == 3 && !iequals(args[2], L"--recursive"))) return false;
    options.thumbnailFolder = args[1];
    options.recursive = args.size() == 3;
    return true;
  }
  if (options.command == L"--help" || options.command == L"-h" || options.command == L"/?") {
    options.command = L"help";
    return true;
  }

  for (std::size_t i = 1; i < args.size(); ++i) {
    const auto option = toLower(args[i]);
    if (option == L"--dll") {
      if (!requireValue(args, i, option)) return false;
      options.sourceDll = args[i];
    } else if (option == L"--install-dir") {
      if (!requireValue(args, i, option)) return false;
      options.installDir = args[i];
    } else if (option == L"--extensions") {
      if (!requireValue(args, i, option)) return false;
      options.extensionsSpecified = true;
      options.extensions = splitExtensions(args[i]);
    } else if (option == L"--extension") {
      if (!requireValue(args, i, option)) return false;
      if (!options.extensionsSpecified) options.extensions.clear();
      options.extensionsSpecified = true;
      options.extensions.push_back(normalizeExtension(args[i]));
    } else if (option == L"--preview") {
      if (!requireValue(args, i, option)) return false;
      const auto value = parseOnOff(args[i]);
      if (!value.has_value()) return false;
      options.preview = value.value();
    } else if (option == L"--thumbnail") {
      if (!requireValue(args, i, option)) return false;
      const auto value = parseOnOff(args[i]);
      if (!value.has_value()) return false;
      options.thumbnail = value.value();
    } else if (option == L"--audio" || option == L"--enable-audio") {
      if (!requireValue(args, i, option)) return false;
      const auto value = parseOptionAction(args[i]);
      if (!value.has_value()) return false;
      options.enableAudio = value.value();
    } else if (option == L"--autoplay") {
      if (!requireValue(args, i, option)) return false;
      const auto value = parseOptionAction(args[i]);
      if (!value.has_value()) return false;
      options.autoPlay = value.value();
    } else if (option == L"--space-to-play") {
      if (!requireValue(args, i, option)) return false;
      const auto value = parseOptionAction(args[i]);
      if (!value.has_value()) return false;
      options.spaceToPlay = value.value();
    } else if (option == L"--music-columns") {
      if (options.command != L"install" && options.command != L"configure") {
        std::wcerr << L"--music-columns is available only for install and configure.\n";
        return false;
      }
      if (!requireValue(args, i, option)) return false;
      const auto value = parseOptionAction(args[i]);
      if (!value) {
        std::wcerr << L"Expected on, off or default for --music-columns.\n";
        return false;
      }
      options.musicColumns = *value;
    } else if (option == L"--restart-explorer") {
      options.restartExplorer = true;
    } else if (option == L"--keep-settings") {
      options.keepSettings = true;
    } else if (option == L"--reset-options") {
      options.resetOptions = true;
    } else {
      std::wcerr << L"Unknown option: " << args[i] << L"\n";
      return false;
    }
  }

  return validExtensions(options.extensions);
}
}

#if defined(WPV_INSTALLER_TESTING)
// Entry points are omitted when this implementation is included by unit tests.
#elif defined(WPV_INSTALLER_GUI_SUBSYSTEM)
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  return runGui(instance);
}
#else
int wmain(int argc, wchar_t** argv) {
  try {
  InstallerOptions options;
  if (!parseArgs(argc, argv, options)) {
    printUsage();
    return 2;
  }

  if (options.command == L"help") {
    printUsage();
    return 0;
  }
  if (options.command == L"gui") return runGui(GetModuleHandleW(nullptr));
  if (options.command == L"refresh-thumbnails") {
    const auto result = runThumbnailRefresh(options);
    std::wcout << result.message << L"\n";
    return result.exitCode;
  }
  if (options.command == L"install") return install(options);
  if (options.command == L"configure") return configure(options);
  if (options.command == L"uninstall") return uninstall(options);
  if (options.command == L"status") return status();
  if (options.command == L"register-dev") return registerDevelopment(options);
  if (options.command == L"unregister-dev") return unregisterDevelopment(options);

  std::wcerr << L"Unknown command: " << options.command << L"\n";
  printUsage();
  return 2;
  } catch (const std::exception& error) {
    std::cerr << "Installer failed: " << error.what() << "\n";
    return 1;
  }
}
#endif
