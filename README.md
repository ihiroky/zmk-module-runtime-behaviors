# zmk-module-runtime-behaviors

Hold-tap, mod-morph and tap-dance behaviors whose rules can change at runtime
through a custom ZMK Studio RPC. The drivers are ZMK's own drivers with a
runtime settings API; a key press copies the rules it uses, so a change never
affects a key that is already held.

Requires a ZMK with the Custom Studio Protocol (for example
`cormoran/zmk#main+dya`) and
[zmk-feature-custom-settings](https://github.com/cormoran/zmk-feature-custom-settings).

## Usage

1. Add the module to `ZMK_EXTRA_MODULES` or `config/west.yml`.
2. Use the runtime behaviors in your keymap. The hold-tap compatible takes the
   same properties as ZMK's. Tap dances and mod-morphs are not described in
   devicetree: `&rtd <ID>` and `&rmm <ID>` run the definition that Studio
   created with that ID, and do nothing while the ID has none.

   ```dts
   #include <behaviors.dtsi>
   // Provides &rtd <ID> (tap dance) and &rmm <ID> (mod-morph).
   #include <behaviors/runtime_definitions.dtsi>
   // Move &mt and &lt to the runtime driver. Their hold and tap behaviors stay fixed.
   #include <behaviors/runtime_mt_lt.dtsi>

   / {
       behaviors {
           my_ht: my_hold_tap {
               compatible = "zmk,behavior-runtime-hold-tap";
               #binding-cells = <2>;
               display-name = "My Hold-Tap";
               tapping-term-ms = <200>;
               bindings = <&kp>, <&kp>;
           };
       };
   };
   ```

3. Enable Studio editing on the central:

   ```conf
   CONFIG_ZMK_STUDIO=y
   CONFIG_ZMK_CUSTOM_SETTINGS=y
   CONFIG_ZMK_RUNTIME_BEHAVIORS_STUDIO_RPC=y
   ```

Without `CONFIG_ZMK_RUNTIME_BEHAVIORS_STUDIO_RPC` hold-taps work like ZMK's
and keep their devicetree rules, and tap dances and mod-morphs can only be
defined from C with the API in
[behaviors.h](include/ihiroky/runtime_behaviors/behaviors.h).

## Studio RPC

Subsystem `ihiroky__runtime_behaviors`, messages in
[runtime_behaviors.proto](proto/ihiroky/runtime_behaviors/runtime_behaviors.proto).
Behaviors are addressed by their ZMK behavior local ID, plus a definition ID
for tap dances and mod-morphs.

| Request | Effect |
| --- | --- |
| `ListBehaviors` | Local IDs of the hold-taps, and the defined IDs and limits of the tap dances and mod-morphs. |
| `GetBehavior` | Current rules and name, whether rules or a name are stored, and whether they are unsaved. |
| `SetBehavior` | Change the rules in RAM, creating the definition if needed. Rules are stored even when they match devicetree. |
| `SetName` | Change the name in RAM; empty returns to the default name. Up to 32 bytes of UTF-8. |
| `ResetBehavior` | Return a hold-tap to its devicetree rules, or delete a definition, and clear the name in RAM. |
| `Save` / `Discard` | Store or drop every change in RAM. |
| `Apply` | Check and store the rules and the name of one behavior or definition, or reset it. On an error nothing changes, except for `STATE_UNKNOWN`. |

List and get work while Studio is locked; the other requests need an unlocked
session.

New clients should use `Apply`, which needs no `Save`, `Discard` or reading
back. It is there if `ListBehaviors` reports an `api_version` of 1 or more.
Pass the `revision` from `GetBehavior` to avoid overwriting a change made in
the meantime.

## Limits

- Up to 16 tap dances and 16 mod-morphs. Change it with
  `CONFIG_ZMK_BEHAVIOR_RUNTIME_TAP_DANCE_MAX_DEFINITIONS` and
  `CONFIG_ZMK_BEHAVIOR_RUNTIME_MOD_MORPH_MAX_DEFINITIONS` (32 at most).
- Tap dances hold up to 5 bindings.
- A deleted ID can be used again. Keys that still refer to it then run the new
  definition.
- A runtime behavior cannot use another runtime behavior as a binding.
- `hold-trigger-key-positions` and `ignore-key-positions` of hold-taps stay as
  defined in devicetree.

## Tests

`tests/` holds ZMK's hold-tap, mod-morph, tap-dance and related combo tests,
moved to the runtime behaviors; their snapshots must match ZMK's.
`tests/module` registers the tap dances and mod-morphs they need.
`tests/studio/rpc` calls the RPC handler on native_sim, then checks that a key
press follows the changed rules and that Save writes only the changed behavior.
`tests/studio/apply` does the same for `Apply`, including failed writes.
Run them in the ZMK build container. `west.yml` pins the ZMK workspace,
which is kept in `.zmk/`:

```sh
docker run --rm --user "$(id -u):$(id -g)" \
  -e XDG_CACHE_HOME=/tmp/zephyr-cache -v "$PWD:/repo" -w /repo \
  zmkfirmware/zmk-build-arm:4.1@sha256:edb1c953438c6f720ddb79c3762f3972013b7fbbaf4fff3592fc869983e7afc5 \
  python3 scripts/run-tests.py
```

Pass case directories, such as `tests/studio`, to run only those cases.

The drivers in `src/behaviors/` are copies of ZMK's hold-tap, mod-morph and
tap-dance drivers at cormoran/zmk `e5c9b6915b56801193e359dd9bad4a167ce0d1b8`
(main+dya), changed to read their rules at runtime. Compare against that commit
when ZMK is updated.

ZMK calls event listeners in link order. The module's CMake places the hold-tap
and tap-dance sources where ZMK links its own drivers, so combos, sticky keys
and the keymap see events in the same order as with ZMK's behaviors.
