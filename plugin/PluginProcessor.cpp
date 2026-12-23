#include "PluginProcessor.h"

#include "PluginEditor.h"

using namespace feedarch;

namespace {
bool unitIs(const ParameterInfo& i, const char* unit) { return std::string_view(i.unit) == unit; }

// "line1.space.movement.rate" -> "L1 space movement rate"
juce::String displayName(const ParameterInfo& i) {
    juce::String s(parameterKey(i));
    if (i.line > 0) s = "L" + s.substring(4);
    return s.replaceCharacter('.', ' ');
}

constexpr char kMagic[4] = {'F', 'D', 'A', '1'};
} // namespace

juce::StringArray choiceNames(const ParameterInfo& i) {
    const juce::String key(i.name);
    if (key.endsWith("filter.type")) return {"Low-pass", "High-pass", "Band-pass", "Notch", "Comb", "Twin"};
    if (key == "saturation.type") return {"Soft", "Hard", "Asymmetric", "Fold", "Bits", "Shred"};
    if (key == "resonator.model") return {"String", "Bell", "Metal", "Glass"};
    if (key == "oversampling") return {"Off", "2x", "4x", "8x"};
    if (key == "memory.source") return {"Input", "Lines", "Both"};
    if (key == "memory.mode") return {"Loop", "Freeze", "Scatter"};
    if (key == "sculptor.mode") return {"Off", "Growth", "Decay", "Oscillation", "Chaotic"};
    if (key == "scene.select") return {"Knobs", "A", "B", "C", "D"};
    if (key == "scene.morph.to") return {"A", "B", "C", "D"};
    if (key == "lfo#.shape") return {"Sine", "Triangle", "Saw", "Square", "Steps", "Smooth"};
    if (key == "lfo#.division") return {"4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/4 T", "1/8 T", "1/4 dot"};
    if (key == "follower#.source") return {"Input", "Output"};
    if (key == "mod#.source") return {"None", "LFO 1", "LFO 2", "LFO 3", "LFO 4", "Follow 1", "Follow 2"};
    return {};
}

// ---- EngineParameter ----------------------------------------------------------------------------

EngineParameter::EngineParameter(std::size_t index)
    : AudioProcessorParameterWithID(juce::ParameterID{juce::String(parameterKey(kParameterInfo[index])), 1}, displayName(kParameterInfo[index])),
      index_(index), info_(kParameterInfo[index]),
      stepped_(unitIs(info_, "switch") || unitIs(info_, "choice") || unitIs(info_, "id")),
      choices_(choiceNames(info_)), value_(info_.def) {}

float EngineParameter::toHost(float v) const noexcept { return static_cast<float>(std::clamp(toNormal(info_, static_cast<double>(v)), 0.0, 1.0)); }

float EngineParameter::fromHost(float n) const noexcept {
    if (!std::isfinite(n)) return value();
    const float v = std::clamp(static_cast<float>(fromNormal(info_, static_cast<double>(n))), info_.min, info_.max);
    return stepped_ ? std::round(v) : v;
}

int EngineParameter::getNumSteps() const { return stepped_ ? static_cast<int>(info_.max - info_.min) + 1 : juce::AudioProcessor::getDefaultNumParameterSteps(); }
bool EngineParameter::isBoolean() const { return unitIs(info_, "switch"); }

// These have no place on an automation lane, and a stray one would undo the player's sound.
bool EngineParameter::isAutomatable() const { return !unitIs(info_, "id") && juce::String(info_.name) != "seed" && juce::String(info_.name) != "oversampling"; }

juce::String EngineParameter::format(float v) const {
    if (isBoolean()) return v >= 0.5f ? "On" : "Off";
    if (!choices_.isEmpty()) return choices_[juce::roundToInt(v)];
    if (stepped_) return juce::String(juce::roundToInt(v));
    const juce::String unit(info_.unit);
    const float size = std::abs(v);
    if (unit == "Hz" && size >= 1000.0f) return juce::String(v / 1000.0f, 2) + " kHz";
    if (unit == "ms" && size >= 1000.0f) return juce::String(v / 1000.0f, 2) + " s";
    const auto number = size >= 100.0f ? juce::String(juce::roundToInt(v)) : juce::String(v, size >= 10.0f || unit == "%" ? 1 : 2);
    return number + " " + (unit == "semitones" ? "st" : (unit == "cents" ? "ct" : (unit == "per s" ? "/s" : unit)));
}

juce::String EngineParameter::getText(float n, int maxLength) const {
    const auto s = format(fromHost(n));
    return maxLength > 0 ? s.substring(0, maxLength) : s;
}

