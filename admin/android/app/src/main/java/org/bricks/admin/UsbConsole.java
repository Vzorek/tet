package org.bricks.admin;
import android.hardware.usb.*;
// ESP USB Serial/JTAG only. No USB descriptor changes, control requests or reset toggles.
public final class UsbConsole implements AutoCloseable {
 private final UsbDeviceConnection connection;
 private final UsbInterface iface;
 private final UsbEndpoint input, output;
 public UsbConsole(UsbManager manager, UsbDevice device) {
  if (device.getVendorId() != 0x303a || device.getProductId() != 0x1001) throw new IllegalArgumentException("Select an Espressif USB Serial/JTAG root");
  UsbInterface chosen = null; UsbEndpoint in = null, out = null;
  for (int i=0; i<device.getInterfaceCount(); i++) {
   UsbInterface candidate = device.getInterface(i); in = null; out = null;
   if (candidate.getInterfaceClass() != UsbConstants.USB_CLASS_CDC_DATA) continue;
   for (int j=0; j<candidate.getEndpointCount(); j++) {
    UsbEndpoint ep = candidate.getEndpoint(j);
    if (ep.getType() == UsbConstants.USB_ENDPOINT_XFER_BULK) { if (ep.getDirection() == UsbConstants.USB_DIR_IN) in = ep; else out = ep; }
   }
   if (in != null && out != null) { chosen = candidate; break; }
  }
  if (chosen == null) throw new IllegalArgumentException("No serial bulk interface");
  connection = manager.openDevice(device);
  if (connection == null) throw new IllegalStateException("USB permission or connection missing");
  if (!connection.claimInterface(chosen, true)) { connection.close(); throw new IllegalStateException("USB console is in use"); }
  iface = chosen; input = in; output = out;
 }
 public int transfer(boolean write, byte[] bytes, int timeout) { return connection.bulkTransfer(write ? output : input, bytes, bytes.length, timeout); }
 public void close() { connection.releaseInterface(iface); connection.close(); }
}
