#include <jni.h>
#include <lh/session.hpp>
#include <hid_android.h>
#include <android/log.h>
#include <sys/prctl.h>
#include <sys/resource.h>

#include <cstdlib>
#include <cstdio>
#include <thread>
#include <unistd.h>
#include <memory>
#include <string>
#include <vector>
#include <mutex>

#define TAG "OpenHouseJNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace {

struct SessionContext {
  std::unique_ptr<lh::Session> session;
  std::string roomMapPath;
  std::string replayPath;
  bool isReplay = false;
  std::mutex mutex;
};

std::string JStringToStdString(JNIEnv* env, jstring jstr) {
  if (!jstr) return "";
  const char* chars = env->GetStringUTFChars(jstr, nullptr);
  std::string result(chars);
  env->ReleaseStringUTFChars(jstr, chars);
  return result;
}

// openhouse logs to stderr ("lh: [level] ..."), which Android drops: forward it to logcat.
void ForwardStderrToLogcat() {
  int fds[2];
  if (pipe(fds) != 0) return;
  setvbuf(stderr, nullptr, _IOLBF, 0);
  dup2(fds[1], STDERR_FILENO);
  close(fds[1]);
  std::thread([fd = fds[0]] {
    char buf[1024];
    std::string line;
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
      line.append(buf, size_t(n));
      size_t nl;
      while ((nl = line.find('\n')) != std::string::npos) {
        if (nl) __android_log_write(ANDROID_LOG_INFO, "openhouse", line.substr(0, nl).c_str());
        line.erase(0, nl + 1);
      }
    }
  }).detach();
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* /* vm */, void* /* reserved */) {
  ForwardStderrToLogcat();
  return JNI_VERSION_1_6;
}

// ---------------------------------------------------------------- USB Device Registration

JNIEXPORT void JNICALL
Java_com_openhouse_LighthouseSession_nativeRegisterUsbDevice(
    JNIEnv* env, jclass /* clazz */, jint fd, jint vid, jint pid, jint iface, jstring serialStr, jint epIn, jint epOut) {
  std::string serial = JStringToStdString(env, serialStr);
  hid_android_register_device(fd, static_cast<uint16_t>(vid), static_cast<uint16_t>(pid), iface, serial.c_str(), epIn, epOut);
}

JNIEXPORT void JNICALL
Java_com_openhouse_LighthouseSession_nativeUnregisterUsbDevice(
    JNIEnv* /* env */, jclass /* clazz */, jint fd) {
  hid_android_unregister_device(fd);
}

JNIEXPORT void JNICALL
Java_com_openhouse_LighthouseSession_nativeClearUsbDevices(
    JNIEnv* /* env */, jclass /* clazz */) {
  hid_android_clear_devices();
}

// ---------------------------------------------------------------- Session Lifecycle

JNIEXPORT jlong JNICALL
Java_com_openhouse_LighthouseSession_nativeCreateSession(
    JNIEnv* env, jobject /* this */,
    jstring replayPathStr,
    jstring roomMapPathStr,
    jboolean saveRoomMap,
    jstring steamConfigDirStr,
    jstring configDirStr) {

  // openhouse keeps its settings in $XDG_CONFIG_HOME/lh (platform::ConfigDirectory()); there is
  // no XDG on Android, so point it at the app's private files directory.
  std::string configDir = JStringToStdString(env, configDirStr);
  if (!configDir.empty()) setenv("XDG_CONFIG_HOME", configDir.c_str(), 1);

  auto ctx = std::make_unique<SessionContext>();
  ctx->replayPath = JStringToStdString(env, replayPathStr);
  ctx->roomMapPath = JStringToStdString(env, roomMapPathStr);
  ctx->isReplay = !ctx->replayPath.empty();

  lh::SessionOptions options;
  options.replayPath = ctx->replayPath;
  options.roomMapPath = ctx->roomMapPath;
  options.saveRoomMap = saveRoomMap;
  options.steamDatabasePath = "-"; // Do not search desktop SteamVR DB

  std::string steamConfig = JStringToStdString(env, steamConfigDirStr);
  if (!steamConfig.empty()) {
    options.steamConfigDir = steamConfig;
  }

  ctx->session = lh::Session::Create(options);
  if (!ctx->session) {
    LOGE("Failed to create lh::Session");
    return 0;
  }

  LOGI("Created lh::Session (replay: %s, room: %s)",
       ctx->replayPath.c_str(), ctx->roomMapPath.c_str());
  return reinterpret_cast<jlong>(ctx.release());
}

JNIEXPORT jstring JNICALL
Java_com_openhouse_LighthouseSession_nativeStartSession(
    JNIEnv* env, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx || !ctx->session) {
    return env->NewStringUTF("Invalid session handle");
  }

  // Optimize thread priority and kernel timer slack for ultra-low latency pose processing
  prctl(PR_SET_TIMERSLACK, 1, 0, 0, 0);
  setpriority(PRIO_PROCESS, 0, -16);

  std::lock_guard<std::mutex> lock(ctx->mutex);
  std::string error;
  if (!ctx->session->Start(&error)) {
    LOGE("Session start failed: %s", error.c_str());
    return env->NewStringUTF(error.c_str());
  }

  LOGI("Session started successfully");
  return nullptr; // null string indicates success
}

