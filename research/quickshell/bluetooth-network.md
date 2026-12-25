# Bluetooth and networking (src/bluetooth, src/network)

Read in full: every file in `src/bluetooth`, `src/network`, `src/network/nm` (sources, XML, CMake, module.md, manual tests), plus
`src/dbus/{properties,objectmanager,bus}.*` and `src/core/model.*`, which carry the cost. Paths are relative to the Quickshell root.
Outside sources were read as source files at the versions installed on this machine: NetworkManager (NM) 1.58.1, BlueZ 5.88 (its man
pages and source), Qt 6.12.1 `src/dbus`; plus Linux 6.12 `nl80211.c`, iwd 3.0 `doc/*-api.txt`, systemd 257 `org.freedesktop.network1`.
Nothing was built or run. "(inferred)" = reasoned from source, not reproduced. Counts come from reading code, not from profiling.

Size: bluetooth 1205 lines; network frontend 1042; NM backend 3454 including XML. Both modules are built by default (CMakeLists.txt:82-83).
There are no automated tests, only two manual QML pages.

---

## 1. What it does

### 1.1 Bluetooth (`Quickshell.Bluetooth`), over BlueZ on the system bus

| Type | API | Behind it |
|---|---|---|
| `Bluetooth` singleton | `defaultAdapter`, `adapters`, `devices` (bluez.hpp:63-76) | `org.bluez` ObjectManager at `/` |
| `BluetoothAdapter` | read: `name`, `state`, `adapterId`, `dbusPath`, `devices`. Read/write: `enabled`, `discoverable`, `discoverableTimeout`, `discovering`, `pairable`, `pairableTimeout` (adapter.hpp:63-89) | `org.bluez.Adapter1`: 8 properties, StartDiscovery, StopDiscovery, RemoveDevice |
| `BluetoothDevice` | read: `address`, `deviceName`, `icon`, `state`, `paired`, `bonded`, `pairing`, `batteryAvailable`, `battery`, `adapter`, `dbusPath`. Read/write: `name`, `connected`, `trusted`, `blocked`, `wakeAllowed`. Calls: `connect`, `disconnect`, `pair`, `cancelPair`, `forget` (device.hpp:61-122) | `org.bluez.Device1` (11 properties, 4 methods), `org.bluez.Battery1.Percentage` |

**There is no pairing agent.** Nothing in the module registers `org.bluez.Agent1`. The 0.2 changelog says so: "authenticated pairing has
not landed" (changelog/v0.2.0.md:29-31), and it still has not. Also missing: RSSI, device class, UUIDs, discovery filters, the
`Disconnected(reason)` signal, and the per-component batteries (left/right/case) that BlueZ 5.88 publishes as child objects.

### 1.2 Networking (`Quickshell.Networking`), over NetworkManager on the system bus

| Type | API | Behind it |
|---|---|---|
| `Networking` singleton | `devices`, `backend`, `wifiEnabled` (rw), `wifiHardwareEnabled`, `canCheckConnectivity`, `connectivityCheckEnabled` (rw), `connectivity`, `checkConnectivity()` (qml.hpp:84-114) | `org.freedesktop.NetworkManager`: 5 properties, 4 methods, 2 signals |
| `NetworkDevice` | `type`, `name`, `address`, `connected`, `state`, `networks`, `nmManaged` (rw), `autoconnect` (rw), `disconnect()` (device.hpp:23-54) | `.Device` |
| `WifiDevice` | + `scannerEnabled` (rw), `mode` (wifi.hpp:63-67) | `.Device.Wireless` |
| `WiredDevice` | + `network`, `linkSpeed`, `hasLink` (wired.hpp:20-29) | `.Device.Wired` |
| `Network` | `name`, `device`, `nmSettings`, `connected`, `known`, `state`, `stateChanging`; `connect()`, `connectWithSettings()`, `disconnect()`, `forget()`; signal `connectionFailed(reason)` (network.hpp:27-80) | aggregate of `.Connection.Active` + `.Settings.Connection` |
| `WifiNetwork` | + `signalStrength` (0-1), `security`, `connectWithPsk()` (wifi.hpp:22-39) | + `.AccessPoint` |
| `NMSettings` | `id`, `uuid`, `read()`, `write(map)`, `clearSecrets()`, `forget()` (nm/settings.hpp:27-50) | `.Settings.Connection` |

