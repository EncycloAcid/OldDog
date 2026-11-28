// SPDX-License-Identifier: Apache-2.0
// A guest JNI library written the way a game's native code is: RegisterNatives
// in JNI_OnLoad, strings, arrays, objects, fields, exceptions, callbacks into
// Java with many mixed arguments, global refs, a worker thread that attaches
// to the VM, and an exported Java_... function.
#include "bionic.h"
#include "jni_min.h"

static JavaVM* g_vm;
static jclass g_game;  // global ref
static jmethodID g_log;

static void jlog(JNIEnv* env, const char* msg) {
  jstring s = (*env)->NewStringUTF(env, msg);
  (*env)->CallStaticVoidMethod(env, g_game, g_log, s);
  (*env)->DeleteLocalRef(env, s);
}

static jint native_add(JNIEnv* env, jclass cls, jint a, jint b) {
  (void)env;
  (void)cls;
  return a + b;
}

static jstring native_greet(JNIEnv* env, jclass cls, jstring name) {
  (void)cls;
  const char* n = (*env)->GetStringUTFChars(env, name, 0);
  char buf[128];
  snprintf(buf, sizeof buf, "Hello, %s! (%d chars, %d bytes)", n, (*env)->GetStringLength(env, name),
           (*env)->GetStringUTFLength(env, name));
  (*env)->ReleaseStringUTFChars(env, name, n);
  return (*env)->NewStringUTF(env, buf);
}

static jlong native_sum(JNIEnv* env, jclass cls, jintArray arr) {
  (void)cls;
  jsize n = (*env)->GetArrayLength(env, arr);
  jint* v = (*env)->GetIntArrayElements(env, arr, 0);
  jlong sum = 0;
  for (jsize i = 0; i < n; ++i) {
    sum += v[i];
    v[i] *= 2;  // copied back on release
  }
  (*env)->ReleaseIntArrayElements(env, arr, v, 0);
  return sum;
}

static jdouble call_mix_v(JNIEnv* env, jmethodID mid, ...) {
  va_list ap;
  va_start(ap, mid);
  jdouble r = (*env)->CallStaticDoubleMethodV(env, g_game, mid, ap);
  va_end(ap);
  return r;
}

static jdouble native_scale(JNIEnv* env, jclass cls, jfloat f, jdouble d) {
  // A static method with eight mixed arguments: some go in registers, some
  // on the stack, 64-bit ones aligned, floats promoted to double.
  jmethodID mix = (*env)->GetStaticMethodID(env, cls, "mix", "(IJFDZSCB)D");
  jdouble m1 = (*env)->CallStaticDoubleMethod(env, cls, mix, (jint)1, (jlong)0x100000000LL, 0.5f, 0.25,
                                              (jboolean)1, (jshort)-2, (jchar)3, (jbyte)-4);
  jdouble m2 = call_mix_v(env, mix, (jint)7, (jlong)-7, 1.5f, -0.5, (jboolean)0, (jshort)100, (jchar)65, (jbyte)1);
  char buf[96];
  snprintf(buf, sizeof buf, "mix via varargs = %.2f, via va_list = %.2f", m1, m2);
  jlog(env, buf);
  return f * d;
}

