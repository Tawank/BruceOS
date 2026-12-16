# Shared IR receiver hardware check

Use a board with RMT RX and TX, such as the LilyGO T-Embed CC1101.
Use a physical NEC remote whose OK button is mapped in `/BruceIR/tv.ir`.
Substitute that button's value for `07F802FD` below. Run
`remote listen /BruceIR/tv.ir` in the background with a screen where a
SELECT keypress is visible.

1. Run `ir rx 30` in each of two terminals. Tap OK once. Both should print
   `value: 07F802FD` and the screen should receive one SELECT.
2. Repeat with `ir rx raw 30` in the second terminal. Its record should
   contain raw timings starting near 9000 and 4500 microseconds. The first
   terminal should still print the NEC value.
3. Tap OK, release it, then start `ir rx 2` a second later. It should time
   out. Tap OK again and verify the background listener still works.
4. Aim the board's transmitter back at its receiver. Start `ir rx 30` and
   run `ir tx NEC 07F802FD 32 2` in the other terminal. TX should succeed,
   RX should keep waiting and the screen should receive no SELECT. Tap OK
   on the physical remote immediately after TX completes. Both listeners
   should respond.
5. Stop the background listener while `ir rx 30` waits. A physical press
   should still complete RX. Start a fresh receive and check that another
   press works after the previous subscriptions have all closed.
