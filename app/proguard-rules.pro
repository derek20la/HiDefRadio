# R8 keep rules for the release build (1.5.2; app/build.gradle.kts, release > optimization).
#
# JNI: jni.cpp exports Java_io_github_derek20la_hidefradio_RadioEngine_<name> functions, which the
# runtime binds by the Kotlin object's class name and each `external fun`'s name - both must stay as
# they are. The native code does not call back into Kotlin (no FindClass / GetMethodID / NewObject),
# so nothing else is reached by name from C++.
-keepclasseswithmembernames,includedescriptorclasses class * {
    native <methods>;
}
-keep class io.github.derek20la.hidefradio.RadioEngine {
    native <methods>;
}
# Readable crash reports in the Play Console (with the uploaded mapping file).
-keepattributes SourceFile,LineNumberTable
