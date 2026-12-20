#define WPV_INSTALLER_TESTING
#include "../../installer/native/main.cpp"
#include "TestCase.h"
#include <fstream>

namespace {
class InstallerRegistryTest : public ::wpv::test::Fixture {
protected:
  void SetUp() override {
    testPath = L"Software\\AudioPreviewForExplorer.Test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, testPath.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                              KEY_ALL_ACCESS, nullptr, &testRoot, nullptr), ERROR_SUCCESS);
    userRegistryRoot = testRoot;
    ASSERT_EQ(RegCreateKeyExW(testRoot, L"MergedClasses", 0, nullptr, REG_OPTION_NON_VOLATILE,
                              KEY_ALL_ACCESS, nullptr, &testClasses, nullptr), ERROR_SUCCESS);
    classesRegistryRoot = testClasses;
  }
  void TearDown() override {
    userRegistryRoot = HKEY_CURRENT_USER;
    classesRegistryRoot = HKEY_CLASSES_ROOT;
    if (testClasses) RegCloseKey(testClasses);
    if (testRoot) RegCloseKey(testRoot);
    if (testRoot) EXPECT_EQ(RegDeleteTreeW(HKEY_CURRENT_USER, testPath.c_str()), ERROR_SUCCESS);
  }
  std::wstring association(const std::wstring& extension, const wchar_t* handler = kPreviewHandlerGuid) {
    return classesSubkey(extension + L"\\shellex\\" + handler);
  }
  void installedExtensions(const std::wstring& extensions) {
    RegistryKey key;
    ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
    ASSERT_TRUE(setStringValue(key.key, L"Extensions", extensions));
  }
  HKEY testRoot = nullptr, testClasses = nullptr;
  std::wstring testPath;
};

TEST_F(InstallerRegistryTest, RestoresPreviousHandlerWithoutDeletingOtherValuesOrChildren) {
  const auto path = association(L".wav");
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{previous-provider}"));
  RegistryKey associationKey;
  ASSERT_TRUE(createKey(userRegistryRoot, path, associationKey));
  ASSERT_TRUE(setStringValue(associationKey.key, L"OtherOption", L"keep me"));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path + L"\\OtherChild", L"keep child"));
  ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
  ASSERT_TRUE(unregisterShellProviders({L".wav"}));
  EXPECT_EQ(readStringValue(userRegistryRoot, path, nullptr), L"{previous-provider}");
  EXPECT_EQ(readStringValue(userRegistryRoot, path, L"OtherOption"), L"keep me");
  EXPECT_EQ(readStringValue(userRegistryRoot, path + L"\\OtherChild", nullptr), L"keep child");
}

TEST_F(InstallerRegistryTest, PreservesHandlerInstalledByAnotherApplicationAfterUs) {
  const auto path = association(L".wav");
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{before}"));
  ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{after}"));
  ASSERT_TRUE(unregisterShellProviders({L".wav"}));
  EXPECT_EQ(readStringValue(userRegistryRoot, path, nullptr), L"{after}");
}

TEST_F(InstallerRegistryTest, ManifestFindsOldProgIdAfterDefaultApplicationChanges) {
  ASSERT_TRUE(setDefaultString(classesRegistryRoot, L".custom", L"Old.Audio"));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, association(L"Old.Audio"), L"{old-handler}"));
  InstallerOptions options;
  options.extensions = {L".custom"};
  options.thumbnail = false;
  ASSERT_TRUE(registerShellProviders(options, L"C:\\test\\extension.dll"));
  ASSERT_TRUE(setDefaultString(classesRegistryRoot, L".custom", L"New.Audio"));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, association(L"New.Audio"), L"{new-handler}"));
  ASSERT_TRUE(unregisterShellProviders({L".custom"}));
  EXPECT_EQ(readStringValue(userRegistryRoot, association(L"Old.Audio"), nullptr), L"{old-handler}");
  EXPECT_EQ(readStringValue(userRegistryRoot, association(L"New.Audio"), nullptr), L"{new-handler}");
  EXPECT_FALSE(readStringValue(userRegistryRoot, association(L".custom"), nullptr));
}

TEST_F(InstallerRegistryTest, ReinstallRestoresDisabledProviderAndRemovedExtensions) {
  const auto thumbnail = association(L".old", kThumbnailHandlerGuid);
  ASSERT_TRUE(setDefaultString(userRegistryRoot, thumbnail, L"{third-party-thumbnail}"));
  InstallerOptions original;
  original.extensions = {L".old"};
  ASSERT_TRUE(registerShellProviders(original, L"C:\\test\\old.dll"));
  ASSERT_TRUE(unregisterShellProviders(original.extensions));
  InstallerOptions replacement;
  replacement.extensions = {L".new"};
  replacement.thumbnail = false;
  ASSERT_TRUE(registerShellProviders(replacement, L"C:\\test\\new.dll"));
  EXPECT_EQ(readStringValue(userRegistryRoot, thumbnail, nullptr), L"{third-party-thumbnail}");
  EXPECT_FALSE(readStringValue(userRegistryRoot, association(L".old"), nullptr));
  EXPECT_EQ(readStringValue(userRegistryRoot, association(L".new"), nullptr), kPreviewClsid);
}

