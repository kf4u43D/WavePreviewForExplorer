#include "PreviewHandler/PlaybackSession.h"
#include "ComModule.h"
#include "TestCase.h"
#include <chrono>
#include <thread>

namespace wpv::shell {
struct PlaybackSessionTestAccess {
  using Output = PlaybackSession::Output;
  static auto start(std::shared_ptr<const audio::Pcm16Audio> pcm, std::shared_ptr<Output> output) {
    return PlaybackSession::submit(std::move(pcm), std::move(output));
  }
};
}

namespace {
using wpv::shell::PlaybackSessionTestAccess;
using namespace std::chrono_literals;

template<class Condition>
bool until(Condition condition) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!condition() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
  return condition();
}

std::shared_ptr<wpv::audio::Pcm16Audio> clip() {
  auto pcm = std::make_shared<wpv::audio::Pcm16Audio>();
  pcm->channels = 2;
  pcm->sampleRate = 1000;
  pcm->samples.resize(4000);
  return pcm;
}

struct FakeOutput final : PlaybackSessionTestAccess::Output {
  enum class Error { none, open, prepare, write };
  Error error = Error::none;
  bool completeOnWrite = false;
  std::atomic<bool> holdOpen{false}, holdReset{false}, holdHeader{false};
  std::atomic<unsigned> opens{0}, prepares{0}, writes{0}, resets{0}, unprepares{0}, closes{0};
  HANDLE completion = nullptr;
  DWORD thread = 0;
  MMRESULT open(const WAVEFORMATEX& format, HANDLE done) noexcept override {
    thread = GetCurrentThreadId();
    completion = done;
    ++opens;
    if (!until([&] { return !holdOpen.load(); })) return MMSYSERR_ERROR;
    if (format.nAvgBytesPerSec != 4000 || format.nBlockAlign != 4) return WAVERR_BADFORMAT;
    return error == Error::open ? MMSYSERR_ERROR : MMSYSERR_NOERROR;
  }
  MMRESULT prepare(WAVEHDR& header) noexcept override {
    ++prepares;
    return error == Error::prepare || !header.lpData || header.dwBufferLength != 4000
        ? MMSYSERR_ERROR : MMSYSERR_NOERROR;
  }
  MMRESULT write(WAVEHDR& header) noexcept override {
    ++writes;
    if (error == Error::write) return MMSYSERR_ERROR;
    if (completeOnWrite) {
      header.dwFlags |= WHDR_DONE;
      SetEvent(completion);
    }
    return MMSYSERR_NOERROR;
  }
  MMRESULT position(MMTIME& time) noexcept override {
    time.wType = TIME_BYTES;
    time.u.cb = 2000;
    return MMSYSERR_NOERROR;
  }
  MMRESULT reset() noexcept override {
    ++resets;
    return until([&] { return !holdReset.load(); }) ? MMSYSERR_NOERROR : MMSYSERR_ERROR;
  }
  MMRESULT unprepare(WAVEHDR&) noexcept override {
    ++unprepares;
    return holdHeader ? WAVERR_STILLPLAYING : MMSYSERR_NOERROR;
  }
  MMRESULT close() noexcept override { ++closes; return MMSYSERR_NOERROR; }
};

TEST(PlaybackSession, RejectsInvalidInputBeforeSubmission) {
  auto output = std::make_shared<FakeOutput>();
  EXPECT_FALSE(PlaybackSessionTestAccess::start({}, output));
  auto pcm = clip();
  pcm->samples.pop_back();
  EXPECT_FALSE(PlaybackSessionTestAccess::start(pcm, output));
  pcm->samples.push_back(0);
  pcm->sampleRate = MAXDWORD;
  EXPECT_FALSE(PlaybackSessionTestAccess::start(pcm, output));
  EXPECT_EQ(output->opens.load(), 0u);
}

TEST(PlaybackSession, CompletesOnWorkerAndReportsDuration) {
  auto output = std::make_shared<FakeOutput>();
  output->completeOnWrite = true;
  auto session = PlaybackSessionTestAccess::start(clip(), output);
  ASSERT_TRUE(session);
  ASSERT_TRUE(until([&] { return session->finished(); }));
  EXPECT_NE(output->thread, GetCurrentThreadId());
  EXPECT_TRUE(session->started());
  EXPECT_FALSE(session->failed());
  EXPECT_EQ(session->elapsed(), 1.0);
  EXPECT_EQ(output->resets.load(), 0u);
  EXPECT_EQ(output->unprepares.load(), 1u);
  EXPECT_EQ(output->closes.load(), 1u);
}

