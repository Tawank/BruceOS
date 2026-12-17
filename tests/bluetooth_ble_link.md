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
   as Saved after scanning. Cancel Forget device and check both remain.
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


## Saved device reconnect

1. Pair two boards, disconnect, then stop Input Bridge before scanning.
   The receiver should show the address as Saved with no signal strength.
   Select Connect. Expect Device not found in about 2.5 seconds and verify
   the pairing remains in `bluetooth bonded`.
2. Leave the receiver on the same results list. Restart Input Bridge →
   Bluetooth on the sender. Select Connect on the saved address again.
   Verify the connection and type a key without forgetting the bond.
3. Disconnect and scan while Input Bridge remains open. Check that the
   receiver shows Bruce Keyboard with signal strength and Paired. Reconnect,
   then repeat after rebooting each board.
4. With the original sender powered off, advertise another Bruce Keyboard.
   The first board's saved entry must not connect to the second keyboard.
   Cancel a pending lookup and verify another scan can start.

## BLE Explorer

1. Connect a BLE sensor. Select Explore services. Compare the service list,
   UUIDs and R/W/N/I flags with the sensor documentation. Read Battery Level
   and cycle Hex, Decimal and ASCII with Select. A byte of 0x50 should show 80%.
2. Watch two changing characteristics and open View monitor. Check that
   repeated identical readings are suppressed even after 16 changes on
   the other channel. Pause, resume, save and clear. Check the saved bytes,
   UUIDs and uptime in /BruceBLE/monitor.log.
3. Add a readout to Remote. Leave Explorer, verify the connection remains
   ready and reopen Bluetooth → BLE Remote. Remove the readout and verify
   the change persists. Check another device has its own list.
4. Run bluetooth explore and read a listed characteristic with bluetooth
   explore <index>. Start bluetooth monitor <index> on a notifying value.
   Check another process gets busy, cancel, then reopen Explorer. Verify
   pre-existing subscriptions remain enabled and new ones are restored.
5. Disconnect during discovery, read and monitoring. Reconnect and verify
   a fresh session works. Connect a Bruce Keyboard and verify HID reports
   cannot be read or watched and keyboard input still works after exit.
6. On an IDÅSEN desk, compare Height and Speed with the desk app. A position
   sample of 20 03 F6 FF should decode as 70.00 cm and -1.0 mm/s.

## IDÅSEN profile

Run the host checks with
`cc -Isrc tests/idasen_profile.c src/modules/bluetooth/idasen.c -o /tmp/idasen-test && /tmp/idasen-test`.

1. With the travel area clear and the physical switch within reach, connect
   the desk and open Explore services → IKEA IDASEN. Compare the displayed
   height with the desk app. Verify a nonmatching peripheral has no desk menu.
2. Choose Up with a brief tap and verify the desk stays still. Hold Select
   again, release after a small movement and verify it stops. Choose Up again
   and keep holding the same press: verify it moves and stops on release.
   Repeat for Down.
   Check the physical switch if BLE Stop fails. BLE delivery is best effort.
3. Save two nearby stationary heights. Verify each preset requires another
   hold and stops on release or near the target. Verify a continuous hold
   ends after eight seconds and requires another deliberate press.
4. Disconnect at rest and open BLE Remote. Reconnect the saved desk and
   verify presets persist without initiating movement. Check that selecting
   another desk does not reuse the previous desk's heights.
5. Check `bluetooth desk height` and short `up`, `down` and `stop` actions
   with the GUI closed and the link ready.

## Media keys

1. On an Android phone that paired with Bruce before media keys existed, open
   Bluetooth → Media Commands and press Play / Pause. Verify the message asks
   to forget and pair again. Forget Bruce on both sides and pair again.
2. With music playing, check Play / Pause, Stop, Next track, Previous track,
   Volume +, Volume - and Mute. Check Screenshot saves one. Check Hold
   Volume + raises the volume for about a second, then stops.
3. Open Bluetooth → Input Bridge and verify Media keys appears with the other
   key sections. Before pairing, verify both screens say "Pair with Bruce
   Keyboard" and switch to the key list once the phone connects.
4. Check `input_bridge usb --keys media` changes the volume on a computer,
   and `input_bridge bt --keys nope` prints the usage and exits.
5. Open Media Commands, leave it with Home instead of Back, then open
   Bluetooth → Input Bridge. Verify the usual typing screen (or the menu on
   boards without a keyboard) opens, not the media list, and the phone stays
   connected. Repeat from Others → Input Bridge choosing USB: verify it
   switches to USB.