TEST_F(InstallerRegistryTest, LegacyRemovalOnlyRemovesOurOwnDefaultValue) {
  const auto thumbnail = association(L".wav", kThumbnailHandlerGuid);
  ASSERT_TRUE(setDefaultString(userRegistryRoot, thumbnail, L"{unrelated-thumbnail}"));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, association(L".wav"), kPreviewClsid));
  ASSERT_TRUE(unregisterShellProviders({L".wav"}));
  EXPECT_EQ(readStringValue(userRegistryRoot, thumbnail, nullptr), L"{unrelated-thumbnail}");
  EXPECT_FALSE(readStringValue(userRegistryRoot, association(L".wav"), nullptr));
}

TEST_F(InstallerRegistryTest, AssociationBackupRetainsRawRegistryTypeAndData) {
  RegistryValue original{REG_EXPAND_SZ, {0x25, 0, 0x58, 0, 0x25, 0, 0, 0}};
  const auto path = association(L".wav");
  ASSERT_TRUE(WriteRegistryValue(userRegistryRoot, path, L"", original));
  ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
  ASSERT_TRUE(unregisterShellProviders({L".wav"}));
  std::optional<RegistryValue> restored;
  ASSERT_TRUE(ReadRegistryValue(userRegistryRoot, path, L"", restored));
  EXPECT_EQ(restored, original);
}

TEST_F(InstallerRegistryTest, FailedRegistrationRollsBackBothAssociationsAndManifest) {
  const auto path = association(L".wav");
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{original}"));
  {
    RegistryTransaction transaction(userRegistryRoot);
    ASSERT_TRUE(watchRegistration(transaction, {L".wav"}));
    ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
    // Leaving without commit models an error in a later installation operation.
  }
  EXPECT_EQ(readStringValue(userRegistryRoot, path, nullptr), L"{original}");
  std::vector<AssociationBackup> records;
  ASSERT_TRUE(readAssociationManifest(records));
  EXPECT_TRUE(records.empty());
}

TEST_F(InstallerRegistryTest, RollbackPreservesConcurrentChangesToSharedKeys) {
  const auto path = association(L".wav");
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{original}"));
  {
    RegistryTransaction transaction(userRegistryRoot);
    ASSERT_TRUE(watchRegistration(transaction, {L".wav"}));
    ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
    ASSERT_TRUE(setDefaultString(userRegistryRoot, path + L"\\OtherProvider", L"new data"));
    RegistryKey key;
    ASSERT_TRUE(createKey(userRegistryRoot, path, key));
    ASSERT_TRUE(setStringValue(key.key, L"OtherOption", L"new setting"));
  }
  EXPECT_EQ(readStringValue(userRegistryRoot, path, nullptr), L"{original}");
  EXPECT_EQ(readStringValue(userRegistryRoot, path, L"OtherOption"), L"new setting");
  EXPECT_EQ(readStringValue(userRegistryRoot, path + L"\\OtherProvider", nullptr), L"new data");
}

TEST_F(InstallerRegistryTest, RollbackKeepsPreexistingEmptyKeysButRemovesNewKeys) {
  const auto path = association(L".wav");
  const auto other = association(L".wave");
  {
    RegistryKey key;
    ASSERT_TRUE(createKey(userRegistryRoot, path, key));
  }
  {
    RegistryTransaction transaction(userRegistryRoot);
    ASSERT_TRUE(watchRegistration(transaction, {L".wav", L".wave"}));
    ASSERT_TRUE(setDefaultString(userRegistryRoot, path, kPreviewClsid));
    ASSERT_TRUE(setDefaultString(userRegistryRoot, other, kPreviewClsid));
  }
  RegistryKey key, missing;
  EXPECT_TRUE(openKey(userRegistryRoot, path, KEY_READ, key));
  EXPECT_FALSE(openKey(userRegistryRoot, other, KEY_READ, missing));
}

TEST_F(InstallerRegistryTest, RepeatedRegistrationDoesNotOverwriteOriginalBackup) {
  const auto path = association(L".wav");
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{original}"));
  ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
  ASSERT_TRUE(registerAssociation(classesSubkey(L".wav"), kPreviewHandlerGuid, kPreviewClsid));
  ASSERT_TRUE(unregisterShellProviders({L".wav"}));
  EXPECT_EQ(readStringValue(userRegistryRoot, path, nullptr), L"{original}");
}

