#include "feedarch/SoundCaptureEngine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace feedarch {

namespace {
int bytesPerSample(CaptureFormat f) noexcept { return f == CaptureFormat::Pcm16 ? 2 : (f == CaptureFormat::Pcm24 ? 3 : 4); }
} // namespace

void SoundCaptureEngine::prepare(double sampleRate) {
    stop();
    sampleRate_ = sampleRate;
    frames_ = static_cast<std::uint64_t>(4.0 * sampleRate);
    ring_.assign(static_cast<std::size_t>(2 * frames_), 0.0f);
    fadeStep_ = 1.0 / (0.005 * sampleRate);
    head_ = tail_ = 0;
}

bool SoundCaptureEngine::start(const std::filesystem::path& file, CaptureFormat format, CaptureSource source) {
    stop();
    error_.clear();
    if (frames_ == 0) {
        error_ = "The audio engine is not running yet.";
        return false;
    }
    path_ = file;
    format_ = format;
    source_ = source;
    part_ = 1;
    lost_ = written_ = 0;
    failed_ = quit_ = false;
    limit_ = framesPerFile_ > 0 ? framesPerFile_ : (0xFFFFFFFFull - 4096) / static_cast<std::uint64_t>(2 * bytesPerSample(format));
    if (!open(path_)) {
        error_ = "Cannot create " + path_.string();
        return false;
    }
    head_ = tail_ = 0;
    state_ = State::Recording;
    writer_ = std::thread([this] { run(); });
    listening_ = true;
    return true;
}

void SoundCaptureEngine::pause() noexcept {
    if (state_ == State::Recording) state_ = State::Paused; // push() fades out and then stops
}

void SoundCaptureEngine::resume() noexcept {
    if (state_ == State::Paused) state_ = State::Recording;
}

void SoundCaptureEngine::stop() {
    if (!writer_.joinable()) return;
    listening_ = false;
    while (pushing_) std::this_thread::yield(); // at most the few microseconds of one push()
    quit_ = true;
    writer_.join();
    state_ = State::Idle;
    if (failed_) error_ = "The disk did not accept all audio.";
}

void SoundCaptureEngine::push(const float* l, const float* r, int n) noexcept {
    pushing_ = true;
    if (listening_) {
        const bool paused = state_.load(std::memory_order_relaxed) == State::Paused;
        std::uint64_t head = head_.load(std::memory_order_relaxed);
        const std::uint64_t room = frames_ - (head - tail_.load(std::memory_order_acquire));
        std::uint64_t used = 0, missed = 0;
        if (head == 0) fade_ = paused ? 0.0 : 1.0;
        for (int i = 0; i < n; ++i) {
            // Short fades around a pause, or the two ends would meet with a click.
            fade_ = paused ? std::max(0.0, fade_ - fadeStep_) : std::min(1.0, fade_ + fadeStep_);
            if (fade_ <= 0.0) continue;
            if (used == room) {
                ++missed;
                continue;
            }
            const auto at = static_cast<std::size_t>(2 * (head % frames_));
            ring_[at] = fade_ >= 1.0 ? l[i] : static_cast<float>(fade_ * static_cast<double>(l[i]));
            ring_[at + 1] = fade_ >= 1.0 ? r[i] : static_cast<float>(fade_ * static_cast<double>(r[i]));
            ++head;
            ++used;
        }
        head_.store(head, std::memory_order_release);
        if (missed > 0) lost_.fetch_add(missed, std::memory_order_relaxed);
    }
    pushing_ = false;
}

// ---- writer thread ------------------------------------------------------------------------------

bool SoundCaptureEngine::open(const std::filesystem::path& file) {
    file_.open(file, std::ios::binary | std::ios::trunc);
    inFile_ = 0;
    if (!file_) return false;
    writeHeader();
    return static_cast<bool>(file_);
}

void SoundCaptureEngine::writeHeader() {
    const auto width = static_cast<std::uint32_t>(bytesPerSample(format_));
    const auto rate = static_cast<std::uint32_t>(std::lround(sampleRate_));
    const auto size = static_cast<std::uint32_t>(inFile_ * 2 * width);
    char h[44];
    const auto put = [&h](std::size_t at, std::uint32_t v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) h[at + i] = static_cast<char>(static_cast<unsigned char>(v >> (8 * i)));
    };
    std::memcpy(h, "RIFF", 4);
    put(4, 36 + size, 4);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put(16, 16, 4);
    put(20, format_ == CaptureFormat::Float32 ? 3 : 1, 2);
    put(22, 2, 2);
    put(24, rate, 4);
    put(28, rate * 2 * width, 4);
    put(32, 2 * width, 2);
    put(34, 8 * width, 2);
    std::memcpy(h + 36, "data", 4);
    put(40, size, 4);
    file_.seekp(0);
    file_.write(h, 44);
    file_.seekp(0, std::ios::end);
}

void SoundCaptureEngine::finishFile() {
    writeHeader();
    file_.close();
    if (file_.fail()) failed_ = true;
}

bool SoundCaptureEngine::drain() {
    std::uint64_t tail = tail_.load(std::memory_order_relaxed);
    const std::uint64_t head = head_.load(std::memory_order_acquire);
    if (tail == head) return false;
    const std::uint64_t count = std::min({head - tail, std::uint64_t{16384}, limit_ - inFile_});
    const auto width = static_cast<std::size_t>(bytesPerSample(format_));
    bytes_.resize(static_cast<std::size_t>(2 * count) * width);
    char* out = bytes_.data();
    for (std::uint64_t i = 0; i < 2 * count; ++i) {
        const float x = ring_[static_cast<std::size_t>((2 * tail + i) % (2 * frames_))];
        if (format_ == CaptureFormat::Float32) {
            std::memcpy(out, &x, 4);
        } else {
            const double full = format_ == CaptureFormat::Pcm16 ? 32767.0 : 8388607.0;
            const auto v = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(std::clamp(static_cast<double>(x), -1.0, 1.0) * full)));
            for (std::size_t k = 0; k < width; ++k) out[k] = static_cast<char>(static_cast<unsigned char>(v >> (8 * k)));
        }
        out += width;
    }
    tail += count;
    tail_.store(tail, std::memory_order_release);
    if (!failed_) {
        file_.write(bytes_.data(), static_cast<std::streamsize>(bytes_.size()));
        if (!file_) failed_ = true;
        else {
            inFile_ += count;
            written_ += count;
        }
    }
    if (inFile_ == limit_ && !failed_) {
        finishFile();
        ++part_;
        auto next = path_;
        next.replace_filename(path_.stem().string() + "-" + std::to_string(part_) + path_.extension().string());
        if (!open(next)) failed_ = true;
    }
    return true;
}

void SoundCaptureEngine::run() {
    int sinceHeader = 0;
    for (;;) {
        const bool last = quit_; // read before draining, so that nothing pushed earlier is missed
        if (writerDelayMs_ > 0 && !last) std::this_thread::sleep_for(std::chrono::milliseconds(writerDelayMs_));
        while (drain()) {}
        if (last) break;
        if (++sinceHeader >= 100) { // every few seconds the file on disk is complete up to here
            sinceHeader = 0;
            if (!failed_) {
                writeHeader();
                file_.flush();
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (file_.is_open()) finishFile();
}

} // namespace feedarch
