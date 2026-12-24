/* Test-only private portal, using installed GDBus rather than Python GI. */
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *audit_path;
static const char xml[] =
"<node>\n"
"<interface name=\"org.freedesktop.portal.FileChooser\">\n"
" <property name=\"version\" type=\"u\" access=\"read\"/>\n"
" <method name=\"OpenFile\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>\n"
" <method name=\"SaveFile\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>\n"
" <method name=\"SaveFiles\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>\n"
"</interface>\n"
"<interface name=\"org.freedesktop.portal.OpenURI\">\n"
" <property name=\"version\" type=\"u\" access=\"read\"/>\n"
" <method name=\"OpenURI\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>\n"
" <method name=\"OpenFile\"><arg type=\"s\" direction=\"in\"/><arg type=\"h\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>\n"
"</interface>\n"
"<interface name=\"org.freedesktop.portal.Settings\">\n"
" <property name=\"version\" type=\"u\" access=\"read\"/>\n"
" <method name=\"ReadAll\"><arg type=\"as\" direction=\"in\"/><arg type=\"a{sa{sv}}\" direction=\"out\"/></method>\n"
" <method name=\"Read\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"out\"/></method>\n"
"</interface>\n"
"</node>\n";

static void method(GDBusConnection *connection, const gchar *sender,
                   const gchar *path, const gchar *iface, const gchar *name,
                   GVariant *parameters, GDBusMethodInvocation *invocation,
                   gpointer data)
{
    (void)connection; (void)sender; (void)path; (void)parameters; (void)data;
    if (g_str_has_suffix(iface, ".Settings")) {
        if (!strcmp(name, "ReadAll"))
            g_dbus_method_invocation_return_value(invocation,
                 g_variant_new("(a{sa{sv}})", NULL));
        else
            g_dbus_method_invocation_return_dbus_error(invocation,
                 "org.freedesktop.portal.Error.NotFound", "No fixture setting");
        return;
    }
    FILE *out = fopen(audit_path, "a");
    if (!out) g_error("cannot open audit");
    if (fprintf(out, "%s.%s\n", iface, name) < 0 || fclose(out))
        g_error("cannot write audit");
    g_dbus_method_invocation_return_dbus_error(invocation,
        "org.freedesktop.portal.Error.NotAllowed",
        "Unexpected picker/open in clipboard fixture");
}

static GVariant *property(GDBusConnection *connection, const gchar *sender,
                          const gchar *path, const gchar *iface, const gchar *name,
                          GError **error, gpointer data)
{
    (void)connection; (void)sender; (void)path; (void)data; (void)error;
    if (strcmp(name, "version")) return NULL;
    return g_variant_new_uint32(g_str_has_suffix(iface, ".FileChooser") ? 4 :
                               g_str_has_suffix(iface, ".OpenURI") ? 3 : 1);
}

int main(int argc, char **argv)
{
    const char *address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
    if (argc != 3 || g_strcmp0(g_getenv("MYFM_PRIVATE_PORTAL_FIXTURE"), "1") ||
        !address || !g_str_has_prefix(address, "unix:") || strstr(address, "/run/user/"))
        return 2;
    audit_path = argv[1];
    GError *error = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
    if (!bus) g_error("session bus: %s", error->message);
    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(xml, &error);
    if (!node) g_error("introspection: %s", error->message);
    static const GDBusInterfaceVTable vtable = {
        .method_call = method, .get_property = property
    };
    for (GDBusInterfaceInfo **i = node->interfaces; *i; ++i)
        if (!g_dbus_connection_register_object(bus, "/org/freedesktop/portal/desktop",
                *i, &vtable, NULL, NULL, &error))
            g_error("register: %s", error->message);
    GVariant *reply = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus",
        "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
        g_variant_new("(su)", "org.freedesktop.portal.Desktop", 4),
        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &error);
    if (!reply) g_error("request name: %s", error->message);
    guint32 result;
    g_variant_get(reply, "(u)", &result);
    g_variant_unref(reply);
    if (result != 1 || !g_file_set_contents(argv[2], "", 0, &error)) return 3;
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    return 0;
}