JNIEXPORT void JNICALL
Java_com_openhouse_LighthouseSession_nativeStopSession(
    JNIEnv* /* env */, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx || !ctx->session) return;

  std::lock_guard<std::mutex> lock(ctx->mutex);
  ctx->session->Stop();
  LOGI("Session stopped");
}

JNIEXPORT void JNICALL
Java_com_openhouse_LighthouseSession_nativeResetRoom(
    JNIEnv* /* env */, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx || !ctx->session) return;

  std::lock_guard<std::mutex> lock(ctx->mutex);
  ctx->session->ResetRoom();
  LOGI("Session room reset requested");
}

JNIEXPORT void JNICALL
Java_com_openhouse_LighthouseSession_nativeDestroySession(
    JNIEnv* /* env */, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx) return;

  if (ctx->session) {
    ctx->session->Stop();
    ctx->session.reset();
  }
  delete ctx;
  LOGI("Session destroyed");
}

JNIEXPORT jboolean JNICALL
Java_com_openhouse_LighthouseSession_nativeIsFinished(
    JNIEnv* /* env */, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx || !ctx->session) return JNI_TRUE;

  return ctx->session->Finished() ? JNI_TRUE : JNI_FALSE;
}

// ---------------------------------------------------------------- Polling & Data Retrieval

JNIEXPORT jobjectArray JNICALL
Java_com_openhouse_LighthouseSession_nativePollEvents(
    JNIEnv* env, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx || !ctx->session) return nullptr;

  std::vector<lh::SessionEvent> events;
  {
    std::lock_guard<std::mutex> lock(ctx->mutex);
    events = ctx->session->PollEvents();
  }

  jclass eventCls = env->FindClass("com/openhouse/model/SessionEvent");
  if (!eventCls) return nullptr;

  jmethodID ctor = env->GetMethodID(eventCls, "<init>", "(ILjava/lang/String;Ljava/lang/String;)V");
  jobjectArray arr = env->NewObjectArray(static_cast<jsize>(events.size()), eventCls, nullptr);

  for (size_t i = 0; i < events.size(); ++i) {
    const auto& ev = events[i];
    __android_log_print(ANDROID_LOG_INFO, "openhouse", "[%d] %s %s", static_cast<int>(ev.type), ev.serial.c_str(), ev.text.c_str());
    jstring text = env->NewStringUTF(ev.text.c_str());
    jstring serial = env->NewStringUTF(ev.serial.c_str());
    jobject item = env->NewObject(eventCls, ctor, static_cast<jint>(ev.type), text, serial);
    env->SetObjectArrayElement(arr, static_cast<jsize>(i), item);
    env->DeleteLocalRef(text);
    env->DeleteLocalRef(serial);
    env->DeleteLocalRef(item);
  }

  return arr;
}

