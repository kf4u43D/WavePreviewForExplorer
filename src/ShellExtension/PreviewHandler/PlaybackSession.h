#pragma once
#include "Decoders/WavDecoder.h"
#include <atomic>
#include <memory>
#include <windows.h>
#include <mmsystem.h>

namespace wpv::shell {
// The UI only signals cancellation and observes progress. All driver calls
// and the lifetime of the submitted PCM buffer belong to the pool callback.
class PlaybackSession final {
public:
  static std::shared_ptr<PlaybackSession> Start(std::shared_ptr<const audio::Pcm16Audio> pcm) noexcept;
  ~PlaybackSession();
  void cancel() noexcept { SetEvent(cancelled_); }
  bool finished() const noexcept { return finished_.load(); }
  bool failed() const noexcept { return failed_.load(); }
  bool started() const noexcept { return started_.load(); }
  double elapsed() const noexcept { return elapsed_.load(); }

private:
  friend struct PlaybackSessionTestAccess;
  struct Output {
    virtual ~Output() = default;
    virtual MMRESULT open(const WAVEFORMATEX& format, HANDLE completion) noexcept = 0;
    virtual MMRESULT prepare(WAVEHDR& header) noexcept = 0;
    virtual MMRESULT write(WAVEHDR& header) noexcept = 0;
    virtual MMRESULT position(MMTIME& time) noexcept = 0;
    virtual MMRESULT reset() noexcept = 0;
    virtual MMRESULT unprepare(WAVEHDR& header) noexcept = 0;
    virtual MMRESULT close() noexcept = 0;
  };
  struct WinOutput;
  struct Request;
  PlaybackSession() noexcept = default;
  static std::shared_ptr<PlaybackSession> submit(std::shared_ptr<const audio::Pcm16Audio> pcm,
                                                 std::shared_ptr<Output> output) noexcept;
  static void CALLBACK run(PTP_CALLBACK_INSTANCE callback, void* context) noexcept;
  void play(const audio::Pcm16Audio& pcm, Output& output) noexcept;

  HANDLE cancelled_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::atomic<bool> started_{false}, finished_{false}, failed_{false};
  std::atomic<double> elapsed_{0};
};
} // namespace wpv::shell
