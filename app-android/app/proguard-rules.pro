# The JNI bridge registers its methods by name in JNI_OnLoad
# (app-android/jni/Bridge.cpp), so R8 must not rename or remove them.
-keep class co.losno.xpcog.engine.NativeEngine { native <methods>; }