JNIEXPORT jobject JNICALL
Java_com_openhouse_LighthouseSession_nativeGetSnapshot(
    JNIEnv* env, jobject /* this */, jlong handle) {
  auto* ctx = reinterpret_cast<SessionContext*>(handle);
  if (!ctx || !ctx->session) return nullptr;

  lh::SessionSnapshot snapshot;
  {
    std::lock_guard<std::mutex> lock(ctx->mutex);
    snapshot = ctx->session->Snapshot();
  }

  // Find classes
  jclass snapshotCls = env->FindClass("com/openhouse/model/SessionSnapshot");
  jclass deviceCls = env->FindClass("com/openhouse/model/DeviceSnapshot");
  jclass baseCls = env->FindClass("com/openhouse/model/BaseStationSnapshot");
  if (!snapshotCls || !deviceCls || !baseCls) return nullptr;

  // Device constructor:
  // DeviceSnapshot(String serial, String role, String state, boolean valid,
  //                float posX, float posY, float posZ,
  //                float rotW, float rotX, float rotY, float rotZ,
  //                float velX, float velY, float velZ)
  jmethodID deviceCtor = env->GetMethodID(
      deviceCls, "<init>",
      "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ZFFFFFFFFFFZII[FI)V");  // + hasInput, buttons, controllerType, axes, battery

  // BaseStation constructor:
  // BaseStationSnapshot(String serial, String channel, boolean learned, boolean known,
  //                     float posX, float posY, float posZ,
  //                     float rotW, float rotX, float rotY, float rotZ)
  jmethodID baseCtor = env->GetMethodID(
      baseCls, "<init>",
      "(Ljava/lang/String;Ljava/lang/String;ZZFFFFFFF)V");

  // SessionSnapshot constructor:
  // SessionSnapshot(String roomId, DeviceSnapshot[] devices, BaseStationSnapshot[] bases)
  jmethodID snapshotCtor = env->GetMethodID(
      snapshotCls, "<init>",
      "(Ljava/lang/String;[Lcom/openhouse/model/DeviceSnapshot;[Lcom/openhouse/model/BaseStationSnapshot;)V");

  if (!deviceCtor || !baseCtor || !snapshotCtor) {
    LOGE("Failed to find constructors for snapshot");
    if (env->ExceptionCheck()) env->ExceptionClear();
    return nullptr;
  }

  // Create devices array
  jobjectArray devicesArr = env->NewObjectArray(static_cast<jsize>(snapshot.devices.size()), deviceCls, nullptr);
  for (size_t i = 0; i < snapshot.devices.size(); ++i) {
    const auto& d = snapshot.devices[i];
    jstring serial = env->NewStringUTF(d.info.serial.c_str());
    jstring role = env->NewStringUTF(lh::ToString(d.info.role));
    jstring state = env->NewStringUTF(lh::ToString(d.pose.state));

    const auto& pos = d.pose.worldFromHead.position;
    const auto& rot = d.pose.worldFromHead.orientation;
    const auto& vel = d.pose.velocity;

    // Inputs: buttons as bits (order: com.openhouse.model.ControllerButton), analog values as floats
    // (order: com.openhouse.model.ControllerAxis).
    jint buttons = 0;
    float axes[11] = {};
    if (d.input) {
      const lh::ControllerInput& in = *d.input;
      const bool bits[] = {in.systemClick, in.aClick, in.bClick, in.triggerClick, in.thumbstickClick,
                           in.trackpadTouch, in.trackpadClick, in.gripClick, in.menuClick, in.systemTouch,
                           in.aTouch, in.bTouch, in.triggerTouch, in.thumbstickTouch};
      for (int b = 0; b < int(sizeof bits / sizeof bits[0]); ++b) if (bits[b]) buttons |= 1 << b;
      const double values[] = {in.trigger, in.thumbstickX, in.thumbstickY, in.trackpadX, in.trackpadY,
                               in.trackpadForce, in.gripForce, in.fingerIndex, in.fingerMiddle, in.fingerRing,
                               in.fingerPinky};
      for (int a = 0; a < 11; ++a) axes[a] = static_cast<float>(values[a]);
    }
    jfloatArray axesArr = env->NewFloatArray(11);
    env->SetFloatArrayRegion(axesArr, 0, 11, axes);

    jobject devObj = env->NewObject(
        deviceCls, deviceCtor,
        serial, role, state, d.pose.valid,
        static_cast<jfloat>(pos[0]), static_cast<jfloat>(pos[1]), static_cast<jfloat>(pos[2]),
        static_cast<jfloat>(rot[0]), static_cast<jfloat>(rot[1]), static_cast<jfloat>(rot[2]), static_cast<jfloat>(rot[3]),
        static_cast<jfloat>(vel[0]), static_cast<jfloat>(vel[1]), static_cast<jfloat>(vel[2]),
        static_cast<jboolean>(d.input.has_value()), buttons, static_cast<jint>(d.info.controllerType), axesArr,
        static_cast<jint>(d.info.batteryPercent.value_or(-1)));
    env->DeleteLocalRef(axesArr);

    env->SetObjectArrayElement(devicesArr, static_cast<jsize>(i), devObj);
    env->DeleteLocalRef(serial);
    env->DeleteLocalRef(role);
    env->DeleteLocalRef(state);
    env->DeleteLocalRef(devObj);
  }

  // Create base stations array
  jobjectArray basesArr = env->NewObjectArray(static_cast<jsize>(snapshot.bases.size()), baseCls, nullptr);
  for (size_t i = 0; i < snapshot.bases.size(); ++i) {
    const auto& b = snapshot.bases[i];
    jstring serial = env->NewStringUTF(b.serial.c_str());
    jstring channel = env->NewStringUTF(b.channel.c_str());

    const auto& pos = b.worldFromBase.position;
    const auto& rot = b.worldFromBase.orientation;
    jobject baseObj = env->NewObject(
        baseCls, baseCtor,
        serial, channel, b.learned, b.known,
        static_cast<jfloat>(pos[0]), static_cast<jfloat>(pos[1]), static_cast<jfloat>(pos[2]),
        static_cast<jfloat>(rot[0]), static_cast<jfloat>(rot[1]), static_cast<jfloat>(rot[2]), static_cast<jfloat>(rot[3]));

    env->SetObjectArrayElement(basesArr, static_cast<jsize>(i), baseObj);
    env->DeleteLocalRef(serial);
    env->DeleteLocalRef(channel);
    env->DeleteLocalRef(baseObj);
  }

  jstring roomId = env->NewStringUTF(snapshot.roomId.c_str());
  jobject resultSnapshot = env->NewObject(snapshotCls, snapshotCtor, roomId, devicesArr, basesArr);

  env->DeleteLocalRef(roomId);
  env->DeleteLocalRef(devicesArr);
  env->DeleteLocalRef(basesArr);

  return resultSnapshot;
}

} // extern "C"