Not covered at all: VPN and WireGuard, mobile broadband, Bluetooth tethering, bridges (only device types Wifi and Ethernet are created,
nm/backend.cpp:139-143), IP addresses, DNS, BSSID, frequency, bit rate, traffic counters, metered state, hotspot creation (a TODO at
nm/wireless.cpp:139), hidden networks, and **which connection is the primary one**. `PrimaryConnection` appears nowhere, so a bar cannot
ask "am I on Wi-Fi or Ethernet right now?" and must guess by looping over devices. There is no NM secret agent.

---

## 2. How it works

### 2.1 Shared D-Bus pattern
- Each remote object gets a generated proxy plus a `DBusPropertyGroup`, which creates a **second** proxy for
  `org.freedesktop.DBus.Properties` on the same path (dbus/properties.cpp:119-142).
- Initial values come from `GetAll` (NM) or from the ObjectManager payload (BlueZ). Updates come from a `PropertiesChanged` match on that
  exact path. The interface name is checked only after delivery (properties.cpp:317), so every group on a path receives and decodes
  signals meant for its siblings.
- Writes are optimistic. The local value changes first, then `Set` is sent. On error it logs and **does not roll back**
  (properties.cpp:268-296; adapter.cpp:53-63, device.cpp:64-86, nm/backend.cpp:228-236, nm/device.cpp:179-189).

### 2.2 BlueZ
- The first use of the singleton connects, subscribes to InterfacesAdded/Removed, then calls GetManagedObjects (bluez.cpp:35-65,
  objectmanager.cpp:43-85). Objects are routed by path. Adapters and devices may arrive in either order, so a new adapter adopts devices
  that were seen earlier (bluez.cpp:94-100).
- `BluetoothDevice.state` is partly invented. BlueZ only has `Connected`, so Connecting/Disconnecting are set locally around our own calls
  (device.cpp:88-164). A connection started by another program never shows as "connecting". The same is true for `pairing` (device.cpp:166-200).
- Battery1 appears and disappears separately from the device; `batteryAvailable` tracks that (device.cpp:247-287).
- Discovery: `discovering = true` calls StartDiscovery with no filter (adapter.cpp:71-77, 132-156).

### 2.3 NetworkManager
- Start: proxy, `GetAll` on the manager, `GetAllDevices`. For **every** NM device, including lo, docker bridges and veths, a temporary
  proxy reads `DeviceType` (backend.cpp:118-168).
- Wi-Fi device: `GetAll` on Device, `GetAll` on Wireless, then subscribe to AccessPointAdded/Removed, then GetAllAccessPoints
  (wireless.cpp:40-93, 179-199). Subscribing before listing is correct.
- Every access point gets an `NMAccessPoint` (Ssid, Strength, Flags, WpaFlags, RsnFlags, Mode; accesspoint.hpp:80-86), loaded by its own `GetAll`.
- Access points are grouped by SSID string into an `NMWirelessNetwork` (wireless.cpp:103-113). The reference AP is the active one, otherwise
  the strongest (network.cpp:213-237).
- Profiles come from each device's `AvailableConnections`, one `NMSettings` per path **per device** (nm/device.cpp:134-175).
- A network is *visible* if scanning is on, or it is active, or it has a saved profile (wireless.cpp:239-242). Only visible networks reach the
  script. The objects exist either way.
- **Scanning**: `scannerEnabled` runs a single-shot timer at 10001 ms, held back by both NM's `LastScan` and our last request
  (wireless.hpp:86, wireless.cpp:155-177). The odd extra millisecond sits just past a 10 s limit; NM 1.58 instead delays requests itself:
  8 s while activated, 1.5 s otherwise (nm-device-wifi.c `_scan_kickoff`).
- **Connecting**: a saved profile → `ActivateConnection`. Otherwise `AddAndActivateConnection` with an empty map and the AP path, and NM fills in the rest
  (network.cpp:264-275). With a password: update the existing profile's psk, wait for the reply, then activate; or add a new profile
  with just the psk (network.cpp:277-307).
