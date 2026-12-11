#include "xpcog/platform/SingleInstance.hpp"

#include <gio/gio.h>

#include <algorithm>
#include <utility>

// The session bus name is the lock. Whoever owns the desktop ID is the player;
// anyone else calls org.freedesktop.Application on it and leaves. That
// interface is the freedesktop one GApplication speaks, chosen so that this
// player and a GTK-era XPCog recognise each other, and so that a launcher
// which activates over D-Bus needs nothing new.

namespace xpcog::platform {
namespace {

constexpr const char* kInterface = "org.freedesktop.Application";

constexpr const char* kIntrospectionXml =
    "<node>"
    "  <interface name='org.freedesktop.Application'>"
    "    <method name='Activate'>"
    "      <arg type='a{sv}' name='platform_data' direction='in'/>"
    "    </method>"
    "    <method name='Open'>"
    "      <arg type='as' name='uris' direction='in'/>"
    "      <arg type='a{sv}' name='platform_data' direction='in'/>"
    "    </method>"
    "    <method name='ActivateAction'>"
    "      <arg type='s' name='action_name' direction='in'/>"
    "      <arg type='av' name='parameter' direction='in'/>"
    "      <arg type='a{sv}' name='platform_data' direction='in'/>"
    "    </method>"
    "  </interface>"
    "</node>";

/// `co.losno.XPCog` is served at `/co/losno/XPCog`: the convention, and what a
/// caller that only knows the name will try.
std::string objectPath(const std::string& id) {
    std::string path = "/" + id;
    std::replace(path.begin(), path.end(), '.', '/');
    std::replace(path.begin(), path.end(), '-', '_');
    return path;
}

/// A path or a URL as a URI, which is what Open carries.
std::string toUri(const std::string& argument) {
    GFile* file = g_file_new_for_commandline_arg(argument.c_str());
    char*  uri  = g_file_get_uri(file);
    std::string out = uri != nullptr ? uri : argument;
    g_free(uri);
    g_object_unref(file);
    return out;
}

/// And back: a local file as its path, anything else as the URI it came as.
std::string fromUri(const char* uri) {
    GFile* file = g_file_new_for_uri(uri);
    char*  path = g_file_is_native(file) ? g_file_get_path(file) : nullptr;
    std::string out = path != nullptr ? path : uri;
    g_free(path);
    g_object_unref(file);
    return out;
}

class GDbusSingleInstance final : public SingleInstance {
public:
    GDbusSingleInstance(const std::string& id, const std::vector<std::string>& arguments) {
        GError* error = nullptr;
        connection_   = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
        if (connection_ == nullptr) {
            g_clear_error(&error);
            return;  // no bus, no lock: primary by default
        }

        // DO_NOT_QUEUE: the answer is wanted now, and waiting in line behind
        // the running player is not one of the outcomes.
        GVariant* reply = g_dbus_connection_call_sync(
            connection_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "RequestName", g_variant_new("(su)", id.c_str(), 4U /* DO_NOT_QUEUE */),
            G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, -1, nullptr, &error);
        if (reply == nullptr) {
            g_clear_error(&error);
            return;
        }
        guint32 outcome = 0;
        g_variant_get(reply, "(u)", &outcome);
        g_variant_unref(reply);

        const std::string path = objectPath(id);
        // 1 is "you are the owner now", 4 "you already were".
        if (outcome == 1 || outcome == 4) {
            serve(path);
            return;
        }
        primary_ = !handOver(id, path, arguments);
    }

    ~GDbusSingleInstance() override {
        if (connection_ != nullptr) {
            if (registration_ != 0) {
                g_dbus_connection_unregister_object(connection_, registration_);
            }
            g_object_unref(connection_);
        }
        if (nodeInfo_ != nullptr) {
            g_dbus_node_info_unref(nodeInfo_);
        }
    }

    bool isPrimary() const override { return primary_; }

