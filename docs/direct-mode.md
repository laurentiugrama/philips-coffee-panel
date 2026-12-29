# Direct mode

> Direct mode is experimental. Home Assistant mode is the tested path.

The panel talks to the machine's ESPHome device over the ESPHome native API (TCP port 6053), the same way Home
Assistant does. No Home Assistant and no change to the machine's configuration are needed.

## Set up

1. Put the machine and the panel on the same network.
2. In the machine's ESPHome YAML find the API encryption key:

   ```yaml
   api:
     encryption:
       key: "your-base64-key"
   ```

3. In the panel setup or the web settings choose **Direct** and enter the device's host name
   (`<name>.local`) or IP address, with `:port` if it is not 6053.
4. Enter the key. Leave it empty only if the device has no encryption.

Encryption is recommended: without it, anyone on your network can operate the machine.

## Limits

- Counts and history live on the panel: daily values for 30 days, monthly values for 12 months. A factory reset,
  ticking "Erase device" in the web installer, or flashing the merged image erases them.
- Drinks made while the panel is off or disconnected are not counted.
- Nothing is counted into a day until the panel has the time from the network (SNTP).
- A drink stopped within 10 seconds is not counted.
- Your ESPHome version limits how many API clients can connect at once. Keep one slot free for the panel.
- Counts start at zero: the panel cannot read history from the device.
- Entity mapping in the web settings uses the device's object ids (for example `make_espresso`).
- The connection to the device is encrypted only when the device has an API key.
