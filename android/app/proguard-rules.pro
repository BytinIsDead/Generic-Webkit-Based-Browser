# WebKit Browser (Android) ProGuard rules.
# The release build does not minify by default; these rules keep the WPEView JNI bridge
# and the extension prompt bridge intact if minification is enabled later.
-keep class org.wpewebkit.** { *; }
-keepclassmembers class org.wpewebkit.** { *; }
-keepattributes *Annotation*, JavascriptInterface