- **Failure reporting** is a workaround worth knowing. The active connection only says "device disconnected", so the code remembers the
  device's last failure reason and combines the two (nm/device.cpp:79-85, network.cpp:124-138). With no agent registered, NM reports
  `NO_SECRETS` for both a missing and a wrong password (according to Quickshell's docs, wifi.hpp:30-31). The documented flow is therefore: call `connect()`, wait for `connectionFailed(NoSecrets)`, prompt,
  call `connectWithPsk()` (network.hpp:47-51, wifi.hpp:30-38).
- **Security type** is not a property of an AP. It is worked out from device capabilities + AP flags + WPA flags + RSN flags, most secure first, mirroring libnm
  (utils.cpp:55-228). Minnow needs this logic too, written from the libnm documentation and not from this file.
- **Connectivity** is a pass-through of NM's property. NM does the HTTP probing (default every 300 s, NetworkManager.conf(5)). Quickshell only triggers a re-check.

### 2.4 Fixes the authors had to add
| Fix | Lesson |
|---|---|
| `ead3b00`: use-after-free when an AP or profile vanishes. The handler must update state first and emit last, because the emit deletes `this` (network.cpp:73-80, 242-248) | Do not hang lifetimes on chains of "destroyed" signals |
| `0f9939c`: state broke after NM restarted; a service watcher was added | Name-owner handling belongs in the base layer |
| `052059f`: profiles without `mode` were ignored; missing means infrastructure (wireless.cpp:127-128) | NM omits default values. Missing is not invalid |
| `8fd0e25`: the profile's security overrode the AP's, and open networks showed as Unknown | Trust what the AP announces first; no security group means open |
| `1644ed5`: do not try to power on an rfkilled adapter (adapter.cpp:56-59) | rfkill needs its own state and message |
| Manual decoding of nested D-Bus types in settings (utils.cpp:258-285) | A general settings editor is a large type-mapping job |

---

## 3. Cost

### 3.1 Per-object cost (counted from the code)

| Remote object | QObjects | Match rules | Calls at start |
|---|---|---|---|
| Wi-Fi access point | 6 (object, property group, 2 proxies, 2 owner watchers) | 1 | 1 GetAll |
| Wi-Fi network (SSID) | 2 (backend + frontend twin) | 0 | 0 |
| Saved profile, per device | 6, plus the whole settings map | 2 | 2 (GetAll + GetSettings) |
| Active connection | 6 | 2 | 1 |
| Wi-Fi device | 13 + scan timer | 4 | 4 (type, 2 × GetAll, AP list) |
| Any other NM device (veth, bridge, lo) | temporary proxy only | 0 | 1 |
| Bluetooth device | 7, or 11 with a battery | 1 | 0 (values come with the object) |

The watchers come from Qt: every `QDBusAbstractInterface` for a well-known name creates a `QDBusServiceWatcher`
(qdbusabstractinterface.cpp `initOwnerTracking`).

Worked example, one Wi-Fi device, 60 access points, 5 saved profiles in range, connected:
2 + 4 + 60 + 10 + 1 = **77 round trips and about 360 QObjects for access points alone**, on first touch of `Networking`.

**The profile GetAll is pure waste.** `NMSettings` declares a property group with no properties bound to it (settings.hpp:76) but still subscribes
and calls GetAll (settings.cpp:67-68).

### 3.2 The main finding: an indicator pays for the whole picker
`registerAccessPoints()` runs unconditionally when the device loads (wireless.cpp:84). `scannerEnabled` only controls *requesting scans*
and *visibility*. A config that just shows the current SSID still mirrors every access point in range and receives their signals for as
long as the shell runs. Both backends are function-local statics that are never destroyed (bluez.cpp:23-26, qml.cpp:47-50), so touching
the API once costs until exit, even if the widget is gone.

### 3.3 Signal traffic
- **Per scan, at least one PropertiesChanged per access point seen.** wpa_supplicant signals `Age` on every sighting (notify.c `wpas_notify_bss_seen`, 2.11), NM turns that into `LastSeen`, and it emits without comparing against the
  previous value (nm-wifi-ap.c `nm_wifi_ap_set_last_seen`, nm-dbus-manager.c `_nm_dbus_manager_obj_notify`). Quickshell does not use LastSeen but still
  receives, decodes and discards it. With 60 APs and a scan roughly every 10 s that is around 6 signals per second on average, arriving in bursts.
- **Connected and not scanning is quiet.** NM does not run periodic scans while activated (nm-device-wifi.c `_scan_notify_allowed`). It polls the current AP
  every 6 s and emits `Strength` and `Bitrate` only if they changed (`periodic_update`). So an idle indicator should see at most 2 signals
  per 6 s, one of which (Bitrate) a match rule with `arg0` = interface name can drop inside the bus daemon.
- **Disconnected**: NM scans by itself with back-off from 3 s to 120 s (SCAN_INTERVAL_SEC_*), so AP traffic continues with no picker open.
- **Strength handling is O(n) per signal.** Each change on any AP of an SSID walks and copies the AP list (network.cpp:223, 250). An office SSID with many
  APs makes each scan quadratic.
- **Opening a picker inserts networks one at a time**, each emitting `valuesChanged` (core/model.hpp:85-97). The project's own test page re-sorts the whole
  list on every such change (test/manual/network.qml:145-154).
- **Bluetooth discovery**: BlueZ sends RSSI changes of 8 dB or more (device.c `RSSI_THRESHOLD`) plus advertisement data changes, for every nearby device. None of
  them are tracked, all are decoded (properties.cpp:193-205). Each discovered device becomes a full object, and unpaired ones linger 30 s by default
  (main.conf `TemporaryTimeout`). GetManagedObjects also returns every GATT service and characteristic of connected BLE devices; these are decoded and dropped.

### 3.4 Blocking and threads
- Qt's `connectSignal` uses `Qt::BlockingQueuedConnection` to the D-Bus thread (qdbusintegrator.cpp `addSignalHook`). Creating one access point costs the UI
  thread **three blocking hand-offs** (two owner watchers and one PropertiesChanged). 60 APs = 180, before any data arrives.
- The first proxy for a name does a synchronous GetNameOwner on the UI thread (`getNameOwner`).
- Battery1 uses the dynamic `QDBusInterface` (device.cpp:253-259), whose constructor does a **synchronous Introspect of bluetoothd** (qdbusinterface.cpp →
  `findMetaObject`). It is cached per interface name, so it happens once, but it can stall the bar at start or when the first headset connects.
- `AddMatch` errors are ignored (`q_dbus_bus_add_match(..., nullptr)`). The reference dbus-daemon allows 512 match rules per connection on the system bus by
  default (/usr/share/dbus-1/system.conf:127). Per-object rules can reach that in very dense places, and updates would then stop
  silently (inferred). This machine uses dbus-broker, which has different limits.

---

## 4. The backend split: it does not pay for itself

- `NetworkBackend` has exactly one virtual function, `isAvailable()` (qml.hpp:16-24). The rest is wired by hand with signal connections and property bindings
  inside `Networking`'s constructor, which hard-codes `NetworkManager` (qml.cpp:21-45).
- NM leaks through the "neutral" side: `Network.nmSettings`, `connectWithSettings(NMSettings*)`, `NetworkDevice.nmManaged`, and `network.hpp` includes
  `nm/settings.hpp` (network.hpp:11, 34, 56; device.hpp:45). The two static libraries link to each other (network/CMakeLists.txt:24, nm/CMakeLists.txt:94).
- The price is two objects per device and per network with every property bound across, and enum casts that work only because the numbers match
  (network.cpp:117, qml.cpp:35).
- A second backend would need a rewrite anyway: scan ownership, passphrase prompts and grouping differ (section 6).

**For Minnow**: one plain data model (structs + "changed" flags) that a provider fills in. No twin objects. Keep the provider interface small and
event-based: `status`, `scan(lease)`, `connect(request) → result`, `forget`, `set_radio`. Write it for NM first; do not build the abstraction before a second provider exists.

---

## 5. What an indicator needs, and what a picker needs

| | Indicator (always on) | Wi-Fi picker (only while open) |
|---|---|---|
| Shows | wired/Wi-Fi/none, name, signal bars, connecting, captive portal, VPN on/off | all SSIDs, signal, security, saved, active, connect/forget, password prompt |
| NM objects | manager, primary active connection, its device, current AP: **about 4** | everything under the Wi-Fi device: APs + profiles |
| Calls | about 4 GetAll | **1** GetManagedObjects at `/org/freedesktop` |
| Match rules | about 4, each with path + `arg0` interface | 1 PropertiesChanged with `path_namespace` + InterfacesAdded/Removed |
| Updates | on change; signal at most every 6 s from NM | per scan; batch into one script callback per loop turn |
| Properties needed | `State`, `Connectivity`, `PrimaryConnection`, `PrimaryConnectionType`, `ActivatingConnection`, `WirelessEnabled`; active: `Id`, `Type`, `Vpn`, `State`; device: `ActiveAccessPoint`; AP: `Ssid`, `Strength` | AP: `Ssid`, `Strength`, `Flags`, `WpaFlags`, `RsnFlags`, `Frequency`, `HwAddress`; profiles: id, ssid, timestamp |

Notes:
- NM exports a standard ObjectManager at `/org/freedesktop` (nm-dbus-manager.c:29, `OBJECT_MANAGER_SERVER_BASE_PATH`). One call replaces the 77 above. The reply
  also contains unrelated objects, so decode selectively.
- Follow the current AP through `Device.Wireless.ActiveAccessPoint`. `ActiveConnection.SpecificObject` does not change after roaming (NM D-Bus XML).
- NM's docs recommend `State` for a connection indicator and `Connectivity` only for the portal case. Quickshell exposes only `Connectivity`.
- Quantise signal to the number of bars in C++, so a 2 % change never wakes Lua or causes a redraw.
- The picker is a **lease**: the script holds a scan object, scanning and AP tracking stop when it is released, collected, or its window closes.

---

## 6. Other backends

| | iwd (standalone) | systemd-networkd | Kernel only (rtnetlink + nl80211) |
|---|---|---|---|
| Indicator | Yes | Yes for link and online state; no SSID | **Yes, on any setup** |
| Picker | Yes, and simpler than NM | No; it has no Wi-Fi scanning or joining API | No; starting a scan needs admin rights |
| Realistic? | Yes, later | As a status source only | Good fallback for "no NM" |

- **iwd** suits Minnow better than NM does. Networks are already grouped by SSID and type; `GetOrderedNetworks()` returns the sorted list with signal in one call, to be
  read when `Scanning` goes false; and `RegisterSignalLevelAgent` calls back only when RSSI crosses thresholds you choose, which the docs describe as a trade-off
  against wakeups. Costs: a passphrase **agent is mandatory** (`Connect` fails with `NoAgent`), only one signal agent may exist system-wide, WEP is unsupported,
  and there is no Ethernet and no connectivity check. NM can also use iwd as its Wi-Fi backend, and those users are already covered by an NM provider.
- **systemd-networkd** (`org.freedesktop.network1`) offers `OperationalState`, `OnlineState`, address states, `Describe` JSON, renew and reconfigure.
  Quickshell has an open request for it (issue #1366).
- **Kernel only**: `GET_INTERFACE` returns the SSID, `GET_STATION` the signal, `GET_SCAN` cached results; none carry an admin flag, while `TRIGGER_SCAN` and
  `SET_CQM` (signal thresholds) do (Linux 6.12 nl80211.c:16835-17253). Connect, roam and disconnect arrive on the `mlme` multicast group. So changes are pushed,
  but signal must be polled; do that slowly and only while the bar is visible. It cannot see portals, VPN names, "connecting" or saved networks.

**Order**: NM in v1. Kernel-only indicator as a cheap fallback after that. iwd picker third. networkd only as part of the fallback.

---

## 7. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Network status (type, name, signal, portal, VPN) | **CHANGE** | Needed by almost every bar. Make it a small separate tier built on `PrimaryConnection`; Quickshell has no such thing |
| Wi-Fi list and scanning | **CHANGE** | Needed, but behind a lease, via ObjectManager, delivered in batches |
| Connect with password, forget, disconnect | **CHANGE** | Keep the feature. Return a result per call, map errors properly, do not save unproven profiles |
| Secret agent (enterprise, VPN, wallet-stored) | **LATER** | Separate opt-in object. v1 reports "password required" as Quickshell does |
| `NMSettings.read/write` | **STRIP** | Large type mapping, loses data, reads like a settings app. Offer the raw D-Bus API or `nmcli` |
| Connectivity state, `checkConnectivity()` | **KEEP** | One property and one call, almost free |
| `connectivityCheckEnabled` write, `nmManaged`, adapter/device `autoconnect` | **STRIP** | System-wide admin settings, not shell features |
| Wired devices | **CHANGE** | Fold into network status; link speed on request |
| Hotspot, hidden networks, traffic counters, IP address | **LATER** | Real requests (PRs #922, #958, #988), not needed for v1. Read counters from the kernel, not NM |
| Backend split as built | **STRIP** | Doubles objects, abstracts nothing |
| Bluetooth adapter: power, state | **KEEP** | Small; handle Blocked and stuck transitions |
| Bluetooth devices: list, connect, battery, forget | **KEEP** | Core to every shell. Use one match for all objects |
| Discovery | **CHANGE** | Lease with timeout, filter, RSSI for sorting |
| Pairing | **CHANGE** | Needs an agent. Without one, passkey devices fail |
| Discoverable/pairable timeouts, `wakeAllowed`, `blocked`, adapter rename | **STRIP** | Settings-app features |
| iwd, kernel-only and networkd providers | **LATER** | Section 6 |

---

## 8. Traps

### Confirmed by Quickshell's tracker (github.com/quickshell-mirror/quickshell)
1. **NM starts after the shell → networking is dead until the shell restarts** (#1610, open). The constructor deletes the backend, and its new watcher with it
   (qml.cpp:23-44). Bluetooth has the same flaw: no owner watch at all (bluez.cpp:61-64; PR #1588), which also hits late `bluetoothd` starts.
2. **Pairing with a passkey fails with "Did not receive a reply"** (#417, open). No agent, and no call timeout is set anywhere in the module, so
   `Pair()` gets libdbus's default (25 s) while BlueZ allows bonding 2 minutes (adapter.c `BONDING_TIMEOUT`). After the timeout `pairing` goes false while BlueZ is still pairing.
3. **Crash when Wi-Fi is turned off** (#1195, open, version 0.3.1). The networks list held the same network twice and a freed one. The reporter could not find the cause.
   Structurally: inserts are not checked for duplicates, removal takes out the first match only (core/model.hpp:85-118), and a network deleted while invisible is not removed
   from the list (wireless.cpp:251-257). NM removes all APs in one burst on rfkill, which also re-runs every binding once per removal.
4. **Adapter stuck on "Enabling"** after suspend or re-plug (PRs #1156, #1372, open). The snapshot in InterfacesAdded is taken as final, and the change that completes it can arrive
   before the per-object match is installed. **One `path_namespace` match installed before listing removes this race.**
5. Several open crash reports on Bluetooth headset disconnect (#1277, #1549). I did not trace them.

### Found by reading (inferred, not reproduced)
6. **False "wrong password" events.** `lastFailReason` is set on failure and never cleared (nm/device.cpp:82). NM reports "device disconnected" for any non-user cause, such as
   suspend or profile deletion (nm-act-request.c `device_state_changed`). A later suspend can then emit `connectionFailed(NoSecrets)` for an old failure.
7. **Many failures are silent.** `connectionFailed` fires for only 5 device reasons. DHCP failure, for example, emits nothing, and `Unknown` is documented but never sent
   (network.cpp:124-138, enums.hpp:74). Errors from the activate calls themselves (permission denied, bad profile) are only logged (backend.cpp:200, 219).
8. **A wrong password leaves a saved profile behind**, since `AddAndActivateConnection` writes to disk by default. The network then shows as `known`. NM's
   `AddAndActivateConnection2` accepts `persist: "memory"`; save after success.
9. **Same SSID, different security, merged into one network** (wireless.cpp:108). Key on SSID bytes + security. SSIDs are bytes, not text; the QString
   conversion can merge or garble non-UTF-8 names.
10. **`known` means "saved and in range"**, because profiles come from `AvailableConnections`. Saved networks that are out of range do not exist here (PR #1238 addresses this).
11. **Duplicate device race.** Registration is checked before an asynchronous type read (backend.cpp:119, 137), so DeviceAdded and the initial list can both create the same device.
    Most likely while NM is starting.
12. **Wall-clock timers.** Scan throttling uses `QDateTime::currentDateTime` (wireless.cpp:156-171). A backwards clock step can delay scans by the size of the step. Use CLOCK_BOOTTIME, which `LastScan` already uses.
13. **Scanning never stops by itself**, and failed RequestScan replies are dropped (wireless.cpp:169), so with Wi-Fi off the timer keeps firing every 10 s.
14. **Discovery is shared.** BlueZ stops only when all clients stop, and `Discovering` is global. If another program is discovering, Quickshell never opens its own session
    (adapter.cpp:133), so the list dies when that program quits.
15. **`defaultAdapter` is random with two adapters**: first inserted, from a QHash with per-process ordering (bluez.cpp:30-33, dbus_objectmanager_types.hpp:10).
16. **Settings round trip corrupts binary values.** `read()` turns all byte arrays into UTF-8 (utils.cpp:467-470), including MAC and IPv6 addresses, and `write()` lacks the
    `802-11-wireless` MAC and BSSID keys (utils.cpp:292-296). The manual test page's read-edit-write does exactly this.
17. **Null dereference** if BlueZ vanishes while an adapter is being created: the pointer is cleared, then `isValid()` uses it (adapter.cpp:39-43, adapter.hpp:95).
    The device class checks for this (device.hpp:124).
18. After NM stops, `connectivity` and `wifiEnabled` keep their last values (backend.cpp:246-259).
19. `PowerState` is marked experimental in BlueZ's docs and may be missing on older versions. The enum default is `Disabled`, so a missing value looks like "off" (adapter.hpp:23, 162). Fall back to `Powered`.
20. BlueZ `Battery1.Percentage` is optional: the interface can exist with no value. Quickshell would show 0 %.

---

## 9. Lua API notes

Where the QML API misleads:
- `Bluetooth.devices` and `adapter.devices` are documented as "connected" devices (bluez.hpp:74, adapter.hpp:83). They contain every known device, including ones only seen nearby.
- `scannerEnabled` is documented as "True when currently scanning" (wifi.hpp:63). It is a request, and it also silently changes what `networks` contains; the `networks` docs do not mention that.
- `connected`, `state` and `stateChanging` overlap. States are integers, so `state == "Connected"` is always false with no warning.
- `connect()` returns nothing. The result is a signal that may never come (trap 7), and trying first *without* a password is a convention explained in a doc note.
- Device and network subtypes need a `type` check before reading fields. Many fields only mean something for one subtype.
- `battery` is 0-1, only valid if a second property is true. `signalStrength` is 0-1 while NM gives 0-100.

Suggested shape (names are placeholders):

```lua
-- Tier 1: cheap, always available. Plain values, all documented with their full set.
local s = minnow.network.status
s.kind          -- "wifi" | "ethernet" | "other" | "none"
s.state         -- "connected" | "connecting" | "disconnected" | "unavailable"
s.name          -- "Home" or nil
s.signal        -- 0..100, or nil when not on Wi-Fi
s.internet      -- "full" | "portal" | "limited" | "none" | "unknown"
s.vpn           -- true | false

-- Tier 2: costs scans and memory. Exists only while you hold it.
local scan = minnow.wifi.scan {
  interval  = 15,                       -- seconds; stops when the window closes
  on_change = function(networks) end,   -- one call per scan, sorted: active, saved, strongest
}
-- networks[i] = { ssid="Home", signal=72, security="wpa2", saved=true, active=false, id="..." }
scan:stop()

-- Every action reports exactly one result.
minnow.wifi.connect({ id = n.id, password = "..." }, function(ok, err) end)
-- err: "password_required" | "password_rejected" | "timeout" | "not_found" | "no_address" | "denied" | "cancelled" | "failed"

-- Bluetooth: same pattern.
minnow.bluetooth.powered = true
local find = minnow.bluetooth.discover { timeout = 60, on_change = function(devices) end }
dev:pair { on_confirm = function(code, reply) reply(true) end, on_done = function(ok, err) end }
dev.battery     -- 0..100 or nil
```

Rules that make this easy for people and AI agents:
1. Strings for states, `nil` for "not applicable". No parallel `xAvailable` flags.
2. Lists are plain tables given to the callback, never live objects that can disappear under the script.
3. Expensive things are objects you hold; cheap things are values you read. The docs state the cost of each.
4. Every action has one callback with `ok, err`, and the page lists every `err`.
5. If the service is missing, reads give `"unavailable"`, and it recovers by itself when the service starts.

The pairing agent should be registered without asking to be the default agent. BlueZ then uses it for pairings Minnow starts and leaves the user's other agent alone. Incoming pairing requests need the default agent: LATER.

---

## 10. Requirements for Minnow's D-Bus layer
One match rule per service with `path_namespace` for list views; path + `arg0` for the small tier. Subscribe before listing. Owner tracking built in, both for "not there yet" and "restarted". Explicit
timeouts per call (pairing needs over 2 minutes). No blocking calls. Changes merged so Lua runs at most once per loop turn. Writes roll back on error. Passwords never logged. This matches the needs in `dbus-tray.md`.

## Not verified
- No profiling: RAM, wakeups and start time are not measured. The signal rates in 3.3 are calculated from source, not captured.
- Every trap in the second list is from reading. The tracker items were read as reports, not reproduced; #802 (Wi-Fi reconnect loop after disconnect, closed as not planned) has no known cause.
- libdbus's 25 s default is from memory; #417's error text is consistent with it.
- Unprivileged nl80211 access was read from kernel source, not tried.