TEST(PlaybackSession, CancelsWithoutWaitingForResetAndRetainsSamples) {
  auto output = std::make_shared<FakeOutput>();
  output->holdReset = true;
  auto pcm = clip();
  std::weak_ptr<const wpv::audio::Pcm16Audio> samples = pcm;
  auto session = PlaybackSessionTestAccess::start(std::move(pcm), output);
  ASSERT_TRUE(session);
  ASSERT_TRUE(until([&] { return session->elapsed() == 0.5; }));
  EXPECT_TRUE(session->started());
  session->cancel();
  session->cancel();
  ASSERT_TRUE(until([&] { return output->resets.load() != 0; }));
  EXPECT_FALSE(session->finished());
  session.reset();
  EXPECT_FALSE(samples.expired());
  EXPECT_FALSE(wpv::shell::ComModuleCanUnload());
  output->holdReset = false;
  ASSERT_TRUE(until([] { return wpv::shell::ComModuleCanUnload(); }));
  EXPECT_TRUE(samples.expired());
  EXPECT_EQ(output->resets.load(), 1u);
  EXPECT_EQ(output->unprepares.load(), 1u);
  EXPECT_EQ(output->closes.load(), 1u);
}

TEST(PlaybackSession, BoundedOpenCancellationSkipsWriteAndReleasesSlots) {
  auto output = std::make_shared<FakeOutput>();
  auto second = std::make_shared<FakeOutput>();
  output->holdOpen = true;
  second->holdOpen = true;
  auto a = PlaybackSessionTestAccess::start(clip(), output);
  auto b = PlaybackSessionTestAccess::start(clip(), second);
  ASSERT_TRUE(a && b);
  ASSERT_TRUE(until([&] { return output->opens.load() != 0; }));
  EXPECT_FALSE(PlaybackSessionTestAccess::start(clip(), std::make_shared<FakeOutput>()));
  a->cancel();
  b->cancel();
  output->holdOpen = false;
  second->holdOpen = false;
  ASSERT_TRUE(until([&] { return a->finished() && b->finished(); }));
  EXPECT_FALSE(a->failed());
  EXPECT_FALSE(a->started());
  EXPECT_EQ(output->writes.load(), 0u);
  EXPECT_EQ(output->closes.load(), 1u);
  output->completeOnWrite = true;
  auto next = PlaybackSessionTestAccess::start(clip(), output);
  ASSERT_TRUE(next);
  EXPECT_TRUE(until([&] { return next->finished(); }));
}

TEST(PlaybackSession, DriverStillOwnsSamplesAfterUnprepareIsRefused) {
  auto output = std::make_shared<FakeOutput>();
  output->completeOnWrite = true;
  output->holdHeader = true;
  auto pcm = clip();
  std::weak_ptr<const wpv::audio::Pcm16Audio> retained = pcm;
  auto session = PlaybackSessionTestAccess::start(std::move(pcm), output);
  ASSERT_TRUE(session);
  ASSERT_TRUE(until([&] { return session->finished(); }));
  EXPECT_TRUE(session->failed());
  session.reset();
  EXPECT_FALSE(retained.expired());
  EXPECT_EQ(output->closes.load(), 0u);
  output->holdHeader = false;
  ASSERT_TRUE(until([] { return wpv::shell::ComModuleCanUnload(); }));
  EXPECT_TRUE(retained.expired());
  EXPECT_EQ(output->closes.load(), 1u);
}

TEST(PlaybackSession, DriverFailuresCleanUpOnlyAcquiredResources) {
  using Error = FakeOutput::Error;
  for (const auto error : {Error::open, Error::prepare, Error::write}) {
    auto output = std::make_shared<FakeOutput>();
    output->error = error;
    auto session = PlaybackSessionTestAccess::start(clip(), output);
    ASSERT_TRUE(session);
    ASSERT_TRUE(until([&] { return session->finished(); }));
    EXPECT_TRUE(session->failed());
    EXPECT_FALSE(session->started());
    EXPECT_EQ(output->unprepares.load(), error == Error::write ? 1u : 0u);
    EXPECT_EQ(output->closes.load(), error == Error::open ? 0u : 1u);
  }
}
} // namespace
