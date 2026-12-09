# Razer Tartarus V2 Joystick

This is the joystick-only version of [Drayux’s Tartarus driver](https://github.com/Drayux/Tartarus). It registers a single generic joystick with 24 numbered buttons and a digital hat switch.

- Buttons 1–19 match the printed keypad numbers.
- Button 20 is the spacebar paddle and button 21 is the round thumb button.
- Buttons 22–24 are wheel click, wheel up, and wheel down.
- The thumb pad is a hat switch with diagonals.

From the extracted source directory:

```sh
sudo dkms install "$PWD"
sudo modprobe tartarus
```

If the previous `tartarus` version is still loaded, unload it with `sudo modprobe -r tartarus` before loading this version. DKMS signs the build using its configured key on Secure Boot systems.
