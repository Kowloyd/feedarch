#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace feedarch {

enum class CaptureFormat { Pcm16, Pcm24, Float32 };
enum class CaptureSource { Output, LinesOnly }; // what is heard, or the lines without the dry signal

// Records the plugin's own sound to a WAV file.
//
// The audio thread only copies samples into a four-second ring buffer; a separate thread writes
// the file. If the disk cannot keep up, samples are lost and counted, but the sound never waits.
class SoundCaptureEngine {
public:
    enum class State { Idle, Recording, Paused };

    SoundCaptureEngine() = default;
    ~SoundCaptureEngine() { stop(); }
    SoundCaptureEngine(const SoundCaptureEngine&) = delete;
    SoundCaptureEngine& operator=(const SoundCaptureEngine&) = delete;

    void prepare(double sampleRate); // ends a running recording; not while audio is running

    // Message thread. start() returns false and sets error() if the file cannot be created. Files
    // that reach the 4 GB limit of WAV continue in "name-2.wav", "name-3.wav" and so on.
    bool start(const std::filesystem::path& file, CaptureFormat format, CaptureSource source = CaptureSource::Output);
    void pause() noexcept;
    void resume() noexcept;
    void stop(); // returns when the file is complete

    State state() const noexcept { return state_.load(); }
    double secondsRecorded() const noexcept { return static_cast<double>(written_.load()) / sampleRate_; }
    std::uint64_t samplesLost() const noexcept { return lost_.load(); }
    bool failed() const noexcept { return failed_.load(); } // the disk refused to take more
    const std::string& error() const noexcept { return error_; }

    // Audio thread.
    bool wants(CaptureSource source) const noexcept { return listening_.load(std::memory_order_acquire) && source == source_; }
    void push(const float* l, const float* r, int n) noexcept;

    // For tests: frames after which a new file is started, and a pause before every write.
    void setLimits(std::uint64_t framesPerFile, int writerDelayMs) noexcept {
        framesPerFile_ = framesPerFile;
        writerDelayMs_ = writerDelayMs;
    }

private:
    bool open(const std::filesystem::path& file);
    void finishFile();
    void writeHeader();
    void run();
    bool drain();

    double sampleRate_ = 48000.0;
    std::vector<float> ring_;             // interleaved
    std::uint64_t frames_ = 0;            // size of the ring
    std::atomic<std::uint64_t> head_{0}, tail_{0};
    std::atomic<State> state_{State::Idle};
    std::atomic<bool> listening_{false};  // the audio thread should deliver
    std::atomic<bool> pushing_{false};
    std::atomic<std::uint64_t> lost_{0}, written_{0};
    std::atomic<bool> failed_{false}, quit_{false};
    double fade_ = 0.0;                   // audio thread: 0 paused, 1 recording
    double fadeStep_ = 1.0;

    CaptureSource source_ = CaptureSource::Output;
    CaptureFormat format_ = CaptureFormat::Pcm24;
    std::filesystem::path path_;
    int part_ = 1;
    std::ofstream file_;
    std::uint64_t inFile_ = 0, framesPerFile_ = 0, limit_ = 0;
    int writerDelayMs_ = 0;
    std::vector<char> bytes_;
    std::thread writer_;
    std::string error_;
};

} // namespace feedarch
