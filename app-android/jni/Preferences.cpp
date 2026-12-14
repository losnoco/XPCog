// Preferences on Android: the settings, the equaliser, the ListenBrainz account
// and the lyrics view, for the Compose screens in co.losno.xpcog.ui.
//
// Generic on purpose. The desktop players each draw their own rows, but what a
// row *does* is the same everywhere: write the stored value, then tell the
// Session which key changed so it can act on it (Session::settingChanged and
// uicore/src/SettingEffect.hpp). So this is get, set and describe by key, with
// the closed lists from SettingChoices.hpp and the translations from the same
// catalogues, rather than a native method per row.
//
// Everything here is called on the main thread, which is the thread the
// Session lives on.

#include "Preferences.hpp"
#include "BridgeAccess.hpp"
#include "JniSupport.hpp"
#include "ListenBrainzAccount.hpp"
#include "LyricsText.hpp"
#include "Session.hpp"
#include "SettingChoices.hpp"
#include "Credits.hpp"
#include "Translations.hpp"

#include "xpcog/core/Settings.hpp"
#include "xpcog/core/audio/Equalizer.hpp"
#include "xpcog/core/audio/EqualizerPresets.hpp"
#include "xpcog/core/scrobble/Scrobbler.hpp"
#include "xpcog/platform/SecretStore.hpp"

#include <android/log.h>