float EngineParameter::getValueForText(const juce::String& text) const {
    const auto t = text.trim();
    if (isBoolean()) return t.equalsIgnoreCase("on") || t.getIntValue() > 0 ? 1.0f : 0.0f;
    if (const int i = choices_.indexOf(t, true); i >= 0) return toHost(static_cast<float>(i));
    float v = t.replaceCharacter(',', '.').getFloatValue();
    const juce::String unit(info_.unit);
    if (unit == "Hz" && t.containsIgnoreCase("k")) v *= 1000.0f;
    if (unit == "ms" && t.trimCharactersAtStart("-0123456789., ").trim() == "s") v *= 1000.0f;
    return toHost(std::clamp(v, info_.min, info_.max));
}

// ---- FeedarchProcessor: message thread ----------------------------------------------------------

FeedarchProcessor::FeedarchProcessor()
    : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo()).withOutput("Output", juce::AudioChannelSet::stereo())) {
    parameters_.reserve(kNumParams);
    for (std::size_t i = 0; i < kNumParams; ++i) {
        parameters_.push_back(new EngineParameter(i));
        addParameter(parameters_.back()); // takes ownership
    }
}

FeedarchProcessor::~FeedarchProcessor() {
    if (worker_.joinable()) worker_.join();
    cancelPendingUpdate();
}

ParameterValues FeedarchProcessor::currentValues() const noexcept {
    ParameterValues v{};
    for (std::size_t i = 0; i < kNumParams; ++i) v[i] = parameters_[i]->value();
    return v;
}

void FeedarchProcessor::applyValues(const ParameterValues& values) {
    std::vector<EngineParameter*> changed;
    bulk_.fetch_add(1);
    for (std::size_t i = 0; i < kNumParams; ++i) {
        if (parameters_[i]->value() == values[i]) continue;
        parameters_[i]->setExactly(values[i]);
        changed.push_back(parameters_[i]);
    }
    bulk_.fetch_add(1);
    // Only now the host, one by one: the sound already has everything.
    for (auto* p : changed) {
        p->beginChangeGesture();
        p->sendValueChangedMessageToListeners(p->getValue());
        p->endChangeGesture();
    }
}

ParameterValues FeedarchProcessor::audibleBase() const {
    auto v = currentValues();
    const auto select = static_cast<std::size_t>(controlParam(ControlParam::SceneSelect));
    const int scene = juce::roundToInt(v[select]) - 1;
    if (scene >= 0) {
        const std::lock_guard lock(sceneLock_);
        v = scenes_.load(scene, v);
        v[select] = 0.0f;
    }
    v[static_cast<std::size_t>(controlParam(ControlParam::SceneMorph))] = 0.0f;
    return v;
}

void FeedarchProcessor::addStep(const ParameterValues& before, const ParameterValues& after) {
    steps_.resize(steps_.empty() ? 0 : step_ + 1); // what was ahead is gone
    if (steps_.empty() || steps_.back() != before) steps_.push_back(before);
    steps_.push_back(after);
    if (steps_.size() > 32) steps_.erase(steps_.begin(), steps_.end() - 32);
    step_ = steps_.size() - 1;
}

bool FeedarchProcessor::canGo(int direction) const noexcept { return !steps_.empty() && (direction < 0 ? step_ > 0 : step_ + 1 < steps_.size()); }

void FeedarchProcessor::go(int direction) {
    if (!canGo(direction)) return;
    step_ = direction < 0 ? step_ - 1 : step_ + 1;
    applyValues(steps_[step_]);
}

bool FeedarchProcessor::randomize(RandomScope scope, double intensity) {
    if (busy_.exchange(true)) return false;
    if (worker_.joinable()) worker_.join();
    before_ = audibleBase();
    const auto seed = static_cast<std::uint32_t>(dice_.nextInt(juce::Range<int>(1, 0x7fffffff)));
    worker_ = std::thread([this, scope, intensity, seed] {
        if (!random_) {
            audition_ = std::make_unique<Audition>();
            random_ = std::make_unique<RandomizeEngine>(audition_->listener());
        }
        RandomOptions options;
        options.scope = scope;
        options.intensity = intensity;
        made_ = random_->generate(before_, options, {}, seed).values;
        triggerAsyncUpdate();
    });
    return true;
}

void FeedarchProcessor::handleAsyncUpdate() {
    if (worker_.joinable()) worker_.join();
    addStep(before_, made_);
    applyValues(made_);
    busy_ = false;
    if (onRandomDone) onRandomDone();
}

void FeedarchProcessor::mutateOnce(double amount) {
    if (busy_) return;
    const auto now = audibleBase();
    // Knobs turned since the last mutation are the player's wish, so they start a new origin.
    if (!mutated_ || *mutated_ != now) origin_ = now;
    MutationOptions options;
    options.amount = 0.2 + 0.6 * amount;
    options.depth = amount;
    const auto next = mutate(now, origin_, options, {}, static_cast<std::uint32_t>(dice_.nextInt(juce::Range<int>(1, 0x7fffffff))));
    addStep(now, next);
    applyValues(next);
    mutated_ = next;
}