static void native_objects(JNIEnv* env, jclass cls) {
  char buf[128];
  // Construct an object, call methods, use fields.
  jmethodID ctor = (*env)->GetMethodID(env, cls, "<init>", "(I)V");
  jobject game = (*env)->NewObject(env, cls, ctor, (jint)10);
  jmethodID bump = (*env)->GetMethodID(env, cls, "bump", "(I)I");
  jint after = (*env)->CallIntMethod(env, game, bump, (jint)5);
  jvalue arg;
  arg.i = 100;
  jint after2 = (*env)->CallIntMethodA(env, game, bump, &arg);
  jfieldID score = (*env)->GetFieldID(env, cls, "score", "I");
  jfieldID big = (*env)->GetFieldID(env, cls, "big", "J");
  (*env)->SetIntField(env, game, score, (*env)->GetIntField(env, game, score) + 1);
  (*env)->SetLongField(env, game, big, 0x123456789abcLL);
  snprintf(buf, sizeof buf, "object: bump -> %d, %d; score field -> %d; long field -> %llx", after, after2,
           (*env)->GetIntField(env, game, score), (unsigned long long)(*env)->GetLongField(env, game, big));
  jlog(env, buf);
  snprintf(buf, sizeof buf, "instanceof Game: %d, same class: %d", (*env)->IsInstanceOf(env, game, cls),
           (*env)->IsSameObject(env, (*env)->GetObjectClass(env, game), cls));
  jlog(env, buf);

  // Static field.
  jfieldID name_f = (*env)->GetStaticFieldID(env, cls, "NAME", "Ljava/lang/String;");
  jstring name = (*env)->GetStaticObjectField(env, cls, name_f);
  const char* n = (*env)->GetStringUTFChars(env, name, 0);
  snprintf(buf, sizeof buf, "static NAME = %s", n);
  (*env)->ReleaseStringUTFChars(env, name, n);
  jlog(env, buf);

  // Object arrays and float arrays.
  jclass string_cls = (*env)->FindClass(env, "java/lang/String");
  jobjectArray words = (*env)->NewObjectArray(env, 3, string_cls, 0);
  const char* w[3] = {"new", "tricks", "work"};
  for (int i = 0; i < 3; ++i) (*env)->SetObjectArrayElement(env, words, i, (*env)->NewStringUTF(env, w[i]));
  jstring second = (*env)->GetObjectArrayElement(env, words, 1);
  const char* s2 = (*env)->GetStringUTFChars(env, second, 0);
  jfloatArray fa = (*env)->NewFloatArray(env, 4);
  jfloat in[4] = {1.5f, -2.0f, 0.25f, 8.0f}, out[4] = {0};
  (*env)->SetFloatArrayRegion(env, fa, 0, 4, in);
  (*env)->GetFloatArrayRegion(env, fa, 1, 2, out);
  snprintf(buf, sizeof buf, "arrays: words[1] = %s, floats[1..2] = %.2f %.2f", s2, out[0], out[1]);
  (*env)->ReleaseStringUTFChars(env, second, s2);
  jlog(env, buf);

  // Exceptions thrown by Java, and thrown by us.
  jmethodID fail = (*env)->GetStaticMethodID(env, cls, "fail", "()V");
  (*env)->CallStaticVoidMethod(env, cls, fail);
  jboolean pending = (*env)->ExceptionCheck(env);
  jthrowable ex = (*env)->ExceptionOccurred(env);
  (*env)->ExceptionClear(env);
  snprintf(buf, sizeof buf, "exception pending: %d, object: %s, cleared: %d", pending, ex ? "yes" : "no",
           !(*env)->ExceptionCheck(env));
  jlog(env, buf);

  // Local frames, global refs, reference kinds, monitors.
  (*env)->PushLocalFrame(env, 16);
  jstring tmp = (*env)->NewStringUTF(env, "survivor");
  jstring kept = (*env)->PopLocalFrame(env, tmp);
  const char* k = (*env)->GetStringUTFChars(env, kept, 0);
  jobject global = (*env)->NewGlobalRef(env, game);
  snprintf(buf, sizeof buf, "frames: %s; ref types local=%d global=%d; monitor %d/%d", k,
           (*env)->GetObjectRefType(env, kept), (*env)->GetObjectRefType(env, global),
           (*env)->MonitorEnter(env, global), (*env)->MonitorExit(env, global));
  (*env)->ReleaseStringUTFChars(env, kept, k);
  (*env)->DeleteGlobalRef(env, global);
  jlog(env, buf);

  // Direct buffers over guest memory.
  static char pixels[64] = "direct buffer bytes";
  jobject bb = (*env)->NewDirectByteBuffer(env, pixels, sizeof pixels);
  snprintf(buf, sizeof buf, "direct buffer: same address %d, capacity %lld",
           (*env)->GetDirectBufferAddress(env, bb) == pixels, (*env)->GetDirectBufferCapacity(env, bb));
  jlog(env, buf);
  (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/RuntimeException"), "thrown from native code");
}

static void* worker(void* arg) {
  (void)arg;
  JNIEnv* env = 0;
  jint before = (*g_vm)->GetEnv(g_vm, (void**)&env, JNI_VERSION_1_6);
  (*g_vm)->AttachCurrentThread(g_vm, &env, 0);
  char buf[96];
  snprintf(buf, sizeof buf, "hello from a guest thread (GetEnv before attach: %d)", before);
  jlog(env, buf);
  (*g_vm)->DetachCurrentThread(g_vm);
  return (void*)1;
}

static jint native_thread(JNIEnv* env, jclass cls) {
  (void)env;
  (void)cls;
  pthread_t t;
  void* r = 0;
  pthread_create(&t, 0, worker, 0);
  pthread_join(t, &r);
  return (jint)(long)r;
}

// Found by name (dlsym), like ART resolves natives that weren't registered.
__attribute__((visibility("default"))) jint Java_com_olddog_Game_nativeVersion(JNIEnv* env, jclass cls) {
  (void)env;
  (void)cls;
  return 7;
}

__attribute__((visibility("default"))) jint JNI_OnLoad(JavaVM* vm, void* reserved) {
  (void)reserved;
  g_vm = vm;
  JNIEnv* env;
  if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) return -1;
  jclass local = (*env)->FindClass(env, "com/olddog/Game");
  g_game = (*env)->NewGlobalRef(env, local);
  g_log = (*env)->GetStaticMethodID(env, local, "log", "(Ljava/lang/String;)V");
  static const JNINativeMethod methods[] = {
      {"nativeAdd", "(II)I", (void*)native_add},
      {"nativeGreet", "(Ljava/lang/String;)Ljava/lang/String;", (void*)native_greet},
      {"nativeSum", "([I)J", (void*)native_sum},
      {"nativeScale", "(FD)D", (void*)native_scale},
      {"nativeObjects", "()V", (void*)native_objects},
      {"nativeThread", "()I", (void*)native_thread},
  };
  (*env)->RegisterNatives(env, local, methods, 6);
  JavaVM* again;
  (*env)->GetJavaVM(env, &again);
  char buf[64];
  snprintf(buf, sizeof buf, "JNI_OnLoad: env version %x, same VM %d", (*env)->GetVersion(env), again == vm);
  jlog(env, buf);
  return JNI_VERSION_1_6;
}