TEST_F(InstallerRegistryTest, OmittedExtensionsUseInstalledManifestInsteadOfDefaults) {
  installedExtensions(L".custom,.other");
  wchar_t executable[] = L"installer.exe", command[] = L"uninstall";
  wchar_t* args[] = {executable, command};
  InstallerOptions options;
  ASSERT_TRUE(parseArgs(2, args, options));
  EXPECT_FALSE(options.extensionsSpecified);
  EXPECT_EQ(installedExtensionsOrDefault(), (std::vector<std::wstring>{L".custom", L".other"}));
}

TEST_F(InstallerRegistryTest, ExplicitSingleExtensionDoesNotAppendWavDefaults) {
  wchar_t executable[] = L"installer.exe", command[] = L"install", option[] = L"--extension", extension[] = L"custom";
  wchar_t* args[] = {executable, command, option, extension};
  InstallerOptions options;
  ASSERT_TRUE(parseArgs(4, args, options));
  EXPECT_TRUE(options.extensionsSpecified);
  EXPECT_EQ(options.extensions, (std::vector<std::wstring>{L".custom"}));
}

TEST_F(InstallerRegistryTest, StoredCustomInstallationDirectoryIsUsedWhenOmitted) {
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
  ASSERT_TRUE(setStringValue(key.key, L"InstallDir", L"C:\\Custom Audio Preview"));
  EXPECT_EQ(installedDirOrDefault(InstallerOptions{}), L"C:\\Custom Audio Preview");
}

TEST_F(InstallerRegistryTest, RejectsRegistryPathAsExtension) {
  wchar_t executable[] = L"installer.exe", command[] = L"install", option[] = L"--extension", extension[] = L".wav\\Other";
  wchar_t* args[] = {executable, command, option, extension};
  InstallerOptions options;
  EXPECT_FALSE(parseArgs(4, args, options));
}

TEST_F(InstallerRegistryTest, RejectsMissingExtensionBeforeAnotherSwitch) {
  wchar_t executable[] = L"installer.exe", command[] = L"install";
  wchar_t option[] = L"--extension", next[] = L"--restart-explorer";
  wchar_t* args[] = {executable, command, option, next};
  InstallerOptions options;
  EXPECT_FALSE(parseArgs(4, args, options));
}

TEST_F(InstallerRegistryTest, GuiReportsInvalidExtensionsBeforeChangingRegistration) {
  const auto path = association(L".wav");
  ASSERT_TRUE(setDefaultString(userRegistryRoot, path, L"{original}"));
  InstallerOptions options;
  options.extensionsSpecified = true;
  options.extensions = splitExtensions(L".wav, .bad\\path");
  options.sourceDll = L"missing-file-for-validation-test.dll";
  const auto result = std::async(std::launch::async, performGuiAction, IDC_INSTALL, options).get();
  EXPECT_EQ(result.exitCode, 2);
  EXPECT_NE(result.message.find(L".bad\\path"), std::wstring::npos);
  EXPECT_EQ(readStringValue(userRegistryRoot, path, nullptr), L"{original}");
  EXPECT_FALSE(validExtensions(splitExtensions(L" , ")));
  EXPECT_FALSE(validExtensions(splitExtensions(L"w av")));
  EXPECT_TRUE(validExtensions(splitExtensions(L" WAV , .wave ")));
  EXPECT_TRUE(associationKeysForExtension(L".bad\\path").empty());
}

