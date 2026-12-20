#include "PlaybackSession.h"
#include "ComModule.h"
#include <algorithm>
#include <chrono>
#include <limits>
#include <semaphore>
#include <utility>

namespace wpv::shell {
namespace {
// Reserve before scheduling so repeated starts cannot queue unbounded PCM
// buffers, even when a broken driver never returns from open or reset.
std::counting_semaphore<2> playbackSlots(2);
}

struct PlaybackSession::WinOutput final : Output {
  HWAVEOUT device = nullptr;
  MMRESULT open(const WAVEFORMATEX& format, HANDLE completion) noexcept override {
    return waveOutOpen(&device, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(completion), 0, CALLBACK_EVENT);
  }
  MMRESULT prepare(WAVEHDR& header) noexcept override { return waveOutPrepareHeader(device, &header, sizeof(header)); }
  MMRESULT write(WAVEHDR& header) noexcept override { return waveOutWrite(device, &header, sizeof(header)); }
  MMRESULT position(MMTIME& time) noexcept override { return waveOutGetPosition(device, &time, sizeof(time)); }
  MMRESULT reset() noexcept override { return waveOutReset(device); }
  MMRESULT unprepare(WAVEHDR& header) noexcept override { return waveOutUnprepareHeader(device, &header, sizeof(header)); }
  MMRESULT close() noexcept override { return waveOutClose(device); }
};

struct PlaybackSession::Request {
  std::shared_ptr<PlaybackSession> session;
  std::shared_ptr<const audio::Pcm16Audio> pcm;
  std::shared_ptr<Output> output;
  HMODULE module = nullptr;
};

PlaybackSession::~PlaybackSession() {
  if (cancelled_) CloseHandle(cancelled_);
}

std::shared_ptr<PlaybackSession> PlaybackSession::Start(std::shared_ptr<const audio::Pcm16Audio> pcm) noexcept {
  try { return submit(std::move(pcm), std::make_shared<WinOutput>()); }
  catch (...) { return {}; }
}

std::shared_ptr<PlaybackSession> PlaybackSession::submit(std::shared_ptr<const audio::Pcm16Audio> pcm,
                                                         std::shared_ptr<Output> output) noexcept {
  if (!pcm || !output || !pcm->sampleRate || !pcm->channels || pcm->channels > 2 ||
      pcm->samples.empty() || pcm->samples.size() > 256u * 1024 * 1024 ||
      pcm->samples.size() % (2 * pcm->channels) ||
      pcm->sampleRate > std::numeric_limits<DWORD>::max() / (2 * pcm->channels)) return {};
  try {
    auto session = std::shared_ptr<PlaybackSession>(new PlaybackSession);
    if (!session->cancelled_) return {};
    auto request = std::make_unique<Request>();
    request->session = session;
    request->pcm = std::move(pcm);
    request->output = std::move(output);
    if (!playbackSlots.try_acquire()) return {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&run), &request->module)) {
      playbackSlots.release();
      return {};
    }
    ComModuleLock();
    auto* context = request.release();
    if (!TrySubmitThreadpoolCallback(run, context, nullptr)) {
      request.reset(context);
      ComModuleUnlock();
      FreeLibrary(request->module);
      playbackSlots.release();
      return {};
    }
    return session;
  } catch (...) { return {}; }
}

void CALLBACK PlaybackSession::run(PTP_CALLBACK_INSTANCE callback, void* context) noexcept {
  std::unique_ptr<Request> request(static_cast<Request*>(context));
  FreeLibraryWhenCallbackReturns(callback, request->module);
  CallbackMayRunLong(callback);
  auto& session = *request->session;
  session.play(*request->pcm, *request->output);
  request->pcm.reset();
  request->output.reset();
  playbackSlots.release();
  session.finished_ = true;
  request.reset();
  ComModuleUnlock();
}

void PlaybackSession::play(const audio::Pcm16Audio& pcm, Output& output) noexcept {
  const auto cancelled = [&] { return WaitForSingleObject(cancelled_, 0) != WAIT_TIMEOUT; };
  if (cancelled()) return;
  WAVEFORMATEX format{};
  format.wFormatTag = WAVE_FORMAT_PCM;
  format.nChannels = static_cast<WORD>(pcm.channels);
  format.nSamplesPerSec = pcm.sampleRate;
  format.wBitsPerSample = 16;
  format.nBlockAlign = static_cast<WORD>(2 * pcm.channels);
  format.nAvgBytesPerSec = pcm.sampleRate * format.nBlockAlign;
  const auto duration = static_cast<double>(pcm.samples.size()) / format.nAvgBytesPerSec;
  const HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!done) { failed_ = true; return; }
  if (output.open(format, done) != MMSYSERR_NOERROR) {
    failed_ = !cancelled();
    CloseHandle(done);
    return;
  }

  WAVEHDR header{};
  // WinMM declares a writable pointer even for output-only playback.
  header.lpData = reinterpret_cast<LPSTR>(const_cast<unsigned char*>(pcm.samples.data()));
  header.dwBufferLength = static_cast<DWORD>(pcm.samples.size());
  const bool prepared = !cancelled() && output.prepare(header) == MMSYSERR_NOERROR;
  if (!cancelled()) {
    ResetEvent(done); // Discard the driver's open notification.
    if (!prepared || output.write(header) != MMSYSERR_NOERROR) failed_ = true;
    else started_ = true;
  }
  if (started_) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    const HANDLE signals[] = {cancelled_, done};
    for (;;) {
      const auto wait = WaitForMultipleObjects(2, signals, FALSE, 50);
      if (wait == WAIT_OBJECT_0) break;
      if (wait == WAIT_OBJECT_0 + 1 && (header.dwFlags & WHDR_DONE)) {
        elapsed_ = duration;
        break;
      }
      const auto seconds = std::chrono::duration<double>(Clock::now() - start).count();
      if (wait == WAIT_FAILED || seconds > duration + 2.0) { failed_ = true; break; }
      MMTIME position{};
      position.wType = TIME_SAMPLES;
      auto current = seconds;
      if (output.position(position) == MMSYSERR_NOERROR) {
        switch (position.wType) {
        case TIME_SAMPLES: current = static_cast<double>(position.u.sample) / pcm.sampleRate; break;
        case TIME_BYTES: current = static_cast<double>(position.u.cb) / format.nAvgBytesPerSec; break;
        case TIME_MS: current = position.u.ms / 1000.0; break;
        }
      }
      elapsed_ = std::clamp(current, elapsed_.load(), duration);
    }
    if ((cancelled() || failed_) && output.reset() != MMSYSERR_NOERROR) failed_ = true;
  }
  if (prepared) {
    auto result = output.unprepare(header);
    // Keep both the header and its PCM alive until the driver relinquishes
    // ownership. Only this bounded worker can be held by a broken driver.
    while (result == WAVERR_STILLPLAYING) {
      failed_ = true;
      finished_ = true;
      WaitForSingleObject(done, 250);
      result = output.unprepare(header);
    }
    if (result != MMSYSERR_NOERROR) failed_ = true;
  }
  if (output.close() != MMSYSERR_NOERROR) failed_ = true;
  CloseHandle(done);
}
} // namespace wpv::shell
