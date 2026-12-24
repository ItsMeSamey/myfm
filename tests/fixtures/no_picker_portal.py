#!/usr/bin/env python3
"""Private synthetic XDG portal which advertises picker capability but denies
    every actual picker/open request and records the attempt."""
import os
import pathlib
import sys
from gi.repository import Gio, GLib

assert os.environ.get("MYFM_PRIVATE_PORTAL_FIXTURE") == "1"
audit=pathlib.Path(sys.argv[1]);ready=pathlib.Path(sys.argv[2])
bus=Gio.bus_get_sync(Gio.BusType.SESSION,None)
xml="""<node>
<interface name="org.freedesktop.portal.FileChooser">
 <property name="version" type="u" access="read"/>
 <method name="OpenFile"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
 <method name="SaveFile"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
 <method name="SaveFiles"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
</interface>
<interface name="org.freedesktop.portal.OpenURI">
 <property name="version" type="u" access="read"/>
 <method name="OpenURI"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
 <method name="OpenFile"><arg type="s" direction="in"/><arg type="h" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
</interface>
<interface name="org.freedesktop.portal.Settings">
 <property name="version" type="u" access="read"/>
 <method name="ReadAll"><arg type="as" direction="in"/><arg type="a{sa{sv}}" direction="out"/></method>
 <method name="Read"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="out"/></method>
</interface>
</node>"""
def method(connection,sender,path,iface,name,parameters,invocation):
    if iface.endswith(".Settings"):
        if name=="ReadAll": invocation.return_value(GLib.Variant("(a{sa{sv}})",({},))); return
        invocation.return_dbus_error("org.freedesktop.portal.Error.NotFound","No fixture setting")
        return
    with audit.open("a") as out: out.write(f"{iface}.{name}\n")
    invocation.return_dbus_error("org.freedesktop.portal.Error.NotAllowed","Unexpected picker/open in clipboard fixture")
def prop(connection,sender,path,iface,name):
    if name=="version": return GLib.Variant("u",4 if iface.endswith("FileChooser") else 3 if iface.endswith("OpenURI") else 1)
    return None
node=Gio.DBusNodeInfo.new_for_xml(xml)
for iface in node.interfaces:
    assert bus.register_object("/org/freedesktop/portal/desktop",iface,method,prop,None)
reply=bus.call_sync("org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","RequestName",
                    GLib.Variant("(su)",("org.freedesktop.portal.Desktop",4)),
                    GLib.VariantType.new("(u)"),Gio.DBusCallFlags.NONE,2000,None)
assert reply.unpack()[0]==1
ready.touch()
GLib.MainLoop().run()
