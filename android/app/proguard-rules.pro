# R8 optimizes the libraries (Compose, AndroidX, Kotlin): the debug build is what players run, and
# unoptimized Compose made the launcher stutter (2026-12-14: median frame 15 ms, 1 % over 129 ms).
# The app's own classes and SDL's are kept whole and unrenamed: native code finds their methods
# and fields by name over JNI.
-keep class org.wse2.** { *; }
-keep class org.libsdl.** { *; }
-keepclasseswithmembernames,includedescriptorclasses class * { native <methods>; }
-dontobfuscate
-keepattributes SourceFile,LineNumberTable,*Annotation*,Signature,InnerClasses,EnclosingMethod
