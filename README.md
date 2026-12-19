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
2. Use the runtime compatibles in your keymap. They take the same properties
   as ZMK's behaviors.

   ```dts
   #include <behaviors.dtsi>
   // Move &mt and &lt to the runtime driver. Their hold and tap behaviors stay fixed.
   #include <behaviors/runtime_mt_lt.dtsi>

   / {
       behaviors {
           my_ht: my_hold_tap {
               compatible = "zmk,behavior-runtime-hold-tap";  // also -mod-morph, -tap-dance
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

Without `CONFIG_ZMK_RUNTIME_BEHAVIORS_STUDIO_RPC` the behaviors work like
ZMK's and keep their devicetree rules.

## Studio RPC

Subsystem `ihiroky__runtime_behaviors`, messages in
[runtime_behaviors.proto](proto/ihiroky/runtime_behaviors/runtime_behaviors.proto).
Behaviors are addressed by their ZMK behavior local ID.

| Request | Effect |
| --- | --- |
| `ListBehaviors` | Local IDs of the runtime behaviors. |
| `GetBehavior` | Current rules and name, whether rules or a name are stored, and whether they are unsaved. |
| `SetBehavior` | Change the rules in RAM. Rules are stored even when they match devicetree. |
| `SetName` | Change the name in RAM; empty returns to `display-name`. Up to 32 bytes of UTF-8. |
| `ResetBehavior` | Return to the devicetree rules and clear the name in RAM. |
| `Save` / `Discard` | Store or drop every change in RAM. |

List and get work while Studio is locked; the other requests need an unlocked
session.

## Limits

- Tap dances hold up to 5 bindings. The number cannot exceed the bindings
  defined in devicetree.
- A runtime behavior cannot use another runtime behavior as a binding.
- `hold-trigger-key-positions` and `ignore-key-positions` stay as defined in
  devicetree.

## Tests

`tests/` holds ZMK's hold-tap, mod-morph, tap-dance and related combo tests,
moved to the runtime compatibles; their snapshots must match ZMK's.
`tests/studio/rpc` calls the RPC handler on native_sim, then checks that a key
press follows the changed rules and that Save writes only the changed behavior.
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
