# Wardrobe and clothing store SDK

`scripts/lib/wardrobe_shop.luau` registers custom clothing in the game's own wardrobe and clothing store. A mod describes an item and a shop; the helper calls the natives in [Mod clothing in the game's own wardrobe and clothing stores](../native-wardrobe-store.md).

```luau
local WardrobeShop = require("wardrobe_shop")
```

Source: [`scripts/lib/wardrobe_shop.luau`](../../scripts/lib/wardrobe_shop.luau).
A two-item pack: [`scripts/examples/wardrobe_shop_demo.luau`](../../scripts/examples/wardrobe_shop_demo.luau).

The worn mesh and the menu icon are copied from the template item. `model`, `drawable` and `texture` are stored on the item record for the mod. They are not written into the game. The helper can set the menu name (`VISE::_ITEM_SET_NAME`) and extra text (`VISE::_TEXT_SET`).

Calls return `(true, record)` or `(false, reason)`. A missing native or an offline host returns a reason. It does not throw.

`WardrobeShop.hooks.native` chooses where natives come from. `nil` uses `vise.native`. `false` forces the offline path. A table may supply `available`, `resolve` and `call` for a test.

## Register an item

```luau
local ok, item = WardrobeShop.register_item({
    id = "vice_glove",
    name = "Vice Glove",
    template = 0x20F4D4A8, -- a glove the wardrobe already draws
    section = "Vice Gloves",
    price = 120,
    protagonist = "both",
    description = "Vice Glove",
    label = "Vice Glove",
})
```

`id` is a non-empty string, at most 64 bytes. The item hash defaults to `vise.joaat("vise_wear_" .. id)`. Pass `hash` to choose one. Hash `0`, a hash another id already uses, and a second live id are refused. Registering the same live id again returns that record and does not call natives.

`template` is the item to clone. If it is omitted, `model` is used as the clone source. One of the two is required.

`section` (or `category`, when `section` is omitted) picks the menu list:

| Section | Where it goes |
|---|---|
| `caps`, `baseball caps` | node `0x2A8C895A` |
| `hats` | node `0x48C6D7C5` |
| `shirts`, `t-shirts` | node `0x28ABCF3B` |
| `jeans`, `skinny jeans` | node `0x67ACB504` |
| `straight jeans` | node `0x9979DEB3` |
| `jewelry` | node `0xFAF3C3BD` |
| `watches` | wardrobe watches `0xDBE270F9` and store watches `0xD5605A54` |
| any other title | a new section under Accessories `0x022D877B`, copied from Watches `0xDBE270F9`, and the same key under the store root `0x44C6B5A1`, copied from store watches `0xD5605A54` |

A new section's key is `vise.joaat` of the title, and that same hash is the text key `VISE::_TEXT_SET` uses for the title. The first item is the anchor. Later items in that section are inserted with `VISE::_ITEM_SET_ADD_LIKE` beside the anchor, not beside the stock template. Liking the stock template would also list the item in every menu that already holds the template.

`section_key` overrides that key. The gloves mod's `"GLOV"` node is `section = "Gloves"` and `section_key = 0x474C4F56`. `parent`, `section_template`, `store_parent` and `store_template` override the nodes above.

`price` omitted means the item is wardrobe-only. `0` is free and still listed for sale. Any other price is an integer from `0` to `999999999`.

`protagonist` is `"jason"`, `"lucia"`, `"both"` or `"any"`. `"male"` is Jason and `"female"` is Lucia. The game still shows the row to both protagonists. Grant, purchase, equip and `open_store` enforce the filter. If the filter is specific and the current character hash cannot be read, the call is refused.

`description` as a string is published with `VISE::_TEXT_SET` at `vise.joaat("vise_desc_" .. id)`. A number is kept as `description_hash` and no text is written. `icon` as a string is published at `vise.joaat(icon)`. A number is stored as `icon_hash` only. The menu name is `name`, or `label` when `name` is absent, or the id.

`preload` defaults to true and calls `VISE::_ITEM_INFO_PRELOAD`, so a saved grant can load next session. `persist` defaults to true and remembers `owned:<id>` in `vise.storage`. `retry` defaults to true: a native result of `-1` or `-2`, or `-3` from the menu list natives, is tried again for about 30 seconds. `variant` and `slot` are optional; `slot` skips `VISE::_WARDROBE_SLOT_OF`.

A call made while natives exist but the script is not on a tick yet returns `(true, record)` with `record.queued`. The record is registered on the next tick. `WardrobeShop.available()` is false when `VISE::_ITEM_INFO_ADD` is not offered.

The record's fields are `id`, `hash`, `name`, `template`, `price`, `for_sale`, `section_key`, `protagonist`, `description`, `description_hash`, `icon`, `icon_hash`, `label`, `model`, `drawable`, `texture`, `owned`, `equipped`, `live`, `pending`, `queued`, `variant`, `slot`, `preload` and `warnings`. `list_items()` returns copies of those records, in registration order.

## Register a store

```luau
local ok, store = WardrobeShop.register_store({
    id = "vice_gloves",
    name = "Vice Gloves",
    items = { "vice_glove", "vice_mitt" },
    prices = { vice_mitt = 90 },
    seconds = 180,
    counter = { x = 0.0, y = 0.0, z = 0.0, max_dist = 0 },
})
```