TEST_F(InstallerRegistryTest, MusicColumnsIsOptInAndLeavesSavedViewsAlone) {
  constexpr auto bag = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\Bags\\17\\Shell";
  constexpr auto all = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\Bags\\AllFolders\\Shell";
  constexpr auto general = L"prop:0System.ItemNameDisplay;0System.Size;0System.DateModified";
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kGeneralView, key));
  ASSERT_TRUE(setStringValue(key.key, L"ColumnList", general));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, bag, L"saved"));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, all, L"unchanged"));
  InstallerOptions options;
  options.command = L"configure";
  options.enableAudio = OptionAction::SetOn;
  ASSERT_EQ(configure(options), 0);
  EXPECT_FALSE(readStringValue(userRegistryRoot, kMusicView, L"ColumnList"));
  options.musicColumns = OptionAction::SetOn;
  ASSERT_EQ(configure(options), 0);
  EXPECT_TRUE(musicColumnsEnabled());
  EXPECT_EQ(readStringValue(userRegistryRoot, kMusicView, L"ColumnList"), general);
  EXPECT_EQ(readDwordValue(userRegistryRoot, kMusicView, L"LogicalViewMode"), 1u);
  EXPECT_EQ(readStringValue(userRegistryRoot, bag, nullptr), L"saved");
  EXPECT_EQ(readStringValue(userRegistryRoot, all, nullptr), L"unchanged");
  EXPECT_FALSE(readStringValue(userRegistryRoot, all, L"FolderType"));
  options.musicColumns = OptionAction::None;
  options.autoPlay = OptionAction::SetOn;
  ASSERT_EQ(configure(options), 0);
  EXPECT_TRUE(musicColumnsEnabled());
  options.resetOptions = true;
  ASSERT_EQ(configure(options), 0);
  EXPECT_FALSE(musicColumnsEnabled());
  RegistryKey absent;
  EXPECT_FALSE(openKey(userRegistryRoot, kMusicView, KEY_READ, absent));
  EXPECT_FALSE(openKey(userRegistryRoot, kMusicBackup, KEY_READ, absent));
  EXPECT_EQ(readStringValue(userRegistryRoot, kGeneralView, L"ColumnList"), general);
}

TEST_F(InstallerRegistryTest, MusicColumnsRestoresPriorViewAfterReinstall) {
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kMusicView, key));
  const RegistryValue original{REG_BINARY, {4, 0, 0, 9}};
  ASSERT_TRUE(WriteRegistryValue(userRegistryRoot, kMusicView, L"ColumnList", original));
  ASSERT_TRUE(setStringValue(key.key, L"SortByList", L"prop:System.Size"));
  for (const auto action : {OptionAction::SetOn, OptionAction::SetOn, OptionAction::SetOff}) {
    RegistryTransaction tx(userRegistryRoot);
    ASSERT_TRUE(applyMusicColumns(tx, action));
    tx.Commit();
    EXPECT_EQ(musicColumnsEnabled(), action == OptionAction::SetOn);
    EXPECT_EQ(readStringValue(userRegistryRoot, kMusicView, L"SortByList"), L"prop:System.Size");
  }
  std::optional<RegistryValue> restored;
  ASSERT_TRUE(ReadRegistryValue(userRegistryRoot, kMusicView, L"ColumnList", restored));
  EXPECT_EQ(restored, original);
  EXPECT_FALSE(readDwordValue(userRegistryRoot, kMusicView, L"LogicalViewMode"));
}

TEST_F(InstallerRegistryTest, MusicColumnsRespectsLaterThirdPartyChanges) {
  InstallerOptions options;
  options.musicColumns = OptionAction::SetOn;
  ASSERT_EQ(configure(options), 0);
  RegistryKey key;
  ASSERT_TRUE(openKey(userRegistryRoot, kMusicView, KEY_SET_VALUE, key));
  ASSERT_TRUE(setStringValue(key.key, L"ColumnList", L"prop:0System.Title"));
  ASSERT_TRUE(setDwordValue(key.key, L"Order", 5));
  EXPECT_FALSE(musicColumnsEnabled());
  options.musicColumns = OptionAction::SetOff;
  ASSERT_EQ(configure(options), 0);
  EXPECT_EQ(readStringValue(userRegistryRoot, kMusicView, L"ColumnList"), L"prop:0System.Title");
  EXPECT_EQ(readDwordValue(userRegistryRoot, kMusicView, L"Order"), 5u);
  EXPECT_FALSE(readStringValue(userRegistryRoot, kMusicBackup, L"Applied"));
}

TEST_F(InstallerRegistryTest, MusicColumnsRollsBackOnFailureWithoutReplacingUnrelatedValues) {
  {
    RegistryTransaction tx(userRegistryRoot);
    ASSERT_TRUE(applyMusicColumns(tx, OptionAction::SetOn));
    ASSERT_TRUE(musicColumnsEnabled());
    ASSERT_TRUE(setDefaultString(userRegistryRoot, kMusicView, L"unrelated"));
  }
  EXPECT_FALSE(musicColumnsEnabled());
  EXPECT_FALSE(readStringValue(userRegistryRoot, kMusicView, L"ColumnList"));
  EXPECT_EQ(readStringValue(userRegistryRoot, kMusicView, nullptr), L"unrelated");
  EXPECT_FALSE(readStringValue(userRegistryRoot, kMusicBackup, L"Applied"));
}

