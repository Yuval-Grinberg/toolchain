### USB Timer Demo

This demo tests the timer API from usbdrvce. Four timers count down from 10, 20,
40 and 80, every 1000, 500, 250 and 125 ms, so all of them reach 0 after about
10 seconds and the demo ends. Each handler keeps its timer repeating with
`usb_RepeatTimerMs`. Press [clear] to quit early.