    void setHandler(Handler handler) override {
        handler_ = std::move(handler);
        if (!handler_) {
            return;
        }
        std::vector<std::vector<std::string>> waiting;
        waiting.swap(pending_);
        for (std::vector<std::string>& launch : waiting) {
            handler_(std::move(launch));
        }
    }

private:
    void serve(const std::string& path) {
        GError* error = nullptr;
        nodeInfo_     = g_dbus_node_info_new_for_xml(kIntrospectionXml, &error);
        if (nodeInfo_ == nullptr) {
            g_warning("Application introspection XML did not parse: %s",
                      error != nullptr ? error->message : "unknown");
            g_clear_error(&error);
            return;
        }
        static const GDBusInterfaceVTable vtable = {&GDbusSingleInstance::onCall, nullptr, nullptr,
                                                    {nullptr}};
        registration_ = g_dbus_connection_register_object(
            connection_, path.c_str(), g_dbus_node_info_lookup_interface(nodeInfo_, kInterface),
            &vtable, this, nullptr, &error);
        if (registration_ == 0) {
            g_warning("Application interface not exported: %s",
                      error != nullptr ? error->message : "unknown");
            g_clear_error(&error);
        }
    }

    /// True when the running player took the launch. False leaves this
    /// process to carry on as the player: the name is held by something that
    /// does not answer, and refusing to start would help nobody.
    bool handOver(const std::string& id, const std::string& path,
                  const std::vector<std::string>& arguments) {
        GVariantBuilder data;
        g_variant_builder_init(&data, G_VARIANT_TYPE("a{sv}"));

        GVariant*   parameters = nullptr;
        const char* method     = "Activate";
        if (arguments.empty()) {
            parameters = g_variant_new("(a{sv})", &data);
        } else {
            method = "Open";
            GVariantBuilder uris;
            g_variant_builder_init(&uris, G_VARIANT_TYPE("as"));
            for (const std::string& argument : arguments) {
                g_variant_builder_add(&uris, "s", toUri(argument).c_str());
            }
            parameters = g_variant_new("(asa{sv})", &uris, &data);
        }

        GError*   error = nullptr;
        GVariant* reply = g_dbus_connection_call_sync(connection_, id.c_str(), path.c_str(),
                                                      kInterface, method, parameters, nullptr,
                                                      G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
                                                      &error);
        if (reply == nullptr) {
            g_clear_error(&error);
            return false;
        }
        g_variant_unref(reply);
        return true;
    }

    void deliver(std::vector<std::string> launch) {
        if (handler_) {
            handler_(std::move(launch));
        } else {
            pending_.push_back(std::move(launch));
        }
    }

    static void onCall(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                       const gchar* method, GVariant* parameters,
                       GDBusMethodInvocation* invocation, gpointer user) {
        auto* self = static_cast<GDbusSingleInstance*>(user);
        std::vector<std::string> launch;
        if (g_strcmp0(method, "Open") == 0) {
            GVariantIter* uris = nullptr;
            g_variant_get(parameters, "(asa{sv})", &uris, nullptr);
            const gchar* uri = nullptr;
            while (g_variant_iter_next(uris, "&s", &uri)) {
                launch.push_back(fromUri(uri));
            }
            g_variant_iter_free(uris);
        }
        // Answered before the work is done: the caller is a process waiting to
        // exit, and what it asked for is now this player's business.
        g_dbus_method_invocation_return_value(invocation, nullptr);
        // Activate and ActivateAction both come down to "show yourself"; the
        // player exports no actions.
        self->deliver(std::move(launch));
    }

    GDBusConnection* connection_   = nullptr;
    GDBusNodeInfo*   nodeInfo_     = nullptr;
    guint            registration_ = 0;
    bool             primary_      = true;
    Handler          handler_;
    std::vector<std::vector<std::string>> pending_;
};

}  // namespace

std::unique_ptr<SingleInstance> SingleInstance::claim(const std::string& id,
                                                      const std::vector<std::string>& arguments) {
    return std::make_unique<GDbusSingleInstance>(id, arguments);
}

}  // namespace xpcog::platform