bool FeedarchProcessor::sceneFilled(int scene) const {
    const std::lock_guard lock(sceneLock_);
    return scenes_.filled(scene);
}

void FeedarchProcessor::sendScenes() { engine_->setScenes(scenes_.bank()); }

void FeedarchProcessor::storeScene(int scene) {
    const auto v = audibleBase();
    const std::lock_guard lock(sceneLock_);
    scenes_.store(scene, v);
    sendScenes();
}

void FeedarchProcessor::clearScene(int scene) {
    const std::lock_guard lock(sceneLock_);
    scenes_.clear(scene);
    sendScenes();
}

void FeedarchProcessor::editScene(int scene) {
    auto v = currentValues();
    {
        const std::lock_guard lock(sceneLock_);
        v = scenes_.load(scene, v);
    }
    v[static_cast<std::size_t>(controlParam(ControlParam::SceneSelect))] = 0.0f;
    applyValues(v);
}

bool FeedarchProcessor::toggleRecording() {
    auto& capture = engine_->capture();
    if (capture.state() != SoundCaptureEngine::State::Idle) {
        capture.stop();
        return true;
    }
    const auto folder = juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("FEEDARCH");
    if (!folder.createDirectory()) return false;
    recording_ = folder.getNonexistentChildFile("FEEDARCH " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S"), ".wav");
#if JUCE_WINDOWS
    const std::filesystem::path path(recording_.getFullPathName().toWideCharPointer());
#else
    const std::filesystem::path path(recording_.getFullPathName().toStdString());
#endif
    return capture.start(path, CaptureFormat::Pcm24);
}

// ---- state --------------------------------------------------------------------------------------
// "FDA1", length of the XML, the XML, then the held sound if the player wants it saved.

namespace {
void write(juce::XmlElement& xml, const ParameterValues& v, bool sceneOnly) {
    for (std::size_t i = 0; i < kNumParams; ++i) {
        if (sceneOnly && !belongsToScene(i)) continue;
        auto* p = xml.createNewChildElement("P");
        p->setAttribute("k", juce::String(parameterKey(kParameterInfo[i])));
        p->setAttribute("v", static_cast<double>(v[i]));
    }
}
// Unknown names are skipped and missing ones keep their default, so old projects still open.
ParameterValues read(const juce::XmlElement& xml) {
    std::unordered_map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < kNumParams; ++i) index[parameterKey(kParameterInfo[i])] = i;
    auto v = defaultValues();
    for (const auto* p : xml.getChildWithTagNameIterator("P")) {
        const auto it = index.find(p->getStringAttribute("k").toStdString());
        const auto x = static_cast<float>(p->getDoubleAttribute("v", std::numeric_limits<double>::quiet_NaN()));
        if (it != index.end() && std::isfinite(x)) v[it->second] = std::clamp(x, kParameterInfo[it->second].min, kParameterInfo[it->second].max);
    }
    return v;
}
} // namespace

void FeedarchProcessor::getStateInformation(juce::MemoryBlock& out) {
    juce::XmlElement xml("FEEDARCH");
    xml.setAttribute("format", 1);
    xml.setAttribute("saveSound", saveSoundWithProject.load());
    write(xml, currentValues(), false);
    {
        const std::lock_guard lock(sceneLock_);
        for (int s = 0; s < kNumScenes; ++s)
            if (scenes_.filled(s)) {
                auto* scene = xml.createNewChildElement("SCENE");
                scene->setAttribute("n", s);
                write(*scene, scenes_.bank().values[static_cast<std::size_t>(s)], true);
            }
    }
    const auto text = xml.toString(juce::XmlElement::TextFormat().singleLine());
    out.reset();
    juce::MemoryOutputStream stream(out, false);
    stream.write(kMagic, 4);
    stream.writeInt(static_cast<int>(text.getNumBytesAsUTF8()));
    stream.write(text.toRawUTF8(), text.getNumBytesAsUTF8());
    if (saveSoundWithProject) {
        const juce::ScopedLock lock(getCallbackLock()); // the sound pauses for a moment
        if (!waitingSound_.empty() && !soundStarted_) stream.write(waitingSound_.data(), waitingSound_.size());
        else if (prepared_) {
            const auto sound = engine_->saveSound();
            stream.write(sound.data(), sound.size());
        }
    }
}

