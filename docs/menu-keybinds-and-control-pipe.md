# VISE Menu Key Bindings & Local Control Pipe

`vise-menu.asi` supports two complementary ways to trigger menu rows without navigating menus manually:

1. **Per-Row Menu Key Bindings** — Bind any action, toggle, slider, or choice row (including dynamic rows registered by C++ `.asi` plugins and `.luau` scripts) to a keyboard key or `Ctrl` / `Alt` / `Shift` chord.
2. **Opt-In Local Control Pipe** — Drive the exact same menu rows from a Stream Deck, macro pad, AutoHotkey script, or local companion tool over a user-scoped Windows Named Pipe (`\\.\pipe\VISE-Menu-Control`), with **zero open TCP ports**.

Both features are **disabled by default** so fresh installs never collide with game keys, Kerosene, or other mods, and never expose an IPC endpoint unless you opt in.

---

## 1. Per-Row Menu Key Bindings

### Binding, Rebinding, and Clearing

- **Bind any row:** Open `vise-menu` (`Insert` / `F4`), highlight any executable row (action, toggle, slider, or choice), and press **`Ctrl+K`**. Press the desired key or modifier chord (`Ctrl+F9`, `Ctrl+Shift+F10`, `Alt+Num5`, etc.).
- **Cancel or clear during capture:** Press **`Esc`** to cancel or **`Delete`** to clear the row's binding. The capture prompt stays active until the key is released so the keystroke never leaks into menu navigation.
- **Manage in Settings:** Open **Settings → Key Bindings**:
  - Toggle **Enable Key Bindings** (`Off` by default).
  - Highlight any bound row and press **`Enter`** to cycle its condition (**Always** / **On foot only** / **In a vehicle only**).
  - Highlight any bound row and press **`Ctrl+K`** to **rebind** it in place.
  - Press Secondary (**`F7`**, **`X`**, or **`Square`**) to clear a single binding, or press **Remove All Key Bindings** twice within 3 seconds to wipe the list.

### Stable Row IDs (Built-In, Luau, and C++ Plugins)

Every row gets a stable, untranslated ID of the form `<page_id>/<slug>` (for example `self/god_mode`, `wanted/never_wanted`, `self/heal_full_armor`).

- **Language-independent:** IDs are computed from the English label or explicit extension ID before localization, so switching UI languages never breaks saved bindings.
- **Dynamic extension rows:**
  - **C++ `.asi` plugins** (`vise_menu_get_ext_v1`): rows under a registered submenu `page_id` use `ext_<page_id>/<slug>` (or `extensions/<slug>` for root items), anchored to their registration identifier so calling `set_label()` at runtime does not break saved binds.
  - **Luau scripts** (`%LOCALAPPDATA%\VISE\custom_menu.json`): rows use `ext_<menu_id>/<item_id>`, anchored to each item's `"id"` field.
- **Safety rules:**
  - Bound keys fire **once per press** only when the menu, search bar, and text prompts are closed and the game window has focus.
  - `Alt+F4`, menu toggle keys (unless paired with `Alt`), active Quick Hotkeys, `Esc`, `Enter`, `Delete`, and duplicate chords are refused.
  - Pages addressed by dynamic list index (`obj_inspect_*`, `model_nearby_act_*`) cannot be bound.
- **Persistence:** Up to 64 bindings are persisted under `"row_key_bindings"` in `vise-menu-settings.json` next to `vise-menu.asi` (or `%LOCALAPPDATA%\VISE\vise-menu-settings.json`).

---

## 2. Opt-In Local Control Pipe (Stream Deck & Macro Pads)

### Security Model

- **Disabled by default:** Set `"control_pipe_enabled": true` under `"ui"` in `vise-menu-settings.json`, or toggle **Settings → Key Bindings → Local Control Pipe (Stream Deck)** in-game (takes effect immediately, no restart required).
- **Local-only Windows Named Pipe:** `\\.\pipe\VISE-Menu-Control` — zero TCP/UDP sockets and zero network listeners.
- **Kernel & DACL isolation:**
  - Created with `PIPE_REJECT_REMOTE_CLIENTS` (blocks SMB/network clients in the Windows kernel).
  - Created with `FILE_FLAG_FIRST_PIPE_INSTANCE` (single instance; prevents local pipe squatting).
  - Secured with a protected current-user-only DACL (`D:P(A;;GA;;;<USER_SID>)`) built via runtime-loaded `advapi32.dll`. If constructing the DACL fails for any reason, the pipe **fails closed** and refuses to start.
- **Non-blocking execution:** Pipe I/O runs on a dedicated overlapped worker thread and hands validated requests to the menu tick through a bounded queue (`16` slots max, `4096`-byte max request line). Idle frames incur a single atomic check (zero frame stalls), and the pipe tears down cleanly on disable or plugin unload.

### Line-Delimited JSON Protocol

Send one compact JSON object per line (`\n`-terminated, max `4096` bytes). Every response is one JSON object followed by `\n` with `"ok": true` or `"ok": false, "error": "..."`.