#include <cctype>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace xpcog::android {
namespace {

jobjectArray toArray(JNIEnv* env, const std::vector<std::string>& values) {
    jclass       stringClass = env->FindClass("java/lang/String");
    jobjectArray out = env->NewObjectArray(static_cast<jsize>(values.size()), stringClass, nullptr);
    for (std::size_t i = 0; i < values.size(); ++i) {
        jstring item = toJString(env, values[i]);
        env->SetObjectArrayElement(out, static_cast<jsize>(i), item);
        env->DeleteLocalRef(item);
    }
    env->DeleteLocalRef(stringClass);
    return out;
}

jdoubleArray toArray(JNIEnv* env, const std::vector<double>& values) {
    jdoubleArray out = env->NewDoubleArray(static_cast<jsize>(values.size()));
    env->SetDoubleArrayRegion(out, 0, static_cast<jsize>(values.size()), values.data());
    return out;
}

/// Stores `value` under `key` and has the Session act on it, then writes the
/// file: Android may end the process at any moment behind the screen, and a
/// preference that only reached memory is a preference lost.
void store(const std::string& key, const std::string& value) {
    Settings*     settings = bridgeSettings();
    app::Session* session  = bridgeSession();
    if (settings == nullptr || session == nullptr) {
        return;
    }
    settings->setRawValue(key, value);
    session->settingChanged(key);
    settings->sync();
}

// --- settings ---------------------------------------------------------------

jstring nativeGet(JNIEnv* env, jclass, jstring key) {
    Settings* settings = bridgeSettings();
    return toJString(env, settings != nullptr ? settings->rawValue(toUtf8(env, key)) : "");
}

void nativeSet(JNIEnv* env, jclass, jstring key, jstring value) {
    store(toUtf8(env, key), toUtf8(env, value));
    // What the player shows of a setting is read again on the next state
    // revision: Now Playing's menus and the seek bar's waveform among them.
    bumpStateRevision();
}

/// set() without writing the file: for a value changed many times a second
/// and put back afterwards, as the tempo is while Next is held.
void nativeSetQuietly(JNIEnv* env, jclass, jstring key, jstring value) {
    Settings*     settings = bridgeSettings();
    app::Session* session  = bridgeSession();
    if (settings == nullptr || session == nullptr) {
        return;
    }
    const std::string name = toUtf8(env, key);
    settings->setRawValue(name, toUtf8(env, value));
    session->settingChanged(name);
}

/// Value, label, value, label... for a setting whose values are a closed set.
jobjectArray nativeChoices(JNIEnv* env, jclass, jstring key) {
    std::vector<std::string> out;
    for (const app::Choice& choice : app::choicesFor(toUtf8(env, key))) {
        out.emplace_back(choice.value);
        out.push_back(app::tr(choice.label));
    }
    return toArray(env, out);
}

jstring nativeTranslate(JNIEnv* env, jclass, jstring msgid) {
    const std::string text = toUtf8(env, msgid);
    return toJString(env, app::tr(text.c_str()));
}

/// The credits, as the desktop About boxes list them, five strings a row:
/// section, name, licence or rights holder, purpose, and "1" for data. The
/// section and the purpose come translated.
jobjectArray nativeCredits(JNIEnv* env, jclass) {
    // In the shared player table but not in this build: HTTP goes through
    // Android's own stack (XPCOG_WITH_CURL is off), so libcurl and the OpenSSL
    // under it are not linked, and Rubber Band is built without SLEEF here.
    static const std::set<std::string_view> notLinked = {"libcurl", "OpenSSL", "SLEEF"};
    std::vector<std::string> out;
    const auto add = [&](const std::string& section, std::span<const app::Component> components, bool data) {
        for (const app::Component& component : components) {
            if (notLinked.contains(component.name)) {
                continue;
            }
            out.insert(out.end(), {section, component.name, component.licence, app::tr(component.purpose),
                                   data ? "1" : "0"});
        }
    };
    add(app::tr("The player"), app::playerComponents(), false);
    add(app::tr("The interface"), app::androidComponents(), false);
    add(app::tr("Decoding and tags"), app::codecComponents(), false);
    add(app::tr("Data"), app::dataComponents(), true);
    return toArray(env, out);
}

/// Code, name, code, name... The empty code is "follow the system".
jobjectArray nativeLanguages(JNIEnv* env, jclass) {
    std::vector<std::string> out;
    for (const app::LanguageOption& option : app::availableLanguages()) {
        out.push_back(option.code);
        out.push_back(option.code.empty() ? app::tr("Follow the system") : option.name);
    }
    return toArray(env, out);
}

/// Key, name, type, internal ("1" or "0")... for every setting no curated row
/// edits -- the desktop players' Advanced page, generated the same way.
jobjectArray nativeAdvanced(JNIEnv* env, jclass) {
    std::vector<std::string> out;
    for (const Settings::Desc& descriptor : Settings::all()) {
        if (app::hasCuratedRow(descriptor.key)) {
            continue;
        }
        out.emplace_back(descriptor.key);
        out.emplace_back(descriptor.ident);
        out.emplace_back(descriptor.type);
        out.emplace_back(app::isInternalKey(descriptor.key) ? "1" : "0");
    }
    return toArray(env, out);
}

// --- the equaliser ------------------------------------------------------------

jobjectArray nativeEqPresets(JNIEnv* env, jclass) {
    std::vector<std::string> names;
    for (const EqualizerPreset& preset : shippedEqualizerPresets().presets()) {
        names.push_back(preset.name);
    }
    return toArray(env, names);
}

jstring nativeEqPreset(JNIEnv* env, jclass) {
    Settings* settings = bridgeSettings();
    return toJString(env, settings != nullptr ? equalizerPresetName(*settings) : "");
}

jboolean nativeEqApply(JNIEnv* env, jclass, jstring name) {
    Settings*     settings = bridgeSettings();
    app::Session* session  = bridgeSession();
    if (settings == nullptr || session == nullptr ||
        !applyEqualizerPresetByName(*settings, toUtf8(env, name))) {
        return JNI_FALSE;
    }
    // The curve and, unless it was Flat, the switch: both keys the effect
    // table knows, so the engine re-reads the chain.
    session->settingChanged("eqPreamp");
    session->settingChanged("GraphicEQenable");
    settings->sync();
    return JNI_TRUE;
}

jdoubleArray nativeEqFrequencies(JNIEnv* env, jclass) {
    const auto frequencies = Equalizer::bandFrequencies();
    return toArray(env, std::vector<double>(frequencies.begin(), frequencies.end()));
}

jobjectArray nativeEqKeys(JNIEnv* env, jclass) {
    std::vector<std::string> keys;
    for (const char* key : Equalizer::bandSettingsKeys()) {
        keys.emplace_back(key);
    }
    return toArray(env, keys);
}

/// A band, or the preamp, moved by hand: the curve is no longer a preset.
void nativeEqSetBand(JNIEnv* env, jclass, jstring key, jdouble decibels) {
    Settings* settings = bridgeSettings();
    if (settings == nullptr) {
        return;
    }
    markEqualizerCustom(*settings);
    store(toUtf8(env, key), std::to_string(decibels));
}

// --- ListenBrainz -------------------------------------------------------------

/// What the last connect attempt said, shown until the next one or a disconnect.
std::string g_listenBrainzError;

/// Ready ("1"/"0"), working, connected, then the sentence for the status line.
/// The same states and words as the desktop pages.
jobjectArray nativeListenBrainzStatus(JNIEnv* env, jclass) {
    app::Session* session = bridgeSession();
    if (session == nullptr || session->listenBrainz() == nullptr ||
        session->listenBrainzScrobbler() == nullptr) {
        return toArray(env, {"0", "0", "0", app::tr("ListenBrainz is not available in this build.")});
    }
    app::ListenBrainzAccount* account   = session->listenBrainz();
    Scrobbler*                scrobbler = session->listenBrainzScrobbler();

    const bool  built = account->usable();
    std::string problem;
    const bool  storeOk   = platform::SecretStore::create()->isAvailable(&problem);
    const bool  working   = account->connecting();
    const auto  current   = scrobbler->session();
    const bool  connected = current.connected();

    std::string text;
    if (!built) {
        text = account->unavailableReason();
    } else if (!storeOk) {
        text = problem.empty() ? app::tr("The system password store is not available, so a "
                                         "ListenBrainz token cannot be kept.")
                               : problem;
    } else if (working) {
        text = app::tr("Checking the token with ListenBrainz...");
    } else if (!g_listenBrainzError.empty() && !connected) {
        text = g_listenBrainzError;
    } else if (connected) {
        text = app::trf("Connected as %s.", current.username);
    } else {
        text = app::tr("Not connected. Paste the user token from your ListenBrainz settings page "
                       "and press Connect.");
    }
    if (const std::size_t waiting = scrobbler->pending(); waiting > 0) {
        text += "\n";
        text += app::fmt(app::trn("%zu play waiting to be sent.", "%zu plays waiting to be sent.",
                                  waiting),
                         waiting);
    }
    return toArray(env, {built && storeOk ? "1" : "0", working ? "1" : "0", connected ? "1" : "0",
                         text});
}

void nativeListenBrainzConnect(JNIEnv* env, jclass, jstring token) {
    app::Session* session = bridgeSession();
    if (session == nullptr || session->listenBrainz() == nullptr) {
        return;
    }
    std::string typed = toUtf8(env, token);
    while (!typed.empty() && std::isspace(static_cast<unsigned char>(typed.back()))) {
        typed.pop_back();
    }
    while (!typed.empty() && std::isspace(static_cast<unsigned char>(typed.front()))) {
        typed.erase(0, 1);
    }
    g_listenBrainzError.clear();

    app::ListenBrainzAccount::ConnectHandlers handlers;
    handlers.connected = [](const Scrobbler::Session& connected) {
        app::Session* current = bridgeSession();
        if (current == nullptr) {
            return;
        }
        current->listenBrainzScrobbler()->setSession(connected);
        // Connecting is asking for scrobbling, as on the desktop.
        store("enableListenBrainz", "true");
        bumpStateRevision();
    };
    handlers.failed = [](const std::string& message) {
        g_listenBrainzError = message;
        bumpStateRevision();
    };
    session->listenBrainz()->connect(std::move(typed), &postToMain, std::move(handlers));
    bumpStateRevision();
}

void nativeListenBrainzForget(JNIEnv*, jclass) {
    app::Session* session = bridgeSession();
    if (session == nullptr || session->listenBrainz() == nullptr) {
        return;
    }
    g_listenBrainzError.clear();
    session->listenBrainz()->forget();
    session->listenBrainzScrobbler()->setSession({});
    bumpStateRevision();
}

// --- lyrics -------------------------------------------------------------------

/// The presenter the desktop panes use, and what it last decided.
struct LyricsState {
    std::unique_ptr<app::LyricsPresenter> presenter;
    app::LyricsText                       shown;
    std::int64_t                          revision = 0;
};

LyricsState& lyrics() {
    static LyricsState state;
    return state;
}

/// Draws the playing track's lyrics: at once from the file, or later from
/// LRCLIB when it is switched on and the file has none.
void nativeLyricsRefresh(JNIEnv*, jclass) {
    app::Session* session  = bridgeSession();
    Settings*     settings = bridgeSettings();
    if (session == nullptr || settings == nullptr) {
        return;
    }
    LyricsState& state = lyrics();
    if (!state.presenter) {
        state.presenter = std::make_unique<app::LyricsPresenter>();
    }
    // Asked each time rather than kept: both follow settings that can change
    // while the screen is away, and lyricsLookup() is null while LRCLIB is off.
    state.presenter->setLookup(session->lyricsLookup());
    state.presenter->setTimed(settings->LyricsSynced());
    state.presenter->invalidate();

    const PlaylistEntry* entry = session->playlists().find(session->currentTrack());
    auto text = state.presenter->show(entry, [](const app::LyricsText& answered) {
        lyrics().shown = answered;
        ++lyrics().revision;
    });
    if (text) {
        state.shown = std::move(*text);
        ++state.revision;
    }
}

jlong nativeLyricsRevision(JNIEnv*, jclass) { return lyrics().revision; }

/// Heading, body, source.
jobjectArray nativeLyricsText(JNIEnv* env, jclass) {
    const app::LyricsText& shown = lyrics().shown;
    return toArray(env, {shown.heading, shown.body, shown.source});
}

/// The time of each line of the body when the words are followed, else empty.
jdoubleArray nativeLyricsTimes(JNIEnv* env, jclass) {
    std::vector<double> times;
    if (const auto& synced = lyrics().shown.synced) {
        for (const LrcLine& line : synced->lines) {
            times.push_back(line.time);
        }
    }
    return toArray(env, times);
}

const JNINativeMethod kMethods[] = {
    {"get", "(Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(nativeGet)},
    {"set", "(Ljava/lang/String;Ljava/lang/String;)V", reinterpret_cast<void*>(nativeSet)},
    {"setQuietly", "(Ljava/lang/String;Ljava/lang/String;)V", reinterpret_cast<void*>(nativeSetQuietly)},
    {"choices", "(Ljava/lang/String;)[Ljava/lang/String;", reinterpret_cast<void*>(nativeChoices)},
    {"translate", "(Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(nativeTranslate)},
    {"languages", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeLanguages)},
    {"credits", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeCredits)},
    {"advanced", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeAdvanced)},
    {"eqPresets", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeEqPresets)},
    {"eqPreset", "()Ljava/lang/String;", reinterpret_cast<void*>(nativeEqPreset)},
    {"eqApply", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(nativeEqApply)},
    {"eqFrequencies", "()[D", reinterpret_cast<void*>(nativeEqFrequencies)},
    {"eqKeys", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeEqKeys)},
    {"eqSetBand", "(Ljava/lang/String;D)V", reinterpret_cast<void*>(nativeEqSetBand)},
    {"listenBrainzStatus", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeListenBrainzStatus)},
    {"listenBrainzConnect", "(Ljava/lang/String;)V", reinterpret_cast<void*>(nativeListenBrainzConnect)},
    {"listenBrainzForget", "()V", reinterpret_cast<void*>(nativeListenBrainzForget)},
    {"lyricsRefresh", "()V", reinterpret_cast<void*>(nativeLyricsRefresh)},
    {"lyricsRevision", "()J", reinterpret_cast<void*>(nativeLyricsRevision)},
    {"lyricsText", "()[Ljava/lang/String;", reinterpret_cast<void*>(nativeLyricsText)},
    {"lyricsTimes", "()[D", reinterpret_cast<void*>(nativeLyricsTimes)},
};

}  // namespace

bool registerPreferences(JNIEnv* env) {
    jclass found = env->FindClass("co/losno/xpcog/engine/NativePreferences");
    if (found == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, "XPCog", "NativePreferences is missing");
        return false;
    }
    const bool ok =
        env->RegisterNatives(found, kMethods, sizeof kMethods / sizeof kMethods[0]) == JNI_OK;
    env->DeleteLocalRef(found);
    return ok;
}

}  // namespace xpcog::android