TEST_F(InstallerRegistryTest, MusicColumnsCommandLineSupportsInstallConfigureAndRestore) {
  wchar_t file[] = L"installer.exe", installCommand[] = L"install", configureCommand[] = L"configure";
  wchar_t option[] = L"--music-columns", on[] = L"on", off[] = L"off", restore[] = L"default", invalid[] = L"maybe";
  wchar_t* args[] = {file, installCommand, option, on};
  InstallerOptions options;
  ASSERT_TRUE(parseArgs(4, args, options));
  EXPECT_EQ(options.musicColumns, OptionAction::SetOn);
  args[1] = configureCommand;
  args[3] = off;
  ASSERT_TRUE(parseArgs(4, args, options));
  EXPECT_EQ(options.musicColumns, OptionAction::SetOff);
  args[3] = restore;
  ASSERT_TRUE(parseArgs(4, args, options));
  EXPECT_EQ(options.musicColumns, OptionAction::Remove);
  args[3] = invalid;
  EXPECT_FALSE(parseArgs(4, args, options));
  EXPECT_FALSE(parseArgs(3, args, options));
}

TEST(InstallerLifecycle, RefreshRequiresAFolderAndExplicitRecursion) {
  wchar_t exe[] = L"AudioPreviewInstaller.exe", command[] = L"refresh-thumbnails";
  wchar_t folder[] = L"C:\\Test Samples", recurse[] = L"--recursive", other[] = L"--restart-explorer";
  wchar_t* args[]{exe, command, folder, recurse, other};
  InstallerOptions options;
  EXPECT_FALSE(parseArgs(2, args, options));
  ASSERT_TRUE(parseArgs(3, args, options));
  EXPECT_EQ(options.thumbnailFolder, std::filesystem::path(folder));
  EXPECT_FALSE(options.recursive);
  ASSERT_TRUE(parseArgs(4, args, options));
  EXPECT_TRUE(options.recursive);
  EXPECT_FALSE(parseArgs(5, args, options));
  args[3] = other;
  EXPECT_FALSE(parseArgs(4, args, options));
  args[2] = recurse;
  EXPECT_FALSE(parseArgs(3, args, options));
}

TEST_F(InstallerRegistryTest, HiddenGuiTracksKeyboardAccessPlaybackOptionsAndPendingWork) {
  ASSERT_TRUE(registerComServer(kThumbnailClsid, L"Test thumbnail", L"C:\\test\\extension.dll", std::nullopt));
  WNDCLASSW cls{};
  cls.lpfnWndProc = installerWindowProc;
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.lpszClassName = L"AudioPreviewInstallerTestWindow";
  ASSERT_NE(RegisterClassW(&cls), 0);
  GuiState state;
  const HWND window = CreateWindowW(cls.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                    0, 0, 660, 510, nullptr, nullptr, cls.hInstance, &state);
  ASSERT_NE(window, nullptr);
  EXPECT_FALSE(isChecked(state.preview));
  EXPECT_TRUE(isChecked(state.thumbnail));
  EXPECT_FALSE(isChecked(state.musicColumns));
  EXPECT_EQ(optionsFromGui(state).musicColumns, OptionAction::None);
  setChecked(state.musicColumns, true);
  EXPECT_EQ(optionsFromGui(state).musicColumns, OptionAction::SetOn);
  for (int id = IDC_DLL_PATH; id <= IDC_STATUS_TEXT; ++id) {
    EXPECT_NE(GetWindowLongPtrW(GetDlgItem(window, id), GWL_STYLE) & WS_TABSTOP, 0) << id;
  }
  for (const UINT dpi : {96u, 144u, 96u}) {
    const auto size = installerWindowSize(dpi, WS_OVERLAPPEDWINDOW, true);
    RECT target{0, 0, size.cx, size.cy};
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&target));
    EXPECT_EQ(state.dpi, dpi);
    RECT path{}, browse{}, status{}, action{};
    EXPECT_TRUE(GetWindowRect(state.dllPath, &path));
    EXPECT_TRUE(GetWindowRect(GetDlgItem(window, IDC_BROWSE_DLL), &browse));
    EXPECT_TRUE(GetWindowRect(state.statusText, &status));
    EXPECT_TRUE(GetWindowRect(GetDlgItem(window, IDC_INSTALL), &action));
    EXPECT_TRUE(path.left < path.right && path.right < browse.left);
    EXPECT_TRUE(status.top < status.bottom && status.bottom < action.top);
    EXPECT_TRUE(action.bottom - action.top >= MulDiv(30, dpi, 96));
    EXPECT_EQ(SendMessageW(state.dllPath, WM_GETFONT, 0, 0), reinterpret_cast<LRESULT>(state.font));
    EXPECT_TRUE(isChecked(state.thumbnail));
  }
  setChecked(state.audio, false);
  SendMessageW(window, WM_COMMAND, MAKEWPARAM(IDC_AUDIO, BN_CLICKED), reinterpret_cast<LPARAM>(state.audio));
  EXPECT_FALSE(IsWindowEnabled(state.autoPlay));
  EXPECT_FALSE(IsWindowEnabled(state.spaceToPlay));

  const HWND refresh = GetDlgItem(window, IDC_REFRESH_THUMBNAILS);
  EXPECT_TRUE(IsWindowEnabled(refresh));
  std::promise<GuiResult> operation;
  state.pending = operation.get_future();
  refreshControls(state);
  EXPECT_FALSE(IsWindowEnabled(GetDlgItem(window, IDC_INSTALL)));
  EXPECT_FALSE(IsWindowEnabled(refresh));
  EXPECT_FALSE(IsWindowEnabled(state.musicColumns));
  SendMessageW(window, WM_CLOSE, 0, 0);
  EXPECT_TRUE(IsWindow(window));
  operation.set_value({0, L"Done"});
  SendMessageW(window, WM_TIMER, kActionTimer, 0);
  EXPECT_TRUE(IsWindowEnabled(GetDlgItem(window, IDC_INSTALL)));
  EXPECT_FALSE(IsWindowEnabled(state.autoPlay));
  EXPECT_TRUE(windowText(state.statusText).starts_with(L"Done"));
  std::promise<GuiResult> refreshOperation;
  state.pending = refreshOperation.get_future();
  state.thumbnailRefresh.emplace();
  refreshControls(state);
  EXPECT_TRUE(IsWindowEnabled(refresh));
  SendMessageW(window, WM_COMMAND, MAKEWPARAM(IDC_REFRESH_THUMBNAILS, BN_CLICKED), reinterpret_cast<LPARAM>(refresh));
  EXPECT_TRUE(state.thumbnailRefresh->stop_requested());
  EXPECT_FALSE(IsWindowEnabled(refresh));
  refreshOperation.set_value({0, L"Cancelled"});
  SendMessageW(window, WM_TIMER, kActionTimer, 0);
  EXPECT_FALSE(state.thumbnailRefresh.has_value());
  EXPECT_TRUE(IsWindowEnabled(refresh));
  DestroyWindow(window);
  MSG quit{};
  PeekMessageW(&quit, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
  EXPECT_TRUE(UnregisterClassW(cls.lpszClassName, cls.hInstance));
}

