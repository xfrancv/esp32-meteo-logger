# ESP32-C3-Zero

![Image](./esp32-c3-zero.png)

### BOOT button
Purpose: puts the ESP32 into bootloader (flash) mode.

When you:
1. Hold BOOT, and
2. Press RESET, or
3. Plug in USB,

the chip starts in programming mode instead of running your sketch.

### RESET button (sometimes labeled EN)
Purpose: restarts the ESP32. It is equivalent to power-cycling the board.

What it does:
1. Stops the program
2. Reboots the chip
3. Runs `setup()` again