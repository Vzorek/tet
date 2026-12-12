# Tet Organizer for Android

Foreground-service host for the shared C++ organizer, with app-private persistence,
an embedded page and optional Espressif USB Serial/JTAG root connection. See the
[hosting contract](../../docs/admin-internals.md) for lifecycle and limits.

Build the Wasm web directory first, then build with JDK 21, Android SDK 36,
NDK 29.0.13113456 and CMake 3.31.6 installed:

```sh
emcmake cmake -S admin -B /tmp/bricks-admin-wasm
cmake --build /tmp/bricks-admin-wasm -j4
admin/android/gradlew -PwasmWebDir=/tmp/bricks-admin-wasm/web assembleDebug assembleDebugAndroidTest lintDebug
```

The native library holds the [full root](../../docs/full-root.md#on-a-computer) for **Full root**, and so builds bricks'
Chronicler and mJaculus: from the commit in `bricks.commit`, fetched, or from the checkout in the environment's
`BRICKS_DIR`; mJaculus's mquickjs likewise from its repository, or from `MQUICKJS_DIR`.

`ANDROID_HOME` must point to the SDK. The APK is
`admin/android/app/build/outputs/apk/debug/app-debug.apk`.

Use an emulator first, then a real phone, always selecting the serial explicitly
(`adb devices` lists it):

```sh
adb -s emulator-5556 install -r admin/android/app/build/outputs/apk/debug/app-debug.apk
adb -s emulator-5556 install -r admin/android/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb -s emulator-5556 shell am instrument -w org.bricks.admin.test/android.test.InstrumentationTestRunner
adb -s emulator-5556 shell am start -n org.bricks.admin/.MainActivity
```

The app starts the local server and opens service mode. Closing the activity does
not stop hosting; Stop does. USB root asks for permission for a chosen connected
Espressif root. Connect through a powered OTG setup appropriate for the phone and
board; physical USB behavior is not emulator-tested. Browser storage and service
storage remain separate. The NFC card utility is unchanged.

The embedded page uses Android's native chooser for package files and the document
picker for setup exports. Both require the user's selection; the app has no broad
shared-storage access. Debug APKs enable WebView DevTools; release APKs do not.
For the real WebView persistence smoke test, launch the activity, find its socket
with `adb -s emulator-5556 shell cat /proc/net/unix` (look for
`webview_devtools_remote_<PID>`), forward it, then run:

```sh
adb -s emulator-5556 forward tcp:9223 localabstract:webview_devtools_remote_<PID>
node admin/test/android-webview.mjs
```

Keep the screen on and unlocked with the activity in front. The activity loads the
page only while resumed, so with the screen off the DevTools target has an empty URL
and the script reports "Start the organizer activity"; its final screenshot also
needs a drawn frame and times out with the screen off. Remove the forward afterwards
with `adb -s <serial> forward --remove tcp:9223`.
