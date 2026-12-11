#include <xpcog/platform/ReducedMotion.hpp>

#include <gio/gio.h>

#include <cstdlib>
#include <cstring>

namespace xpcog::platform {

namespace {

/// One value from the settings portal, or null. The portal is where a desktop
/// publishes its settings for programs that do not link its libraries, which
/// is every program here; its backend for the running desktop fills it in.
GVariant* portalSetting(GDBusConnection* bus, const char* group, const char* key) {
    // A short wait: this is asked on the interface thread, and a portal that
    // does not answer at once is one to do without.
    GVariant* reply = g_dbus_connection_call_sync(
        bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Settings", "Read", g_variant_new("(ss)", group, key),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 250, nullptr, nullptr);
    if (reply == nullptr) {
        return nullptr;
    }
    GVariant* value = nullptr;
    g_variant_get(reply, "(v)", &value);
    g_variant_unref(reply);
    // Read wraps its answer twice; ReadOne, which does not, is too new to be
    // counted on.
    while (value != nullptr && g_variant_is_of_type(value, G_VARIANT_TYPE_VARIANT)) {
        GVariant* inner = g_variant_get_variant(value);
        g_variant_unref(value);
        value = inner;
    }
    return value;
}

}  // namespace

bool prefersReducedMotion() {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr) {
        return false;
    }
    bool reduced = false;

    // The portal's own key, where the desktop's backend is new enough to have
    // it: 1 is "reduce", 0 "no preference".
    if (GVariant* value = portalSetting(bus, "org.freedesktop.appearance", "reduced-motion")) {
        if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32)) {
            reduced = g_variant_get_uint32(value) == 1;
        }
        g_variant_unref(value);
    }
    // GNOME and the desktops that share its settings: the switch itself.
    if (!reduced) {
        if (GVariant* value =
                portalSetting(bus, "org.gnome.desktop.interface", "enable-animations")) {
            if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN)) {
                reduced = g_variant_get_boolean(value) == FALSE;
            }
            g_variant_unref(value);
        }
    }
    // Plasma has a speed and no switch; its slowest notch is a factor of 0,
    // which is what its own applications take to mean none at all.
    if (!reduced) {
        if (GVariant* value =
                portalSetting(bus, "org.kde.kdeglobals.KDE", "AnimationDurationFactor")) {
            if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING)) {
                const char* text = g_variant_get_string(value, nullptr);
                char*       end  = nullptr;
                const double factor = g_ascii_strtod(text, &end);
                reduced = end != text && factor <= 0.0;
            } else if (g_variant_is_of_type(value, G_VARIANT_TYPE_DOUBLE)) {
                reduced = g_variant_get_double(value) <= 0.0;
            }
            g_variant_unref(value);
        }
    }

    g_object_unref(bus);
    return reduced;
}

}  // namespace xpcog::platform
