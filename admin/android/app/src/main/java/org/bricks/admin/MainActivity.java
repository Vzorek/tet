package org.bricks.admin;
import android.app.*;
import android.content.*;
import android.hardware.usb.*;
import android.os.*;
import android.webkit.*;
import android.widget.*;
public final class MainActivity extends Activity {
 private WebView web;
 private ValueCallback<android.net.Uri[]> fileCallback;
 private byte[] pendingDownload;
 private TextView status;
 private final Handler handler = new Handler(Looper.getMainLooper());
 private String last = "";
 private final Runnable refresh = new Runnable() { public void run() {
  String current = OrganizerService.status;
  status.setText(current);
  if (current.equals("Ready") && !last.equals(current)) web.loadUrl("http://127.0.0.1:8787/?mode=service");
  last = current; handler.postDelayed(this, 500);
 }};
 public void onCreate(Bundle state) {
  super.onCreate(state);
  LinearLayout layout = new LinearLayout(this); layout.setOrientation(LinearLayout.VERTICAL);
  LinearLayout actions = new LinearLayout(this);
  Button start = new Button(this); start.setText("Start server"); start.setOnClickListener(v -> startForegroundService(new Intent(this, OrganizerService.class)));
  Button stop = new Button(this); stop.setText("Stop"); stop.setOnClickListener(v -> stopService(new Intent(this, OrganizerService.class)));
  Button connect = new Button(this); connect.setText("USB root"); connect.setOnClickListener(v -> chooseRoot(false));
  // The phone runs the full root itself, the board its radio (docs/full-root.md#on-a-computer).
  Button full = new Button(this); full.setText("Full root"); full.setOnClickListener(v -> chooseRoot(true));
  actions.addView(start); actions.addView(stop); actions.addView(connect); actions.addView(full); layout.addView(actions);
  status = new TextView(this); layout.addView(status);
  if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) WebView.setWebContentsDebuggingEnabled(true);
  web = new WebView(this); web.getSettings().setJavaScriptEnabled(true); web.getSettings().setDomStorageEnabled(true);
  web.getSettings().setAllowFileAccess(false); web.getSettings().setAllowContentAccess(false);
  web.setWebChromeClient(new WebChromeClient() {
   public boolean onShowFileChooser(WebView view, ValueCallback<android.net.Uri[]> callback, FileChooserParams params) {
    if (fileCallback != null || pendingDownload != null) { callback.onReceiveValue(null); return true; }
    fileCallback = callback;
    try { startActivityForResult(params.createIntent(), 2); }
    catch (android.content.ActivityNotFoundException e) { fileCallback.onReceiveValue(null); fileCallback = null; Toast.makeText(MainActivity.this, "No file picker installed", Toast.LENGTH_LONG).show(); }
    return true;
   }
  });
  // The only bridge operation proposes a bounded setup download through the user-controlled document picker.
  web.addJavascriptInterface(new Downloads(), "BricksDownloads");
  web.setWebViewClient(new WebViewClient() { public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
   return !request.getUrl().toString().startsWith("http://127.0.0.1:8787/");
  }});
  layout.addView(web, new LinearLayout.LayoutParams(-1, 0, 1)); setContentView(layout);
  if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission("android.permission.POST_NOTIFICATIONS") != android.content.pm.PackageManager.PERMISSION_GRANTED) requestPermissions(new String[]{"android.permission.POST_NOTIFICATIONS"}, 1);
  if (OrganizerService.status.equals("Stopped")) startForegroundService(new Intent(this, OrganizerService.class));
 }
 /// Whether the root chosen last runs on the phone, until its USB permission comes.
 static volatile boolean fullRoot;
 private void chooseRoot(boolean full) {
  fullRoot = full;
  UsbManager manager = getSystemService(UsbManager.class);
  java.util.ArrayList<UsbDevice> devices = new java.util.ArrayList<>();
  for (UsbDevice device : manager.getDeviceList().values()) if (device.getVendorId() == 0x303a && device.getProductId() == 0x1001) devices.add(device);
  if (devices.isEmpty()) { new AlertDialog.Builder(this).setMessage("Connect an Espressif USB Serial/JTAG root over USB OTG.").setPositiveButton("OK", null).show(); return; }
  String[] names = devices.stream().map(UsbDevice::getDeviceName).toArray(String[]::new);
  new AlertDialog.Builder(this).setTitle(full ? "Choose the root's radio" : "Choose root console").setItems(names, (dialog, index) -> {
   UsbDevice device = devices.get(index);
   if (manager.hasPermission(device)) connect(device);
   else {
    PendingIntent permission = PendingIntent.getBroadcast(this, 0, new Intent(this, UsbPermissionReceiver.class), PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    manager.requestPermission(device, permission);
   }
  }).show();
 }
 private void connect(UsbDevice device) { startForegroundService(new Intent(this, OrganizerService.class).putExtra("usbName", device.getDeviceName()).putExtra("fullRoot", fullRoot)); }
 public static final class UsbPermissionReceiver extends BroadcastReceiver {
  public void onReceive(Context context, Intent intent) {
   UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
   if (device != null && intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) context.startForegroundService(new Intent(context, OrganizerService.class).putExtra("usbName", device.getDeviceName()).putExtra("fullRoot", fullRoot));
  }
 }
 public final class Downloads {
  @JavascriptInterface public void save(String name, String encoded) {
   if (name == null || name.length() > 128 || !name.matches("[A-Za-z0-9_-]+\\.tet-setup") || encoded == null || encoded.length() > 90000) return;
   final byte[] bytes;
   try { bytes = android.util.Base64.decode(encoded, android.util.Base64.DEFAULT); }
   catch (IllegalArgumentException e) { return; }
   if (bytes.length == 0 || bytes.length > 65536) return;
   runOnUiThread(() -> {
    if (isFinishing() || isDestroyed() || pendingDownload != null || fileCallback != null) return;
    pendingDownload = bytes;
    Intent save = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/octet-stream").putExtra(Intent.EXTRA_TITLE, name);
    try { startActivityForResult(save, 3); }
    catch (android.content.ActivityNotFoundException e) { pendingDownload = null; Toast.makeText(MainActivity.this, "No document picker installed", Toast.LENGTH_LONG).show(); }
   });
  }
 }
 protected void onActivityResult(int request, int result, Intent data) {
  super.onActivityResult(request, result, data);
  if (request == 2 && fileCallback != null) {
   fileCallback.onReceiveValue(WebChromeClient.FileChooserParams.parseResult(result, data)); fileCallback = null;
  }
  if (request == 3 && pendingDownload != null) {
   byte[] bytes = pendingDownload; pendingDownload = null;
   if (result != RESULT_OK || data == null || data.getData() == null) { Toast.makeText(this, "Export cancelled", Toast.LENGTH_SHORT).show(); return; }
   android.net.Uri uri = data.getData();
   new Thread(() -> {
    String message;
    try (java.io.OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
     if (out == null) throw new java.io.IOException("Cannot open destination"); out.write(bytes); out.flush(); message = "Setup file saved";
    } catch (Exception e) { message = "Export failed: " + e.getMessage(); }
    String feedback = message; runOnUiThread(() -> Toast.makeText(this, feedback, Toast.LENGTH_LONG).show());
   }, "setup-export").start();
  }
 }
 protected void onResume() { super.onResume(); handler.post(refresh); }
 protected void onPause() { handler.removeCallbacks(refresh); super.onPause(); }
 protected void onDestroy() { if (fileCallback != null) { fileCallback.onReceiveValue(null); fileCallback = null; } pendingDownload = null; web.removeJavascriptInterface("BricksDownloads"); web.destroy(); super.onDestroy(); }
}
