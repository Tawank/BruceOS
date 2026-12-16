# BLE keyboard and gamepad input

Use two NimBLE boards. On the sending board open Input Bridge and select
Bluetooth. On the receiving board open Bluetooth → BLE scan.

1. Select Bruce Keyboard and verify its address. Choose Connect.
   Check that the sender reports a connection and the receiver reports
   `Keyboard + gamepad`. Leave the scan screen and open a text field.
2. Type a letter and Shift plus a letter. Verify each appears once.
   Check arrows and Enter in a menu. Mouse movement should produce no keys.
3. Reopen BLE scan. Check that Disconnect is available without a new
   advertisement. Disconnect, then reconnect. Repeat after rebooting both
   boards to check stored bonds.
4. Turn off the sender while holding an arrow. Check that navigation stops,
   the receiver reports disconnected and a new connection can start.
5. Turn off the sender after scanning. Select its stale row, cancel during
   setup, then restart the sender and verify a fresh scan and connection work.
6. In a terminal run `bluetooth scan`. Use the printed address and type with
   `bluetooth connect <address> <type>`. Verify `bluetooth status` reports
   `Keyboard + gamepad`. Repeat the typing check. Run `bluetooth disconnect`
   and check that `bluetooth bonded` still lists the address.
7. With a connectable non-HID peripheral, verify Connect opens a link and
   Disconnect closes it. A mouse with Report ID 1 should also remain a
   generic connection and never generate keyboard events.
8. With two pairings saved, power down one peer. Check its address appears
   as Paired after scanning. Cancel Forget device and check both remain.
   Confirm Forget device for the offline peer and verify only that peer
   disappears from `bluetooth bonded`, including after reboot.
9. Connect the other keyboard, reopen BLE scan and choose Forget device.
   Verify it disconnects, its saved entry disappears and Connect pairs again.

## Gamepad checks

1. Connect a USB gamepad to the sending board in USB Host mode. Use Input
   Bridge → Bluetooth and choose Connect on the receiver. Check that typing
   still works while the gamepad is connected.
2. In an input event viewer, exercise both sticks, both triggers, diagonal
   D-pad directions and each button. Check that the mouse produces no
   gamepad events and held buttons produce a single press.
3. Disconnect while holding a button and moving a stick. Check for a release
   and a return to zero. Reconnect and verify the next press registers.
4. Repeat with a standalone BLE HID gamepad using an X/Y report. Expect
   `Gamepad connected` with no keyboard subscription.
