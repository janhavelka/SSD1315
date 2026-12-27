# Initialization, Reset, And Operational Notes

The application controls the rails and `RES#`. Follow the specific panel's
power diagram. The Wisevision external-VCC diagram clears the screen before
applying and stabilizing VCC. Its internal-DC/DC diagram clears the screen
before enabling the pump. Both send `0xAF` after these steps (module
specification, sections 4.2 and 4.4, pp. 20–21 and 25).

The [driver sequence](../SSD1315_CONTROLLER_REFERENCE.md#7-driver-side-policy)
starts with `0xAE`, selects horizontal addressing and configures the display,
including IREF and the charge pump. Initialization leaves the panel off.
Use separate initialize, flush and wake operations when board work is needed
before `0xAF`. The driver's display-on guard starts **after** that command.
The Wisevision sample listings use reset-default page addressing (pp. 22–23
and 26–27).

External-VCC sequencing powers VCC only after the VDD/reset timing and powers
VCC off before VDD. Charge-pump sequencing powers VBAT after VDD, enables the
pump with `0x8D` before `0xAF`, and shuts down with `0xAE`, then `0x8D,0x10`,
before VBAT/VDD rail removal (SSD1315 datasheet, section 6.9, pp. 23–24).

Operational notes:

- Keep a software framebuffer if the API exposes pixels, text, or partial updates; the controller is write-oriented in common I2C module wiring.
- Use `0x21` and `0x22` to bound partial updates in horizontal or vertical addressing mode.
- For page-mode writes, set page `0xB0-0xB7` plus lower and higher column nibble commands before sending data.
- Module power design and glass mapping determine contrast, charge-pump, COM pins, and remap settings; the SSD1315 controller datasheet and Wisevision module spec are separate sources for those values.