| Command | Request Example | Behavior |
| :--- | :--- | :--- |
| `ping` | `{"cmd":"ping"}` | Health check (`protocol_version`, `plugin`). |
| `status` | `{"cmd":"status"}` or `{"cmd":"status","row_id":"self/god_mode"}` | Returns `menu_open`, `current_page`, `natives_ready`, `binds_enabled`, `bind_count`, `god_mode`, `never_wanted`, `wanted_level`, `in_vehicle`, `noclip`, `freecam`, and optional `"row"` details. |
| `list_rows` | `{"cmd":"list_rows","page":"self","bindable_only":true,"limit":100,"offset":0}` | Lists rows with stable `id`, `page`, `label`, `kind`, `bindable`, live `value`, and active `hotkey`. Omit `"page"` to scan core pages plus all registered C++/Luau extension submenus (`ext_*`). |
| `list_binds` | `{"cmd":"list_binds"}` | Lists `enabled` and all configured row key bindings. |
| `invoke` | `{"cmd":"invoke","row_id":"self/heal_full_armor"}` | Runs any bindable row through the same path as a key binding (toggles flip, actions run, sliders apply, choices step) and shows a toast. |
| `toggle` | `{"cmd":"toggle","row_id":"self/god_mode","value":true}` or `{"cmd":"toggle"}` | With `row_id`: flips or idempotently sets a toggle row (returns `value` and `changed`). Without `row_id`: toggles (or sets) the menu open/closed. |

Common error codes: `empty_request`, `request_too_large`, `malformed_json`, `missing_cmd`, `unknown_command`, `missing_row_id`, `invalid_row_id`, `invalid_value`, `page_not_found`, `not_found`, `not_bindable`, `not_a_toggle`, `busy`, `busy_key_capture`, `timeout`, `shutting_down`.

---

## 3. Quick Client Examples (PowerShell, Python, Node / Stream Deck)

### PowerShell (One-Liner Test)

```powershell
function Invoke-ViseMenuPipe([string]$JsonLine) {
    $pipe = [System.IO.Pipes.NamedPipeClientStream]::new('.', 'VISE-Menu-Control', [System.IO.Pipes.PipeDirection]::InOut)
    try {
        $pipe.Connect(1000)
        $writer = [System.IO.StreamWriter]::new($pipe, [System.Text.UTF8Encoding]::new($false), 4096, $true)
        $reader = [System.IO.StreamReader]::new($pipe, [System.Text.UTF8Encoding]::new($false), $false, 4096, $true)
        $writer.WriteLine($JsonLine)
        $writer.Flush()
        return $reader.ReadLine()
    } finally {
        $pipe.Dispose()
    }
}

Invoke-ViseMenuPipe '{"cmd":"status"}'
Invoke-ViseMenuPipe '{"cmd":"list_rows","page":"self","bindable_only":true}'
Invoke-ViseMenuPipe '{"cmd":"toggle","row_id":"self/god_mode","value":true}'
```

### Python (Macro Pad / Companion Script)

```python
import json

def send_vise_cmd(payload: dict) -> dict:
    with open(r"\\.\pipe\VISE-Menu-Control", "r+b", buffering=0) as pipe:
        pipe.write((json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8"))
        line = b""
        while not line.endswith(b"\n"):
            chunk = pipe.read(1)
            if not chunk:
                break
            line += chunk
        return json.loads(line.decode("utf-8"))

print(send_vise_cmd({"cmd": "status"}))
print(send_vise_cmd({"cmd": "invoke", "row_id": "self/heal_full_armor"}))
```

### Node.js (Stream Deck SDK Action)

```js
const net = require("node:net");

function sendViseCommand(payload) {
  return new Promise((resolve, reject) => {
    const sock = net.createConnection("\\\\.\\pipe\\VISE-Menu-Control");
    let buf = "";
    sock.once("connect", () => sock.write(JSON.stringify(payload) + "\n"));
    sock.on("data", (chunk) => {
      buf += chunk.toString("utf8");
      const nl = buf.indexOf("\n");
      if (nl !== -1) {
        sock.end();
        resolve(JSON.parse(buf.slice(0, nl)));
      }
    });
    sock.once("error", reject);
  });
}

// Example: sync a Stream Deck toggle button LED with God Mode
sendViseCommand({ cmd: "toggle", row_id: "self/god_mode" }).then(console.log);
```

---

## 4. C++ Plugin Extension ABI 1.3 (`vise_menu_ext_v1`)

Third-party C++ `.asi` plugins can also drive or query menu rows directly via `vise_menu_get_ext_v1()` (`VISE_MENU_EXT_ABI_MINOR >= 3`, size-checked):

- `ext->run_row(const char* row_id)` — queues a stable row ID onto the menu tick through the same path as a key binding.
- `ext->get_row_toggle_state(const char* row_id, int32_t* out_enabled)` — reads a toggle row's live boolean state (`0` or `1`) without duplicating trainer internals.

See [plugins/vise-menu/README.md](../plugins/vise-menu/README.md) for general `vise-menu` controls and build instructions.
