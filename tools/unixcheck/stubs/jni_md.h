/* Stub <jni_md.h> for type-checking the Forge layer's Unix code on Windows (check_forge.c): the machine-dependent
 * half of a Unix JDK's jni.h, which the JDK keeps in include/<system>/ - a Windows JDK's include/win32/jni_md.h
 * declares JNIEXPORT with __declspec, which is not what a Unix compiler sees. make unixcheck puts the JDK's include/
 * (for jni.h and jvmti.h) on the path and this directory before any of its system subdirectories. */
#ifndef _JAVASOFT_JNI_MD_H_
#define _JAVASOFT_JNI_MD_H_
#define JNIEXPORT __attribute__((visibility("default")))
#define JNIIMPORT __attribute__((visibility("default")))
#define JNICALL
typedef int jint;
#ifdef _LP64
typedef long jlong;
#else
typedef long long jlong;
#endif
typedef signed char jbyte;
#endif
