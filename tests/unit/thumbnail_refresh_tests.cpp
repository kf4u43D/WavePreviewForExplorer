#include "../../installer/native/ThumbnailRefresh.h"
#include "TestCase.h"
#include <fstream>

namespace {
namespace fs = std::filesystem;
namespace refresh = wpv::installer::thumbnail_refresh_detail;

struct FakeCache {
  std::vector<fs::path> opened;
  std::vector<UINT> extracted;
  unsigned notifications = 0;
  std::stop_source* cancelOnProbe = nullptr;
  std::stop_source* cancelOnExtract = nullptr;

  bool open(const fs::path& path) {
    opened.push_back(path.filename());
    return opened.back() != L"unavailable.wav";
  }
  UINT cachedSize() const {
    if (cancelOnProbe) cancelOnProbe->request_stop();
    if (opened.back() == L"uncached.wav") return 0;
    if (opened.back() == L"white.wav") return 96;
    return 768;
  }
  bool extract(UINT size) {
    extracted.push_back(size);
    if (cancelOnExtract) cancelOnExtract->request_stop();
    return opened.back() != L"broken.wave";
  }
  void notify() { ++notifications; }
};

struct ThumbnailRefresh : wpv::test::Fixture {
  fs::path root;
  FakeCache cache;

  void SetUp() override {
    const auto path = fs::temp_directory_path() /
        (L"AudioPreview-refresh-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    ASSERT_TRUE(fs::create_directory(path));
    root = path;
  }
  void TearDown() override {
    if (!root.empty()) fs::remove_all(root);
  }
  void add(const fs::path& name) {
    std::ofstream file(root / name, std::ios::binary);
    ASSERT_TRUE(file << "unchanged");
  }
};

TEST_F(ThumbnailRefresh, RejectsDriveRootsNetworkPathsAndInvalidFoldersBeforeCacheAccess) {
  add(L"file.wav");
  for (const fs::path& path : {fs::path{}, root.root_path(), root / L"missing", root / L"file.wav",
                               fs::path(LR"(\\example.invalid\share\audio)"), fs::path(LR"(\\?\C:\)")}) {
    EXPECT_THROW(refresh::localDirectory(path), std::exception);
  }
  EXPECT_THROW(refresh::localDirectory(root.root_path() / L"folder" / L".."), std::invalid_argument);
  EXPECT_THROW(refresh::localDirectory(root.root_name()), std::invalid_argument);
  EXPECT_EQ(refresh::localDirectory(root / L"."), root);
}

TEST_F(ThumbnailRefresh, ExcludesLinksPlaceholdersAndOfflineFilesOrFolders) {
  for (const auto flag : {FILE_ATTRIBUTE_REPARSE_POINT, FILE_ATTRIBUTE_OFFLINE,
                          FILE_ATTRIBUTE_RECALL_ON_OPEN, FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS}) {
    EXPECT_TRUE(refresh::excluded(flag));
    EXPECT_TRUE(refresh::excluded(flag | FILE_ATTRIBUTE_DIRECTORY));
  }
  EXPECT_FALSE(refresh::excluded(FILE_ATTRIBUTE_NORMAL));
  EXPECT_FALSE(refresh::excluded(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE));
}

TEST_F(ThumbnailRefresh, FiltersByExtensionAndRecursesOnlyWhenRequested) {
  add(L"Mix.WaV");
  add(L"ignore.wav.txt");
  add(L"cover.png");
  add(L"other.mp3");
  ASSERT_TRUE(fs::create_directory(root / L"nested.wav"));
  add(L"nested.wav/été.WAVE");
  const auto direct = refresh::refresh(root, false, {}, cache);
  EXPECT_EQ(direct.refreshed, 1u);
  EXPECT_EQ(direct.skipped, 0u);
  ASSERT_EQ(cache.opened.size(), 1u);
  EXPECT_EQ(cache.opened.front(), L"Mix.WaV");
  cache = {};
  const auto all = refresh::refresh(root, true, {}, cache);
  EXPECT_EQ(all.refreshed, 2u);
  EXPECT_EQ(all.failed, 0u);
  EXPECT_EQ(all.skipped, 0u);
  ASSERT_EQ(cache.opened.size(), 2u);
  EXPECT_EQ(cache.opened.back(), L"été.WAVE");
  EXPECT_EQ(cache.notifications, 2u);
}

TEST_F(ThumbnailRefresh, RepairsOpaqueLegacyImageOnceAndLeavesUncachedAudioAlone) {
  add(L"white.wav");
  add(L"uncached.wav");
  const auto modified = fs::last_write_time(root / L"white.wav");
  const auto result = refresh::refresh(root, false, {}, cache);
  EXPECT_EQ(result.refreshed, 1u);
  EXPECT_EQ(result.skipped, 1u);
  EXPECT_EQ(result.failed, 0u);
  EXPECT_FALSE(result.cancelled);
  EXPECT_EQ(cache.extracted, std::vector<UINT>{96});
  EXPECT_EQ(cache.notifications, 1u);
  EXPECT_EQ(fs::last_write_time(root / L"white.wav"), modified);
  EXPECT_EQ(fs::file_size(root / L"white.wav"), 9u);
}

TEST_F(ThumbnailRefresh, NeverHandsAnItemThatHasDisappearedToTheShell) {
  wpv::installer::ThumbnailRefreshResult result;
  refresh::repairFile(cache, root / L"gone.wav", {}, result);
  EXPECT_EQ(result.failed, 1u);
  EXPECT_TRUE(cache.opened.empty());
  EXPECT_TRUE(cache.extracted.empty());
  EXPECT_EQ(cache.notifications, 0u);
}

TEST_F(ThumbnailRefresh, CountsFailuresOnceAndNotifiesOnlyChangedItems) {
  add(L"ok.wav");
  add(L"broken.wave");
  add(L"unavailable.wav");
  const auto result = refresh::refresh(root, false, {}, cache);
  EXPECT_EQ(result.refreshed, 1u);
  EXPECT_EQ(result.failed, 2u);
  EXPECT_EQ(result.skipped, 0u);
  EXPECT_EQ(cache.extracted, (std::vector<UINT>{256, 256}));
  EXPECT_EQ(cache.notifications, 1u);
}

TEST_F(ThumbnailRefresh, CancelsBeforeOpeningDuringLookupAndAfterCurrentExtraction) {
  add(L"session.wav");
  std::stop_source stopped;
  stopped.request_stop();
  EXPECT_TRUE(refresh::refresh(root, true, stopped.get_token(), cache).cancelled);
  EXPECT_TRUE(cache.opened.empty());
  std::stop_source probing;
  cache.cancelOnProbe = &probing;
  EXPECT_TRUE(refresh::refresh(root, true, probing.get_token(), cache).cancelled);
  EXPECT_TRUE(cache.extracted.empty());
  EXPECT_EQ(cache.notifications, 0u);
  cache.cancelOnProbe = nullptr;
  std::stop_source extracting;
  cache.cancelOnExtract = &extracting;
  const auto result = refresh::refresh(root, true, extracting.get_token(), cache);
  EXPECT_TRUE(result.cancelled);
  EXPECT_EQ(cache.extracted, std::vector<UINT>{256});
  EXPECT_EQ(cache.notifications, 1u);
}
} // namespace