void FeedarchProcessor::setStateInformation(const void* data, int size) {
    if (size < 8 || std::memcmp(data, kMagic, 4) != 0) return;
    const auto* bytes = static_cast<const char*>(data);
    const auto length = static_cast<std::int64_t>(juce::ByteOrder::littleEndianInt(bytes + 4));
    if (length > size - 8) return;
    const auto xml = juce::parseXML(juce::String::fromUTF8(bytes + 8, static_cast<int>(length)));
    if (!xml || !xml->hasTagName("FEEDARCH")) return;

    {
        const std::lock_guard lock(sceneLock_);
        scenes_ = {};
        for (const auto* scene : xml->getChildWithTagNameIterator("SCENE"))
            if (const int n = scene->getIntAttribute("n", -1); n >= 0 && n < kNumScenes) scenes_.store(n, read(*scene));
        sendScenes();
    }
    saveSoundWithProject = xml->getBoolAttribute("saveSound");
    applyValues(read(*xml));
    steps_.clear();
    step_ = 0;
    mutated_.reset();

    const juce::ScopedLock lock(getCallbackLock());
    waitingSound_.assign(bytes + 8 + length, bytes + size);
    soundStarted_ = false;
    if (prepared_ && !waitingSound_.empty()) {
        syncParameters();
        engine_->restoreSound(waitingSound_);
    }
}

// ---- audio --------------------------------------------------------------------------------------

bool FeedarchProcessor::isBusesLayoutSupported(const BusesLayout& layout) const {
    const auto in = layout.getMainInputChannelSet(), out = layout.getMainOutputChannelSet();
    const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
    return (out == stereo && (in == stereo || in == mono)) || (out == mono && in == mono);
}

void FeedarchProcessor::prepareToPlay(double sampleRate, int) {
    const juce::ScopedLock lock(getCallbackLock());
    prepared_ = engine_->prepare(sampleRate);
    setLatencySamples(prepared_ ? engine_->latencySamples() : 0);
    dryDelay_.setSize(2, std::max(1, getLatencySamples()));
    dryDelay_.clear();
    dryAt_ = 0;
    syncParameters();
    if (prepared_ && !waitingSound_.empty() && !soundStarted_) engine_->restoreSound(waitingSound_);
}

void FeedarchProcessor::syncParameters() noexcept {
    const unsigned before = bulk_.load(std::memory_order_acquire);
    if (before % 2 != 0) return; // a whole configuration is just being written: next block
    ParameterValues now;
    for (std::size_t i = 0; i < kNumParams; ++i) now[i] = parameters_[i]->value();
    std::atomic_thread_fence(std::memory_order_acquire);
    if (bulk_.load(std::memory_order_relaxed) != before) return;
    if (now == sent_) return;
    sent_ = now;
    engine_->parameters().setAll(now);
}

void FeedarchProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    const int n = buffer.getNumSamples(), outs = getTotalNumOutputChannels(), ins = getTotalNumInputChannels();
    if (n == 0 || outs == 0) return;
    soundStarted_ = true;
    syncParameters();
    Transport t;
    if (auto* head = getPlayHead())
        if (const auto p = head->getPosition()) {
            t.playing = p->getIsPlaying();
            t.seconds = p->getTimeInSeconds().orFallback(0.0);
            t.bpm = p->getBpm().orFallback(120.0);
            t.beats = p->getPpqPosition().orFallback(t.seconds * t.bpm / 60.0);
        }
    engine_->setTransport(t);

    // The delayed dry signal, so that bypass has the same latency.
    const int length = dryDelay_.getNumSamples();
    for (int c = 0; c < 2 && ins > 0; ++c) {
        const float* x = buffer.getReadPointer(std::min(c, ins - 1));
        float* d = dryDelay_.getWritePointer(c);
        for (int i = std::max(0, n - length); i < n; ++i) d[(dryAt_ + i) % length] = x[i];
    }
    dryAt_ = (dryAt_ + n) % length;
    engine_->process(buffer.getArrayOfReadPointers(), ins, buffer.getArrayOfWritePointers(), outs, n);
}

void FeedarchProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    const int n = buffer.getNumSamples(), outs = getTotalNumOutputChannels(), ins = getTotalNumInputChannels();
    if (ins == 0) return buffer.clear();
    const int length = dryDelay_.getNumSamples();
    if (outs > 1 && ins == 1) buffer.copyFrom(1, 0, buffer, 0, 0, n);
    for (int c = 0; c < 2; ++c) {
        float* d = dryDelay_.getWritePointer(c);
        if (c >= outs) break;
        float* x = buffer.getWritePointer(c);
        for (int i = 0, at = dryAt_; i < n; ++i, at = (at + 1) % length) std::swap(x[i], d[at]);
    }
    dryAt_ = (dryAt_ + n) % length;
}

juce::AudioProcessorEditor* FeedarchProcessor::createEditor() { return new FeedarchEditor(*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new FeedarchProcessor(); }
