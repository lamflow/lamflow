# Keep JNI entry points invoked from liblamflow_jni.so
-keep class dev.lamflow.NativeBridge { *; }
-keep class dev.lamflow.LamFlowException {
    public <init>(int, java.lang.String);
}
-keep class dev.lamflow.NodeStats {
    public <init>(java.lang.String, java.lang.String, boolean, long, long, long, long, long, long, long, long, long);
}
-keep class dev.lamflow.BufferData {
    public <init>(byte[], long[], int);
}
-keep class dev.lamflow.NodeOptions {
    public <init>(java.lang.String, long);
}
-keep class dev.lamflow.PluginInfo {
    public <init>(int, int);
}
-keep interface dev.lamflow.PacketObserver { *; }
-keep interface dev.lamflow.LogCallback { *; }
