package org.bricks.admin;
import android.app.*;
import android.content.*;
import android.hardware.usb.*;
import android.os.*;
import java.io.*;
import java.util.concurrent.*;
public final class OrganizerService extends Service {
 static { System.loadLibrary("organizer"); }
 static native void nativeStart(String data, String web, int port, Object usb, boolean fullRoot);
 static native void nativeStop();
 public static volatile String status = "Stopped";
 // One FIFO across service instances: an old stop must not tear down a newly started host.
 private static final ExecutorService worker = Executors.newSingleThreadExecutor();
 private UsbConsole usb;
 public void onCreate() {
  super.onCreate();
  NotificationManager manager = getSystemService(NotificationManager.class);
  manager.createNotificationChannel(new NotificationChannel("organizer", "Organizer service", NotificationManager.IMPORTANCE_LOW));
  PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, MainActivity.class), PendingIntent.FLAG_IMMUTABLE);
  startForeground(1, new Notification.Builder(this, "organizer").setSmallIcon(android.R.drawable.ic_menu_manage).setContentTitle("Tet Organizer").setContentText("Local service on 127.0.0.1:8787").setContentIntent(open).build());
 }
 public int onStartCommand(Intent intent, int flags, int startId) {
  final String usbName = intent == null ? null : intent.getStringExtra("usbName");
  final boolean fullRoot = intent != null && intent.getBooleanExtra("fullRoot", false);
  status = "Starting";
  worker.execute(() -> {
   try {
    nativeStop(); if (usb != null) { usb.close(); usb = null; }
    File web = new File(getFilesDir(), "web"); if (!web.isDirectory() && !web.mkdirs()) throw new IOException("Cannot create asset directory");
    for (String name : new String[]{"index.html","app.js","style.css","browser-store.js","live.js","setups.js","core.js","core.wasm"}) {
     try (InputStream in = getAssets().open(name); FileOutputStream out = new FileOutputStream(new File(web, name))) { byte[] buffer = new byte[8192]; int n; while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n); out.getFD().sync(); }
    }
    if (usbName != null) {
     UsbManager manager = getSystemService(UsbManager.class);
     UsbDevice device = manager.getDeviceList().get(usbName);
     if (device == null || !manager.hasPermission(device)) throw new IOException("USB root not available or permission denied");
     usb = new UsbConsole(manager, device);
    }
    nativeStart(new File(getFilesDir(), "workspace").getPath(), web.getPath(), 8787, usb, fullRoot && usb != null);
    status = "Ready";
   } catch (Exception e) { status = "Failed: " + e.getMessage(); nativeStop(); if (usb != null) { usb.close(); usb = null; } }
  });
  return START_NOT_STICKY;
 }
 public void onDestroy() {
  status = "Stopping";
  worker.execute(() -> { nativeStop(); if (usb != null) { usb.close(); usb = null; } status = "Stopped"; });
  super.onDestroy();
 }
 public IBinder onBind(Intent intent) { return null; }
}
