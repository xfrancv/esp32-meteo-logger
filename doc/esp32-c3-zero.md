ESP32-C3-zero

![Image](./esp32-c3-zero.png)

### BOOT button
Purpose: Puts the ESP32 into bootloader (flash) mode.
When you:

1. Hold BOOT
2. Then press RESET
3. Or plug in USB

The chip starts in programming mode instead of running your sketch.

### RESET button (sometimes labeled EN)
Purpose: Restarts the ESP32.
It is equivalent to power cycling the board.
What it does:
1. Stops the program
2. Reboots the chip
3. Runs setup() again