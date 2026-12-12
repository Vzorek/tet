package org.bricks.admin;
import android.test.InstrumentationTestCase;
import java.io.*;
import java.net.*;
public final class HostTest extends InstrumentationTestCase {
 protected void setUp() throws Exception {
  super.setUp();
  if (android.os.Build.VERSION.SDK_INT >= 33) {
   try (android.os.ParcelFileDescriptor result = getInstrumentation().getUiAutomation().executeShellCommand("pm grant org.bricks.admin android.permission.POST_NOTIFICATIONS");
        FileInputStream input = new FileInputStream(result.getFileDescriptor())) {
    byte[] buffer = new byte[256]; while (input.read(buffer) != -1) { }
   }
  }
 }
 private int port = 18787;
 private String request(String command) throws Exception {
  HttpURLConnection c = (HttpURLConnection) new URL("http://127.0.0.1:" + port + "/api/workspace").openConnection();
  c.setConnectTimeout(2000); c.setReadTimeout(2000); c.setRequestMethod("POST"); c.setDoOutput(true);
  c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded"); c.setRequestProperty("X-Bricks-Admin", "1");
  c.getOutputStream().write(command.getBytes("UTF-8")); assertEquals(200, c.getResponseCode());
  ByteArrayOutputStream data = new ByteArrayOutputStream(); byte[] buffer = new byte[4096]; int n; try (InputStream input = c.getInputStream()) { while ((n = input.read(buffer)) != -1) data.write(buffer,0,n); }
  String response = data.toString("UTF-8"); c.disconnect(); return response;
 }
 public void testNativeHostPersistsAcrossRestart() throws Exception {
  File base = new File(getInstrumentation().getTargetContext().getCacheDir(), "host-test-" + System.nanoTime()); assertTrue(base.mkdirs());
  try {
   OrganizerService.nativeStart(base.getPath(), base.getPath(), 18787, null, false);
   assertTrue(request("op=list").contains("\"revision\":0"));
   assertTrue(request("op=save-setup&revision=0&id=&name=Android&game=test&assignments=020000000001").contains("\"revision\":1"));
   OrganizerService.nativeStop();
   OrganizerService.nativeStart(base.getPath(), base.getPath(), 18787, null, false);
   assertTrue(request("op=list").contains("Android"));
  } finally { OrganizerService.nativeStop(); }
 }
 private void waitStatus(String expected) throws Exception {
  for (int i=0; i<150; i++) { if (OrganizerService.status.equals(expected)) return; Thread.sleep(100); }
  fail("Expected " + expected + ", got " + OrganizerService.status);
 }
 public void testServiceSurvivesActivityAndRestarts() throws Exception {
  port = 8787;
  android.content.Context context = getInstrumentation().getTargetContext();
  android.content.Intent launch = new android.content.Intent(context, MainActivity.class).addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
  android.app.Activity activity = getInstrumentation().startActivitySync(launch);
  try {
   waitStatus("Ready");
   org.json.JSONObject state = new org.json.JSONObject(request("op=list")).getJSONObject("state");
   String name = "Service" + System.nanoTime();
   assertTrue(request("op=save-setup&revision=" + state.getInt("revision") + "&id=&name=" + name + "&game=test&assignments=020000000001").contains(name));
   getInstrumentation().runOnMainSync(activity::finishAndRemoveTask);
   getInstrumentation().waitForIdleSync();
   assertTrue(request("op=list").contains(name));
   context.stopService(new android.content.Intent(context, OrganizerService.class)); waitStatus("Stopped");
   activity = getInstrumentation().startActivitySync(launch); waitStatus("Ready");
   assertTrue(request("op=list").contains(name));
   java.net.HttpURLConnection page = (java.net.HttpURLConnection)new URL("http://127.0.0.1:8787/").openConnection();
   assertEquals(200, page.getResponseCode()); page.disconnect();
  } finally {
   android.app.Activity last = activity; getInstrumentation().runOnMainSync(last::finish);
   context.stopService(new android.content.Intent(context, OrganizerService.class)); waitStatus("Stopped");
  }
 }

 public void testDocumentExportUsesPicker() throws Exception {
  android.content.Context context = getInstrumentation().getTargetContext();
  MainActivity activity = (MainActivity)getInstrumentation().startActivitySync(new android.content.Intent(context, MainActivity.class).addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK));
  android.app.Instrumentation.ActivityMonitor monitor = null;
  try {
   waitStatus("Ready");
   File output = new File(context.getCacheDir(), "export-" + System.nanoTime() + ".tet-setup");
   android.content.IntentFilter filter = new android.content.IntentFilter(android.content.Intent.ACTION_CREATE_DOCUMENT);
   filter.addDataType("application/octet-stream"); filter.addCategory(android.content.Intent.CATEGORY_OPENABLE);
   monitor = getInstrumentation().addMonitor(filter,
       new android.app.Instrumentation.ActivityResult(android.app.Activity.RESULT_OK, new android.content.Intent().setData(android.net.Uri.fromFile(output))), true);
   activity.new Downloads().save("setup-1.tet-setup", "UwMA");
   for (int i=0; i<100 && output.length()!=3; i++) Thread.sleep(100);
   assertEquals(3L, output.length());
   try (FileInputStream input = new FileInputStream(output)) { assertEquals('S', input.read()); assertEquals(3, input.read()); assertEquals(0, input.read()); }
   assertEquals(1, monitor.getHits());
   activity.new Downloads().save("../bad.tet-setup", "UwMA");
   assertEquals(1, monitor.getHits());
  } finally {
   if (monitor != null) getInstrumentation().removeMonitor(monitor);
   getInstrumentation().runOnMainSync(activity::finishAndRemoveTask);
   context.stopService(new android.content.Intent(context, OrganizerService.class)); waitStatus("Stopped");
  }
 }

}
