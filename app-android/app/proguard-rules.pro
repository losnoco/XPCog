# The JNI bridge registers its methods by name in JNI_OnLoad
# (app-android/jni/Bridge.cpp), so R8 must not rename or remove them.
-keep class co.losno.xpcog.engine.NativeEngine { native <methods>; }
-keep class co.losno.xpcog.engine.NativePreferences { native <methods>; }
-keep class co.losno.xpcog.engine.NativePlaylist { native <methods>; }
-keep class co.losno.xpcog.engine.NativeVisualizer { native <methods>; }

# The HTTP transport finds PlatformHttp.perform by name from native code and
# registers its callbacks the same way (app-android/jni/AndroidHttp.cpp).
-keep class co.losno.xpcog.net.PlatformHttp { *; }

# The file access finds PlatformFiles' methods by name from native code
# (jni/AndroidFiles.cpp).
-keep class co.losno.xpcog.storage.PlatformFiles { *; }

# The password store finds Secrets' methods by name from native code
# (jni/AndroidSecrets.cpp).
-keep class co.losno.xpcog.storage.Secrets { *; }