TEST_F(InstallerRegistryTest, UninstallUsesStoredCustomExtensionsAndDirectory) {
  const auto directory = std::filesystem::temp_directory_path() /
      (L"AudioPreview-uninstall-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
  ASSERT_TRUE(std::filesystem::create_directory(directory));
  { std::ofstream(directory / kShellExtensionDllName) << "fake dll"; }
  installedExtensions(L".custom");
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
  ASSERT_TRUE(setStringValue(key.key, L"InstallDir", directory.wstring()));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, association(L".custom"), kPreviewClsid));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, association(L".wav"), L"{other-handler}"));
  InstallerOptions columns;
  columns.musicColumns = OptionAction::SetOn;
  ASSERT_EQ(configure(columns), 0);
  ASSERT_TRUE(musicColumnsEnabled());
  EXPECT_EQ(uninstall(InstallerOptions{}), 0);
  EXPECT_FALSE(musicColumnsEnabled());
  EXPECT_FALSE(readStringValue(userRegistryRoot, kMusicView, L"ColumnList"));
  EXPECT_FALSE(readStringValue(userRegistryRoot, association(L".custom"), nullptr));
  EXPECT_EQ(readStringValue(userRegistryRoot, association(L".wav"), nullptr), L"{other-handler}");
  EXPECT_FALSE(std::filesystem::exists(directory));
}