`items` lists ids already passed to `register_item`. An unknown id fails the whole store. `prices` (or `price_overrides`) re-prices those ids through `VISE::_STORE_ITEM_ADD`. The first call also starts `VISE::_STORE_RACKS_WATCH`. Later stores do not start it again.

`section` defaults to the first item's `section_key`. `seconds` defaults to 180 and is clamped to `0..900`. `counter` is the point passed to `VISE::_STORE_COUNTER_OPEN` when the store is opened. `max_dist` defaults to `0`, which asks the game for its 15 m reach. `protagonist` uses the same filter as an item.

```luau
WardrobeShop.open_store("vice_gloves")
WardrobeShop.close_store()
```

`open_store` runs `VISE::_STORE_OPEN_SECTION`, then the counter native when the store has a counter. `close_store` ends the redirect with `VISE::_STORE_OPEN_SECTION(0, 0)`.

## Grant, equip and buy

```luau
WardrobeShop.grant_item("vice_glove")
WardrobeShop.equip_item("vice_glove")
WardrobeShop.has_item("vice_glove")
local bought, item = WardrobeShop.purchase("vice_glove", { pay_with = "auto", equip = true })
```

`grant_item` looks up a wardrobe slot from the template, then from the item, and refuses slot `0` before calling the grant native. A positive `variant` uses `VISE::_WARDROBE_GRANT_V`. Grant does not emit the equipped event. `equip_item` grants when the item is not already owned, then emits `vise.wardrobe_shop.equipped`.

`has_item` is true when the record is owned, `vise.storage` remembers `owned:<id>`, or `VISE::_WARDROBE_HAS_ITEM` says so. A native hit does not mark the record owned. That is reserved for the purchase watch, so a buy made in the game menu still notifies the script. `has_item` returns false for an unknown id.

`purchase` is the mod-driven wallet and BuckMe path. The game's own store menu takes the cash itself and does not call back into this module. Options:

| Field | Meaning |
|---|---|
| `pay_with` | `"wallet"` or `"cash"`, `"bank"` or `"buckme"`, `"auto"` (default) |
| `store` | use that store's price override when it has one |
| `equip` | defaults to true; false skips the equipped event |

`"auto"` spends the wallet when its balance covers the price, and the bank otherwise. The balance is `VISE::_ADD_CASH(pathset, 0)`. Wallet is `0x96F2DE61`. Bank is `0x545AA73A`. A result of `-1` means that bucket is not there. It is not a balance of zero. The helper reads the balance, spends, and compares the two results, because a short bucket clamps to 0 and would otherwise look like a successful spend. A short spend is refunded. Price `0` does not touch cash.

Order: the item must be live, the protagonist filter must pass, an item already owned is refused with no charge, then `on_purchase` runs. A callback that returns `false` cancels only this `purchase`. Cash has not moved yet. After a successful debit the item is granted. If the grant fails, the same bucket is credited. The record is marked owned before the events, so the menu watch does not report the same buy again.

```luau
local token = WardrobeShop.on_purchase(function(item, price)
    if item.id == "refuse_me" then
        return false
    end
    vise.log(item.name .. " purchased for $" .. tostring(price))
    return true
end)
WardrobeShop.off_purchase(token)
```

A callback error is logged and ignored. A buy the game already took (the menu watch) notifies the same callbacks and ignores `false`.

Events, both with `id`, `hash`, `name` and `price`:

| Event | When | Extra field |
|---|---|---|
| `vise.wardrobe_shop.purchased` | `purchase` succeeds, or the menu watch sees a new owned item | `pay_with`: `"wallet"`, `"bank"` or `"game"` |
| `vise.wardrobe_shop.equipped` | purchase with equip, `equip_item`, or the menu watch | |

Listen with `vise.events.on`. Owned flags are `vise.storage.set("owned:" .. id, true)`. `persist = false` skips that write. Unload does not clear those keys, so a hot reload does not sell the item again.

About twice a second the helper polls `VISE::_WARDROBE_HAS_ITEM`. A new hit marks the item owned, stores the flag, and emits both events.

## Cleanup and older builds

There is no native that removes an item record or a menu row. Those last until the game closes. `WardrobeShop.cleanup()` drops each preload this module wrote (`VISE::_ITEM_INFO_PRELOAD(hash, 0)`), ends a store redirect, and forgets its in-memory records. It does not clear `vise.storage`. Calling it again removes nothing. The helper also runs it from `vise.on_unload`. A `"shutdown"` unload skips the native calls, because natives are not available then. `"reload"` and `"removed"` still drop the preload lines.

`WardrobeShop.available()` and `WardrobeShop.resolve_hash` are safe to call when the clothing natives were not registered. `resolve_hash` takes an integer from 1 to `0xFFFFFFFF`, a `0x` hex string, or a name passed to `vise.joaat`.

The demo registers two gloves and opens that store when the player presses F6:

```luau
vise.on_tick(function()
    if vise.input.just_pressed("F6") then
        WardrobeShop.open_store("vice_gloves")
    end
end)
```
