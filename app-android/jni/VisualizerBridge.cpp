// The visualisers as the desktop panes compute them (app-gtk/src/Visualizers.cpp):
// a TapCursor paced by the frames' own clock, SpectrumAnalyzer over the mono
// lane in note bands, and the oscilloscope's trace started where the core's
// trigger finds it. Kotlin asks for a frame from withFrameNanos and draws it;
// nothing runs while nothing is drawn.
//
// Main thread only, like the rest of the bridge. The tap is read, never
// written, so the output callback is untouched.

#include "VisualizerBridge.hpp"
#include "BridgeAccess.hpp"
#include "PlaybackController.hpp"
#include "Session.hpp"

#include "xpcog/core/Settings.hpp"
#include "xpcog/core/audio/AudioTap.hpp"
#include "xpcog/core/audio/Oscilloscope.hpp"
#include "xpcog/core/audio/SpectrumAnalyzer.hpp"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <span>
#include <vector>

namespace xpcog::android {
namespace {

using Clock = std::chrono::steady_clock;

/// One display's reading of the tap: its own cursor and clock.
struct Reader {
    TapCursor         cursor;
    double            rate = 0.0;
    Clock::time_point last{};
    bool              started = false;

    /// Seconds since the last frame, after following a change of rate.
    double advance(double sampleRate) {
        if (sampleRate != rate) {
            rate = sampleRate;
            cursor.setSampleRate(sampleRate);
        }
        const Clock::time_point now = Clock::now();
        const double elapsed = started ? std::chrono::duration<double>(now - last).count() : 0.0;
        last    = now;
        started = true;
        return elapsed;
    }

    void reset() {
        cursor.reset();
        started = false;
    }
};

struct Spectrum {
    Reader             reader;
    SpectrumAnalyzer   analyzer;
    std::vector<float> window = std::vector<float>(SpectrumAnalyzer::kWindowFrames, 0.0F);
    double             preparedRate = 0.0;
};

struct Scope {
    Reader             reader;
    std::vector<float> samples;
};

Spectrum& spectrum() {
    static Spectrum state;
    return state;
}

Scope& scope() {
    static Scope state;
    return state;
}

double playingRate(app::Session& session) { return session.playback().sampleRate(); }

/// Fills `bands` and `peaks` with the spectrum's levels, 0 to 1, and returns
/// how many there are. When the tap has nothing new the last frame's levels
/// are given again, so the bars hold rather than drop.
jint nativeSpectrum(JNIEnv* env, jclass, jfloatArray bands, jfloatArray peaks) {
    app::Session* session = bridgeSession();
    if (session == nullptr) {
        return 0;
    }
    Spectrum&    state = spectrum();
    const double rate  = playingRate(*session);
    if (rate <= 0.0) {
        return 0;
    }
    if (rate != state.preparedRate) {
        state.preparedRate = rate;
        state.analyzer.prepare(rate);
    }
    if (const Settings* settings = bridgeSettings()) {
        state.analyzer.setFloorDb(settings->SpectrumFloorDb());
    }
    const double elapsed = state.reader.advance(rate);
    if (state.reader.cursor.read(session->playback().tap(), elapsed, state.window.data(),
                                 state.window.size(), TapLane::Mono)) {
        state.analyzer.analyze(state.window.data(), state.window.size());
    }
    const std::vector<float>& levels = state.analyzer.bands();
    const std::vector<float>& tops   = state.analyzer.peaks();
    const jsize count = std::min<jsize>(static_cast<jsize>(levels.size()), env->GetArrayLength(bands));
    env->SetFloatArrayRegion(bands, 0, count, levels.data());
    const jsize peakCount = std::min<jsize>({count, static_cast<jsize>(tops.size()), env->GetArrayLength(peaks)});
    env->SetFloatArrayRegion(peaks, 0, peakCount, tops.data());
    return count;
}

/// Fills `out` with the oscilloscope's trace, -1 to 1, over the desktop's
/// window and with its trigger; returns how many samples, 0 for no new frame.
jint nativeScope(JNIEnv* env, jclass, jfloatArray out) {
    app::Session* session = bridgeSession();
    const Settings* settings = bridgeSettings();
    if (session == nullptr || settings == nullptr) {
        return 0;
    }
    Scope&       state = scope();
    const double rate  = playingRate(*session);
    if (rate <= 0.0) {
        return 0;
    }
    const auto window = static_cast<std::size_t>(
        std::lround(rate * std::clamp(settings->ScopeWindowMs(), 5, 200) / 1000.0));
    // Two windows: the trigger looks in the older for where the newer starts.
    const std::size_t fetch = std::min(2 * window, session->playback().tap().capacity() / 2);
    const std::size_t shown = std::min(window, fetch / 2);
    if (shown < 2) {
        return 0;
    }
    state.samples.resize(fetch);
    const double elapsed = state.reader.advance(rate);
    if (!state.reader.cursor.read(session->playback().tap(), elapsed, state.samples.data(), fetch,
                                  TapLane::Mono)) {
        return 0;
    }
    const std::size_t start = settings->ScopeTrigger()
                                  ? triggerOffset(std::span<const float>{state.samples}, shown)
                                  : fetch - shown;
    const jsize count = std::min<jsize>(static_cast<jsize>(shown), env->GetArrayLength(out));
    env->SetFloatArrayRegion(out, 0, count, state.samples.data() + start);
    return count;
}

/// For a stop, a seek, or the display coming back into view: the next frame
/// starts from the head again, and the bars from nothing.
void nativeReset(JNIEnv*, jclass) {
    spectrum().reader.reset();
    spectrum().analyzer.reset();
    scope().reader.reset();
}

const JNINativeMethod kMethods[] = {
    {"spectrum", "([F[F)I", reinterpret_cast<void*>(nativeSpectrum)},
    {"scope", "([F)I", reinterpret_cast<void*>(nativeScope)},
    {"reset", "()V", reinterpret_cast<void*>(nativeReset)},
};

}  // namespace

bool registerVisualizer(JNIEnv* env) {
    jclass found = env->FindClass("co/losno/xpcog/engine/NativeVisualizer");
    if (found == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, "XPCog", "NativeVisualizer is missing");
        return false;
    }
    const bool ok =
        env->RegisterNatives(found, kMethods, sizeof kMethods / sizeof kMethods[0]) == JNI_OK;
    env->DeleteLocalRef(found);
    return ok;
}

}  // namespace xpcog::android