TEST_F(InstallerRegistryTest, LockedFileReportsFailureAndKeepsUninstallMetadata) {
  const auto directory = std::filesystem::temp_directory_path() /
      (L"AudioPreview-locked-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
  ASSERT_TRUE(std::filesystem::create_directory(directory));
  const auto path = directory / kShellExtensionDllName;
  const auto installer = directory / kInstallerExeName;
  { std::ofstream(path) << "fake dll"; std::ofstream(installer) << "fake exe"; }
  ASSERT_TRUE(writeUninstallEntry(directory, installer));
  installedExtensions(L".custom");
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
  ASSERT_TRUE(setStringValue(key.key, L"InstallDir", directory.wstring()));
  const auto locked = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(locked, INVALID_HANDLE_VALUE);
  EXPECT_EQ(uninstall(InstallerOptions{}), 1);
  EXPECT_EQ(readInstallValue(L"InstallDir"), directory.wstring());
  EXPECT_TRUE(std::filesystem::exists(path));
  EXPECT_TRUE(std::filesystem::exists(installer));
  EXPECT_EQ(readStringValue(userRegistryRoot, kUninstallSubkey, L"UninstallString"), quote(installer) + L" uninstall");
  CloseHandle(locked);
  EXPECT_EQ(uninstall(InstallerOptions{}), 0);
  EXPECT_FALSE(std::filesystem::exists(directory));
  EXPECT_FALSE(readStringValue(userRegistryRoot, kUninstallSubkey, L"UninstallString"));
}

TEST_F(InstallerRegistryTest, InvalidUninstallFolderDoesNotRemoveFilesOrRegistration) {
  const auto file = std::filesystem::temp_directory_path() / (L"AudioPreview-test-" + newInstallToken() + L".txt");
  { std::ofstream(file) << "unrelated file"; }
  ASSERT_TRUE(std::filesystem::is_regular_file(file));
  ASSERT_TRUE(setDefaultString(userRegistryRoot, association(L".wav"), kPreviewClsid));
  InstallerOptions options;
  options.installDir = file;
  EXPECT_NE(uninstall(options), 0);
  EXPECT_EQ(readStringValue(userRegistryRoot, association(L".wav"), nullptr), kPreviewClsid);
  EXPECT_TRUE(std::filesystem::remove(file));
}

TEST_F(InstallerRegistryTest, UninstallRejectsFolderDifferentFromRecordedLocation) {
  const auto directory = std::filesystem::temp_directory_path() / (L"AudioPreview-test-" + newInstallToken());
  ASSERT_TRUE(std::filesystem::create_directory(directory));
  const auto file = directory / kShellExtensionDllName;
  { std::ofstream(file) << "unrelated dll"; }
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
  ASSERT_TRUE(setStringValue(key.key, L"InstallDir", (directory / L"actual").wstring()));
  InstallerOptions options;
  options.installDir = directory;
  EXPECT_EQ(uninstall(options), 2);
  EXPECT_EQ(readInstallValue(L"InstallDir"), (directory / L"actual").wstring());
  EXPECT_TRUE(std::filesystem::remove(file));
  EXPECT_TRUE(std::filesystem::remove(directory));
}

TEST_F(InstallerRegistryTest, SuccessfulReinstallCancelsEarlierCleanupGeneration) {
  ASSERT_TRUE(writeInstallMetadata(L"C:\\Installed", L"C:\\Installed\\extension.dll", L"C:\\Installed\\installer.exe", {L".wav"}));
  const auto originalGeneration = readInstallValue(L"InstallGeneration");
  ASSERT_TRUE(originalGeneration.has_value());
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
  ASSERT_TRUE(setStringValue(key.key, L"PendingCleanupToken", L"old-cleanup"));
  ASSERT_TRUE(setStringValue(key.key, L"PendingCleanupExecutable", L"C:\\Installed\\installer.exe"));
  ASSERT_TRUE(writeInstallMetadata(L"C:\\Installed", L"C:\\Installed\\extension.dll", L"C:\\Installed\\installer.exe", {L".wav"}));
  EXPECT_NE(readInstallValue(L"InstallGeneration"), originalGeneration);
  EXPECT_FALSE(readInstallValue(L"PendingCleanupToken"));
  EXPECT_FALSE(readInstallValue(L"PendingCleanupExecutable"));
}

TEST_F(InstallerRegistryTest, FailedReinstallRestoresEarlierCleanupGeneration) {
  ASSERT_TRUE(writeInstallMetadata(L"C:\\Installed", L"C:\\Installed\\extension.dll", L"C:\\Installed\\installer.exe", {L".wav"}));
  const auto originalGeneration = readInstallValue(L"InstallGeneration");
  RegistryKey key;
  ASSERT_TRUE(createKey(userRegistryRoot, kInstallSubkey, key));
  ASSERT_TRUE(setStringValue(key.key, L"PendingCleanupToken", L"old-cleanup"));
  {
    RegistryTransaction transaction(userRegistryRoot);
    ASSERT_TRUE(transaction.WatchTree(kInstallSubkey));
    ASSERT_TRUE(writeInstallMetadata(L"C:\\Installed", L"C:\\Installed\\extension.dll", L"C:\\Installed\\installer.exe", {L".wav"}));
  }
  EXPECT_EQ(readInstallValue(L"InstallGeneration"), originalGeneration);
  EXPECT_EQ(readInstallValue(L"PendingCleanupToken"), L"old-cleanup");
}

int stops = 0, starts = 0;
void countStop() { ++stops; }
void countStart() { ++starts; }
TEST(InstallerLifecycle, RestartsShellWhenAnOperationThrows) {
  starts = stops = 0;
  try {
    ShellRestartGuard guard(true, countStop, countStart);
    throw std::runtime_error("simulated file-copy error");
  } catch (const std::runtime_error&) {}
  EXPECT_EQ(stops, 1);
  EXPECT_EQ(starts, 1);
}

TEST(InstallerLifecycle, RestartsShellWhenStoppingFailsPartwayThrough) {
  starts = 0;
  auto stop = []() { throw std::runtime_error("simulated stop failure"); };
  EXPECT_THROW(ShellRestartGuard(true, stop, countStart), std::runtime_error);
  EXPECT_EQ(starts, 1);
}

TEST(InstallerLifecycle, RejectsDirectoriesNamedLikeInstalledFiles) {
  const auto directory = std::filesystem::temp_directory_path() / (L"AudioPreview-test-" + newInstallToken());
  const auto destination = directory / kShellExtensionDllName;
  ASSERT_TRUE(std::filesystem::create_directories(destination));
  const auto source = directory / L"source.dll";
  { std::ofstream(source) << "fake dll"; }
  {
    FileInstallTransaction files;
    EXPECT_FALSE(files.Copy(source, destination));
  }
  EXPECT_FALSE(removeInstalledFile(destination));
  EXPECT_TRUE(std::filesystem::is_directory(destination));
  EXPECT_TRUE(std::filesystem::remove(source));
  EXPECT_TRUE(std::filesystem::remove(destination));
  EXPECT_TRUE(std::filesystem::remove(directory));
}

TEST(InstallerLifecycle, FailedFileInstallRestoresPreviousVersion) {
  const auto directory = std::filesystem::temp_directory_path() /
      (L"AudioPreview-installer-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
  ASSERT_TRUE(std::filesystem::create_directory(directory));
  const auto oldFile = directory / L"installed.txt", newFile = directory / L"source.txt";
  { std::ofstream(oldFile) << "old"; std::ofstream(newFile) << "new"; }
  {
    FileInstallTransaction files;
    ASSERT_TRUE(files.Copy(newFile, oldFile));
    EXPECT_FALSE(files.Copy(directory / L"missing-source", directory / L"other.txt"));
  }
  std::string contents;
  { std::ifstream stream(oldFile); stream >> contents; }
  EXPECT_EQ(contents, "old");
  EXPECT_FALSE(std::filesystem::exists(directory / L"other.txt"));
  std::filesystem::remove(oldFile);
  std::filesystem::remove(newFile);
  EXPECT_TRUE(std::filesystem::remove(directory));
}

TEST(InstallerLifecycle, CleanupScriptQuotesDirectoryAsLiteral) {
  EXPECT_EQ(powerShellLiteral(L"C:\\O'Brien;$test\\installer.exe"), L"'C:\\O''Brien;$test\\installer.exe'");
  EXPECT_EQ(base64Utf16(L"A"), L"QQA=");
  const auto script = cleanupScript(L"C:\\O'Brien\\installer.exe", L"C:\\O'Brien", 1234, L"cleanup-token", L"generation", L"Local\\TestMutex");
  EXPECT_NE(script.find(L"Wait-Process -Id 1234"), std::wstring::npos);
  EXPECT_NE(script.find(L"'C:\\O''Brien\\installer.exe'"), std::wstring::npos);
}
TEST(InstallerLifecycle, CleanupScriptParsesWithoutExecutingCleanup) {
  const auto source = cleanupScript(L"C:\\O'Brien;$test\\installer.exe", L"C:\\O'Brien;$test", 1234,
                                    L"pending-token", L"install-generation", L"Global\\TestMutex");
  const auto parseOnly = L"$source=[System.Text.Encoding]::Unicode.GetString([System.Convert]::FromBase64String('" +
      base64Utf16(source) + L"')); $tokens=$null; $errors=$null; "
      L"[System.Management.Automation.Language.Parser]::ParseInput($source,[ref]$tokens,[ref]$errors) | Out-Null; "
      L"if($errors.Count){exit 1}; exit 0";
  wchar_t systemDirectory[MAX_PATH + 1]{};
  ASSERT_NE(GetSystemDirectoryW(systemDirectory, MAX_PATH), 0u);
  const auto executable = std::filesystem::path(systemDirectory) / L"WindowsPowerShell/v1.0/powershell.exe";
  auto command = quote(executable) + L" -NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand " + base64Utf16(parseOnly);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  ASSERT_TRUE(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, systemDirectory, &startup, &process));
  const auto waited = WaitForSingleObject(process.hProcess, 10000);
  if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
  DWORD result = 1;
  GetExitCodeProcess(process.hProcess, &result);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  EXPECT_EQ(waited, WAIT_OBJECT_0);
  EXPECT_EQ(result, 0u);
}

} // namespace
