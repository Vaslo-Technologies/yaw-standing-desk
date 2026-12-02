# The legs

What we found inside the legs we use, and what the driver expects from a leg in general.

## What the driver needs from a leg

YAW drives **brushed DC motors with position feedback**. A leg works if it has:

- a brushed DC motor that reverses with polarity (two wires),
- a quadrature encoder (two channels, A and B) that the driver can power with 3.3 V or 5 V.
  Ours are magnetic: Hall sensors reading a magnet on the motor shaft. An optical or any
  other quadrature encoder works the same way,
- a voltage the H-bridges can supply (up to 24 V on V2.0, see [Supply voltage](#supply-voltage)).

Legs with stepper motors or with their own control electronics inside are not supported.
Legs without an encoder can't be synchronised and aren't supported either.

## The legs we use

Spare legs for the AlzaErgo Table ET1 NewGen: three-stage telescopic columns, about 650 mm
of stroke (620–1270 mm desk height in our frame).

<p>
  <img src="images/leg-profile.jpg" width="32%" alt="A leg lying on its side, with the motor housing at the top">
  <img src="images/leg-gearbox.jpg" width="32%" alt="Opened motor housing: worm wheel and motor">
  <img src="images/leg-motor-worm.jpg" width="32%" alt="The motor taken out, with the worm on its shaft">
</p>

- **Drive.** The motor sits in a housing at the top of the column. A worm on the motor shaft
  turns a plastic worm wheel, which drives the spindle. A worm gear like this resists being
  driven backwards, which is why the desk holds its height without power.
- **Position.** A small board with two Hall sensors at the back of the motor reads a magnet
  disc on the shaft. The driver counts about 18.5 quadrature counts per millimetre of travel,
  about 12,000 counts over the full stroke.
- **Connector.** One 6-pin cable per leg: two motor wires, Hall A, Hall B, Hall VCC, GND.
  The pinout is in [pinout.md](pinout.md).

<p>
  <img src="images/leg-connector-pinout.jpg" width="49%" alt="Leg cable connector pinout">
  <img src="images/driver-motor-connector-pinout.jpg" width="49%" alt="Board motor connector pinout">
</p>

### Measured on our desk

| | Up | Down |
|---|---|---|
| Current per leg, loaded | 2–3 A | about 1 A |
| Speed at full duty, loaded | ~680 counts/s (~37 mm/s) | ~800 counts/s (~43 mm/s) |
| Speed limit used for preset moves | 615 counts/s (~33 mm/s) | 720 counts/s (~39 mm/s) |

Going down, the weight of the top helps, so the current is lower.

## The motor

The label on the motor reads **ZYT45JS-2G(A), DC 18 V, 4500 rpm, 4.8 A**.

"ZYT" is the usual Chinese designation of a permanent-magnet brushed DC motor, and the number
is the frame diameter, here 45 mm
([example of the naming](https://jnky888.en.made-in-china.com/product/jbsmCdHxXTYA/China-DC-Electric-Motor.html)).
The same "DC 18 V 4500 rpm" desk motor turns up as a spare part from other desk brands
([listing](https://www.ebay.com/itm/197684373406)), so it is a common part, not something
specific to Alza. We found no datasheet.

## Supply voltage

The motor is labelled 18 V, but the original Alza controller runs these legs from 24 V, and so
does YAW. That looked wrong to us at first. Our understanding of why it works:

- **Voltage sets the speed, current sets the heat.** A brushed DC motor's speed is roughly
  proportional to the voltage, and its torque to the current
  ([motioncontroltips](https://www.motioncontroltips.com/faq-can-dc-motors-run-lower-than-nominal-voltage/)).
  Its rating is limited by heating, which comes from the current
  ([Machine Design](https://www.machinedesign.com/basics-design/dc-motors)). At 24 V the motor
  spins faster for the same load; it doesn't draw more current to lift the same desk.
- **The current stays below the rating.** We measured 2–3 A per leg going up and about 1 A
  going down, against 4.8 A on the label.
- **Desk legs run in short bursts.** The common rating for desk columns is a 10 % duty cycle,
  at most 2 minutes on and 18 minutes off
  ([Jiecang](https://www.jiecang.com/product/jc35en-2k.html),
  [Steelcase](https://steelcasehadsupport.zendesk.com/hc/en-us/articles/4417919278612-Product-Specification)).
  A full sit–stand move takes about 20 s. A short-time rating allows more than the continuous
  label values. The firmware enforces this duty cycle
  ([firmware.md](firmware.md#protection)).
- **Desk systems use a range of voltages anyway.** Steelcase's control box supplies 18 V DC to
  its columns ([Steelcase](https://steelcasehadsupport.zendesk.com/hc/en-us/articles/18099746102804-How-They-Work)),
  common two-motor controllers run from 24 V ([HCB107A](https://www.aliexpress.com/s/wiki-ssr/article/hcb107a-1-controller)),
  and some columns are rated for 28 V ([Wiesner-Hager](https://www.manualslib.de/manual/974130/Wiesner-Hager-Foxx-Erk.html?page=12)).

What the higher voltage does cost:

- **A blocked motor draws more.** Stall current is roughly voltage divided by winding
  resistance, so at 24 V it is about a third higher than at 18 V. This is why stall detection
  and the H-bridge current limit matter. The DRV8873S chops the current at its ITRIP level
  (set to 5.4 A per leg), and the firmware cuts a leg that stops moving.
- **More speed means more brush wear.** Brushes are the part of a brushed motor that wears out
  first, more so outside the rated conditions
  ([Anaheim Automation](https://anaheimautomation.com/manuals/forms/brush-dc-motor-guide.php)).
- **Manual moves run at full duty.** Holding up or down drives the motors at 100 % PWM, which
  is the full 24 V. Preset moves stay around 90 %. Limiting the duty to 75 % would give an
  average of 18 V at the cost of a quarter of the speed.

We haven't measured motor temperatures yet. That, and a cap on the PWM duty in manual moves
if it turns out to be needed, are on the list.
